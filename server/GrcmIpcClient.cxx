/**
 * SPDX-License-Identifier: Apache-2.0
 * Licensing notice updated December 3, 2026: Apache-2.0 client SDK scope.
 * Copyright (C) 2025 - 2027 DexRobot CO., LTD. China
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     https://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 *
 * See LICENSE.md for project scope and LICENSES/Apache-2.0.txt for the text.
 *
 * Date: Oct 23rd, 2026
 * Author: Zuo, Ruoyu
 *
 **/

// Public C ABI implementation. Third-party applications link
// libgrcm_ipc_client and include grcm_ipc.h; this file is the only place
// that bridges the public ABI to the internal GCMServerRWMem class.

#include "grcm_ipc.h"
#include "InterfaceIdentity.hxx"

#include "GCMServerRWMem.hxx"
#include "GrcmEsiExport.hxx"

#include <fcntl.h>

#ifndef _WIN32
#include <sys/mman.h>
#endif

#include <sys/stat.h>

#if defined(__linux__)
#include <linux/memfd.h>
#include <sys/syscall.h>
#ifndef MFD_CLOEXEC
#define MFD_CLOEXEC 0x0001U
#endif
#endif

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

struct grcm_client
{
    std::unique_ptr<DexRobot::GCMServerRWMem> shm;
};

namespace
{

grcm_result copyPdo(const DexRobot::GCMServerRWMem::PdoFrame &source, grcm_pdo_frame *target)
{
    if (target == nullptr)
    {
        return GRCM_ERR_INVALID;
    }

    std::memset(target, 0, sizeof(*target));
    target->sequence = source.sequence;
    target->timestamp_us = source.timestampUs;
    target->wkc = source.wkc;
    target->input_length = source.inputLength;
    target->output_length = source.outputLength;
    std::memcpy(target->inputs, source.inputs,
                source.inputLength <= GRCM_MAX_PDO_INPUT_BYTES ? source.inputLength
                                                               : GRCM_MAX_PDO_INPUT_BYTES);
    std::memcpy(target->outputs, source.outputs,
                source.outputLength <= GRCM_MAX_PDO_OUTPUT_BYTES ? source.outputLength
                                                                 : GRCM_MAX_PDO_OUTPUT_BYTES);
    return GRCM_OK;
}

grcm_result copySdoResponse(const DexRobot::GCMServerRWMem::SdoResponse &source,
                            grcm_sdo_response *target)
{
    if (target == nullptr)
    {
        return GRCM_ERR_INVALID;
    }

    std::memset(target, 0, sizeof(*target));
    target->request_sequence = source.requestSequence;
    target->timestamp_us = source.timestampUs;
    target->status = source.status;
    target->native_code = source.nativeCode;
    target->slave = source.slave;
    target->index = source.index;
    target->subindex = source.subindex;
    target->read = source.read;
    target->data_length = source.dataLength;
    std::memcpy(target->data, source.data,
                source.dataLength <= GRCM_MAX_SDO_DATA_BYTES ? source.dataLength
                                                             : GRCM_MAX_SDO_DATA_BYTES);
    return GRCM_OK;
}

grcm_result toInternalSdo(const grcm_sdo_request *request,
                          DexRobot::GCMServerRWMem::SdoRequest &internal)
{
    if (request == nullptr || request->data_length > GRCM_MAX_SDO_DATA_BYTES)
    {
        return GRCM_ERR_INVALID;
    }

    internal.slave = request->slave;
    internal.index = request->index;
    internal.subindex = request->subindex;
    internal.read = request->read;
    internal.completeAccess = request->complete_access;
    internal.dataLength = request->data_length;
    std::memcpy(internal.data, request->data, request->data_length);
    return GRCM_OK;
}

grcm_result snapshotRegistry(grcm_registry &snapshot)
{
    const int id = ::shmget(static_cast<key_t>(GRCM_REGISTRY_KEY), 0, 0);
    if (id < 0)
    {
        return GRCM_ERR_NOT_READY;
    }

    void *base = ::shmat(id, nullptr, SHM_RDONLY);
    if (base == reinterpret_cast<void *>(-1))
    {
        return GRCM_ERR_ATTACH;
    }

    auto *live = static_cast<grcm_registry *>(base);
    grcm_result result = GRCM_ERR_PROTOCOL;

    for (int attempt = 0; attempt < 16; ++attempt)
    {
        const uint64_t first =
            std::atomic_ref<uint64_t>(live->header.write_seq).load(std::memory_order_acquire);

        if ((first & 1u) != 0)
        {
            std::this_thread::yield();
            continue;
        }

        if (live->header.magic != GRCM_REGISTRY_MAGIC ||
            live->header.version != GRCM_IPC_ABI_VERSION)
        {
            result = GRCM_ERR_PROTOCOL;
            break;
        }

        std::memcpy(&snapshot, live, sizeof(snapshot));
        std::atomic_thread_fence(std::memory_order_acquire);

        const uint64_t second =
            std::atomic_ref<uint64_t>(live->header.write_seq).load(std::memory_order_acquire);

        if (first == second && (second & 1u) == 0)
        {
            result = GRCM_OK;
            break;
        }

        std::this_thread::yield();
    }

    ::shmdt(base);
    return result;
}

constexpr uint32_t kDefaultFoeTimeoutMs = 30000;
constexpr uint32_t kFoePollIntervalMs = 2;

grcm_result waitFoe(grcm_client_t *client, uint64_t sequence, uint32_t timeout_ms,
                    grcm_foe_progress_cb progress_cb, void *user, grcm_foe_progress *result)
{
    if (timeout_ms == 0)
    {
        timeout_ms = kDefaultFoeTimeoutMs;
    }

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);

    grcm_foe_progress last{};
    bool haveLast = false;

    while (std::chrono::steady_clock::now() < deadline)
    {
        grcm_foe_progress progress{};
        if (client->shm->readFoeProgress(sequence, progress))
        {
            const bool changed =
                !haveLast || progress.percent != last.percent || progress.state != last.state;
            last = progress;
            haveLast = true;

            if (changed && progress_cb != nullptr)
            {
                progress_cb(&progress, user);
            }

            if (progress.state == GRCM_FOE_STATE_DONE)
            {
                if (result != nullptr)
                {
                    *result = progress;
                }

                return progress.status > 0 ? GRCM_OK : GRCM_ERR_INTERNAL;
            }

            if (progress.state == GRCM_FOE_STATE_FAILED)
            {
                if (result != nullptr)
                {
                    *result = progress;
                }

                return GRCM_ERR_INTERNAL;
            }

        }

        std::this_thread::sleep_for(std::chrono::milliseconds(kFoePollIntervalMs));
    }

    if (result != nullptr)
    {
        if (haveLast)
        {
            *result = last;
        }
        else
        {
            *result = grcm_foe_progress{};
        }

        result->request_sequence = sequence;
    }

    return GRCM_ERR_TIMEOUT;
}

#if defined(__linux__)
int createFoeMemfd(const void *data, size_t length, std::string &path)
{
    if (data == nullptr || length == 0 || length > GRCM_MAX_FOE_IMAGE_BYTES)
    {
        return -1;
    }

#ifdef SYS_memfd_create
    const int fd = static_cast<int>(::syscall(SYS_memfd_create, "grcm-foe", MFD_CLOEXEC));
#else
    errno = ENOSYS;
    const int fd = -1;
#endif
    if (fd < 0)
    {
        return -1;
    }

    if (::ftruncate(fd, static_cast<off_t>(length)) != 0)
    {
        ::close(fd);
        return -1;
    }

    void *map = ::mmap(nullptr, length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (map == MAP_FAILED)
    {
        ::close(fd);
        return -1;
    }

    std::memcpy(map, data, length);
    (void)::msync(map, length, MS_SYNC);
    ::munmap(map, length);

    path = "/proc/" + std::to_string(::getpid()) + "/fd/" + std::to_string(fd);
    return fd;
}

#endif

} // namespace

extern "C"
{

    grcm_result grcm_client_open(grcm_client_t **client)
    {
        if (client == nullptr)
        {
            return GRCM_ERR_INVALID;
        }

        *client = nullptr;

        auto *handle = new (std::nothrow) grcm_client;
        if (handle == nullptr)
        {
            return GRCM_ERR_INTERNAL;
        }

        handle->shm = std::make_unique<DexRobot::GCMServerRWMem>(static_cast<key_t>(GRCM_IPC_KEY));

        if (!handle->shm->open(false))
        {
            delete handle;
            // New servers namespace every segment by interface/product. Preserve
            // legacy open() by selecting the first published group.
            grcm_group_info groups[GRCM_MAX_GROUPS]{};
            size_t count = 0;
            if (grcm_client_list_groups(groups, GRCM_MAX_GROUPS, &count) == GRCM_OK && count)
            {
                return grcm_client_open_group(client, groups[0].name);
            }

            return GRCM_ERR_ATTACH;
        }

        *client = handle;
        return GRCM_OK;
    }

    grcm_result grcm_client_list_groups(grcm_group_info *groups, const size_t capacity,
                                        size_t *count)
    {
        if (count == nullptr || (groups == nullptr && capacity > 0))
        {
            return GRCM_ERR_INVALID;
        }

        *count = 0;

        grcm_registry snapshot{};
        const grcm_result rc = snapshotRegistry(snapshot);
        if (rc != GRCM_OK)
        {
            return rc;
        }

        size_t written = 0;
        for (uint32_t i = 0; i < GRCM_MAX_GROUPS && written < capacity; ++i)
        {
            if (snapshot.groups[i].state != GRCM_GROUP_ACTIVE || snapshot.groups[i].name[0] == '\0')
            {
                continue;
            }

            groups[written++] = snapshot.groups[i];
        }

        *count = written;
        return GRCM_OK;
    }

    grcm_result grcm_client_open_group(grcm_client_t **client, const char *group_name)
    {
        if (client == nullptr || group_name == nullptr || *group_name == '\0')
        {
            return GRCM_ERR_INVALID;
        }

        if (std::strlen(group_name) >= GRCM_MAX_GROUP_NAME)
        {
            return GRCM_ERR_INVALID;
        }

        *client = nullptr;

        grcm_group_info entries[GRCM_MAX_GROUPS]{};
        size_t count = 0;
        const grcm_result listed = grcm_client_list_groups(entries, GRCM_MAX_GROUPS, &count);
        if (listed != GRCM_OK)
        {
            return listed;
        }

        // Product-only names remain usable if exactly one interface publishes it.
        const std::string prefix = std::string(group_name) + "@";
        size_t matching = count;
        for (size_t i = 0; i < count; ++i)
        {
            if (std::strcmp(entries[i].name, group_name) == 0)
            {
                matching = i;
                break;
            }

            if (std::string(entries[i].name).starts_with(prefix))
            {
                if (matching != count)
                {
                    return GRCM_ERR_INVALID;
                }

                matching = i;
            }

        }

        for (size_t i = 0; i < count; ++i)
        {
            if (entries[i].state != GRCM_GROUP_ACTIVE || i != matching)
            {
                continue;
            }

            auto *handle = new (std::nothrow) grcm_client;
            if (handle == nullptr)
            {
                return GRCM_ERR_INTERNAL;
            }

            handle->shm =
                std::make_unique<DexRobot::GCMServerRWMem>(static_cast<key_t>(entries[i].key));

            if (!handle->shm->open(false))
            {
                delete handle;
                return GRCM_ERR_NOT_READY;
            }

            *client = handle;
            return GRCM_OK;
        }

        return GRCM_ERR_NOT_READY;
    }

    grcm_result grcm_client_open_interface_group(grcm_client_t **client, const char *interface_name,
                                                 const char *product_name)
    {
        if (!client || !interface_name || !*interface_name || !product_name || !*product_name)
        {
            return GRCM_ERR_INVALID;
        }

        const auto group = DexRobot::interfaceGroupName(interface_name, product_name);
        return grcm_client_open_group(client, group.c_str());
    }

    void grcm_client_close(grcm_client_t *client)
    {
        delete client;
    }

    grcm_result grcm_client_get_descriptor(grcm_client_t *client, uint8_t **data, size_t *size)
    {
        if (client == nullptr || data == nullptr || size == nullptr)
        {
            return GRCM_ERR_INVALID;
        }

        *data = nullptr;
        *size = 0;

        std::vector<uint8_t> descriptor;
        if (!client->shm->readDescriptor(descriptor))
        {
            return GRCM_ERR_NOT_READY;
        }

        auto *buffer = static_cast<uint8_t *>(std::malloc(descriptor.size()));
        if (buffer == nullptr)
        {
            return GRCM_ERR_INTERNAL;
        }

        std::memcpy(buffer, descriptor.data(), descriptor.size());
        *data = buffer;
        *size = descriptor.size();
        return GRCM_OK;
    }

    void grcm_client_free(void *ptr)
    {
        std::free(ptr);
    }

    grcm_result grcm_client_pdo_next(grcm_client_t *client, uint64_t *cursor, grcm_pdo_frame *frame)
    {
        if (client == nullptr || cursor == nullptr || frame == nullptr)
        {
            return GRCM_ERR_INVALID;
        }

        DexRobot::GCMServerRWMem::PdoFrame source;
        if (!client->shm->readPdoFrame(*cursor, source))
        {
            return GRCM_NO_DATA;
        }

        return copyPdo(source, frame);
    }

    grcm_result grcm_client_pdo_latest(grcm_client_t *client, grcm_pdo_frame *frame)
    {
        if (client == nullptr || frame == nullptr)
        {
            return GRCM_ERR_INVALID;
        }

        DexRobot::GCMServerRWMem::PdoFrame source;
        if (!client->shm->readLatestPdo(source))
        {
            return GRCM_NO_DATA;
        }

        return copyPdo(source, frame);
    }

    grcm_result grcm_client_pdo_write(grcm_client_t *client, const grcm_pdo_output *output)
    {
        if (client == nullptr || output == nullptr)
        {
            return GRCM_ERR_INVALID;
        }

        if (output->output_length == 0 || output->output_length > GRCM_MAX_PDO_OUTPUT_BYTES)
        {
            return GRCM_ERR_INVALID;
        }

        if (!client->shm->pushPdoOutput(output->outputs, output->output_length, output->slave_mask))
        {
            return GRCM_ERR_QUEUE;
        }

        return GRCM_OK;
    }

    grcm_result grcm_client_pdo_write_tracked(grcm_client_t *client, const grcm_pdo_output *output,
                                              uint64_t *sequence)
    {
        if (!client || !output || !sequence)
        {
            return GRCM_ERR_INVALID;
        }

        return client->shm->pushPdoOutput(output->outputs, output->output_length,
                                          output->slave_mask, sequence)
                   ? GRCM_OK
                   : GRCM_ERR_QUEUE;
    }

    grcm_result grcm_client_pdo_write_result(grcm_client_t *client, uint64_t sequence,
                                             grcm_pdo_write_result *result)
    {
        if (!client || !result || !sequence)
        {
            return GRCM_ERR_INVALID;
        }

        return client->shm->pdoOutputResult(sequence, *result) ? GRCM_OK : GRCM_ERR_NOT_READY;
    }

    grcm_result grcm_client_secure_rules_reload(grcm_client_t *client, uint16_t slave,
                                                uint64_t *sequence)
    {
        if (!client || !sequence || !slave)
        {
            return GRCM_ERR_INVALID;
        }

        return client->shm->requestRulesReload(slave, *sequence) ? GRCM_OK : GRCM_ERR_QUEUE;
    }

    grcm_result grcm_client_secure_rules_status(grcm_client_t *client,
                                                grcm_secure_rules_status *status)
    {
        if (!client || !status)
        {
            return GRCM_ERR_INVALID;
        }

        return client->shm->rulesStatus(*status) ? GRCM_OK : GRCM_ERR_NOT_READY;
    }

    grcm_result grcm_client_sdo_transfer(grcm_client_t *client, const grcm_sdo_request *request,
                                         grcm_sdo_response *response, uint32_t timeout_ms)
    {
        if (client == nullptr || request == nullptr || response == nullptr)
        {
            return GRCM_ERR_INVALID;
        }

        DexRobot::GCMServerRWMem::SdoRequest internal;
        const grcm_result converted = toInternalSdo(request, internal);
        if (converted != GRCM_OK)
        {
            return converted;
        }

        // Start at the current response head so old completions are ignored.
        uint64_t cursor = client->shm->sdoResponseSeq();

        uint64_t sequence = 0;
        if (!client->shm->pushSdo(internal, &sequence))
        {
            return GRCM_ERR_QUEUE;
        }

        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::milliseconds(timeout_ms > 0 ? timeout_ms : 1);

        DexRobot::GCMServerRWMem::SdoResponse source;

        while (std::chrono::steady_clock::now() < deadline)
        {
            while (client->shm->readSdoResponse(cursor, source))
            {
                if (source.requestSequence == sequence)
                {
                    return copySdoResponse(source, response);
                }

            }

            std::this_thread::sleep_for(std::chrono::microseconds(100));
        }

        return GRCM_ERR_TIMEOUT;
    }

    grcm_result grcm_client_sdo_push(grcm_client_t *client, const grcm_sdo_request *request,
                                     uint64_t *sequence)
    {
        if (client == nullptr || request == nullptr)
        {
            return GRCM_ERR_INVALID;
        }

        DexRobot::GCMServerRWMem::SdoRequest internal;
        const grcm_result converted = toInternalSdo(request, internal);
        if (converted != GRCM_OK)
        {
            return converted;
        }

        if (!client->shm->pushSdo(internal, sequence))
        {
            return GRCM_ERR_QUEUE;
        }

        return GRCM_OK;
    }

    grcm_result grcm_client_sdo_next(grcm_client_t *client, uint64_t *cursor,
                                     grcm_sdo_response *response)
    {
        if (client == nullptr || cursor == nullptr || response == nullptr)
        {
            return GRCM_ERR_INVALID;
        }

        DexRobot::GCMServerRWMem::SdoResponse source;
        if (!client->shm->readSdoResponse(*cursor, source))
        {
            return GRCM_NO_DATA;
        }

        return copySdoResponse(source, response);
    }

    int32_t grcm_client_sdo_status(grcm_client_t *client, uint64_t sequence)
    {
        if (client == nullptr)
        {
            return -1;
        }

        return client->shm->sdoStatus(sequence);
    }

    int grcm_client_foe_supported(grcm_client_t *client)
    {
        return client != nullptr && client->shm->foeSupported() ? 1 : 0;
    }

    grcm_result grcm_client_foe_push(grcm_client_t *client, const grcm_foe_request *request,
                                     uint64_t *sequence)
    {
        if (client == nullptr || request == nullptr)
        {
            return GRCM_ERR_INVALID;
        }

        if (!client->shm->foeSupported())
        {
            return GRCM_ERR_NOT_READY;
        }

        if (!client->shm->pushFoe(*request, sequence))
        {
            return GRCM_ERR_QUEUE;
        }

        return GRCM_OK;
    }

    grcm_result grcm_client_foe_poll(grcm_client_t *client, uint64_t sequence,
                                     grcm_foe_progress *progress)
    {
        if (client == nullptr || progress == nullptr)
        {
            return GRCM_ERR_INVALID;
        }

        grcm_foe_progress snapshot{};
        if (!client->shm->readFoeProgress(sequence, snapshot))
        {
            return GRCM_NO_DATA;
        }

        *progress = snapshot;
        return GRCM_OK;
    }

    grcm_result grcm_client_foe_wait(grcm_client_t *client, uint64_t sequence, uint32_t timeout_ms,
                                     grcm_foe_progress_cb progress_cb, void *user,
                                     grcm_foe_progress *result)
    {
        if (client == nullptr || sequence == 0)
        {
            return GRCM_ERR_INVALID;
        }

        return waitFoe(client, sequence, timeout_ms, progress_cb, user, result);
    }

    grcm_result grcm_client_foe_write_path(grcm_client_t *client, const grcm_foe_request *request,
                                           uint32_t timeout_ms, grcm_foe_progress_cb progress_cb,
                                           void *user, grcm_foe_progress *result)
    {
        if (client == nullptr || request == nullptr)
        {
            return GRCM_ERR_INVALID;
        }

        uint64_t sequence = 0;
        const grcm_result pushed = grcm_client_foe_push(client, request, &sequence);
        if (pushed != GRCM_OK)
        {
            return pushed;
        }

        const uint32_t waitMs = timeout_ms != 0 ? timeout_ms : request->timeout_ms;
        return waitFoe(client, sequence, waitMs, progress_cb, user, result);
    }

    grcm_result grcm_client_export_esi_xml(grcm_client_t *client, const char *directory,
                                           size_t *file_count)
    {
        if (client == nullptr || directory == nullptr || directory[0] == '\0')
        {
            return GRCM_ERR_INVALID;
        }

        std::vector<uint8_t> descriptor;
        if (!client->shm->readDescriptor(descriptor))
        {
            return GRCM_ERR_NOT_READY;
        }

        DexRobot::GrcmEsiMap map;
        std::string error;
        if (!DexRobot::parseGrcmSegmentMap(descriptor.data(), descriptor.size(), map, error))
        {
            return GRCM_ERR_PROTOCOL;
        }

        size_t count = 0;
        if (!DexRobot::writeGrcmEsiXmlFiles(map, directory, count, error))
        {
            return GRCM_ERR_INTERNAL;
        }

        if (file_count != nullptr)
        {
            *file_count = count;
        }

        return GRCM_OK;
    }

    grcm_result grcm_client_export_slave_esi_xml(grcm_client_t *client, uint16_t slave, char **xml,
                                                 size_t *size)
    {
        if (client == nullptr || xml == nullptr || size == nullptr)
        {
            return GRCM_ERR_INVALID;
        }

        *xml = nullptr;
        *size = 0;

        std::vector<uint8_t> descriptor;
        if (!client->shm->readDescriptor(descriptor))
        {
            return GRCM_ERR_NOT_READY;
        }

        DexRobot::GrcmEsiMap map;
        std::string parseError;
        if (!DexRobot::parseGrcmSegmentMap(descriptor.data(), descriptor.size(), map, parseError))
        {
            return GRCM_ERR_PROTOCOL;
        }

        const auto it = std::find_if(map.slaves.begin(), map.slaves.end(),
                                     [slave](const DexRobot::GrcmEsiSlave &entry)
                                     {
                                         return entry.slave == slave;
                                     });

        if (it == map.slaves.end())
        {
            return GRCM_ERR_INVALID;
        }

        std::string document;
        std::string renderError;
        if (!DexRobot::renderGrcmEsiXml(*it, map, document, renderError))
        {
            return GRCM_ERR_INTERNAL;
        }

        auto *buffer = static_cast<char *>(std::malloc(document.size() + 1));
        if (buffer == nullptr)
        {
            return GRCM_ERR_INTERNAL;
        }

        std::memcpy(buffer, document.data(), document.size());
        buffer[document.size()] = '\0';
        *xml = buffer;
        *size = document.size();
        return GRCM_OK;
    }

    grcm_result grcm_client_foe_write(grcm_client_t *client, uint16_t slave, uint32_t password,
                                      const char *filename, const void *data, size_t length,
                                      uint32_t timeout_ms, grcm_foe_progress_cb progress_cb,
                                      void *user, grcm_foe_progress *result)
    {
        if (client == nullptr || data == nullptr || length == 0 ||
            length > GRCM_MAX_FOE_IMAGE_BYTES)
        {
            return GRCM_ERR_INVALID;
        }

        if (!client->shm->foeSupported())
        {
            return GRCM_ERR_NOT_READY;
        }

#if defined(__linux__)
        std::string sourcePath;
        const int fd = createFoeMemfd(data, length, sourcePath);
        if (fd < 0)
        {
            return GRCM_ERR_INTERNAL;
        }

        grcm_foe_request request{};
        request.slave = slave;
        request.password = password;
        request.timeout_ms = timeout_ms != 0 ? timeout_ms : kDefaultFoeTimeoutMs;
        request.data_offset = 0;
        request.data_length = length;
        request.source_kind = GRCM_FOE_SOURCE_MEMFD;
        std::snprintf(request.source_path, sizeof(request.source_path), "%s", sourcePath.c_str());

        const char *name = filename;
        if (name == nullptr || name[0] == '\0')
        {
            name = GRCM_FOE_DEFAULT_FILENAME;
        }

        std::snprintf(request.filename, sizeof(request.filename), "%s", name);

        const grcm_result rc =
            grcm_client_foe_write_path(client, &request, timeout_ms, progress_cb, user, result);
        ::close(fd);
        return rc;
#elif defined(_WIN32)
        char directory[MAX_PATH]{}, sourcePath[MAX_PATH]{};
        if (!GetTempPathA(MAX_PATH, directory) ||
            !GetTempFileNameA(directory, "gcm", 0, sourcePath))
        {
            return GRCM_ERR_INTERNAL;
        }

        HANDLE file = CreateFileA(sourcePath, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ,
                                  nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, nullptr);
        if (file == INVALID_HANDLE_VALUE)
        {
            DeleteFileA(sourcePath);
            return GRCM_ERR_INTERNAL;
        }

        DWORD written = 0;
        const bool ok = WriteFile(file, data, static_cast<DWORD>(length), &written, nullptr) &&
                        written == length && FlushFileBuffers(file);
        CloseHandle(file);
        if (!ok || std::strlen(sourcePath) >= sizeof(grcm_foe_request{}.source_path))
        {
            DeleteFileA(sourcePath);
            return GRCM_ERR_INTERNAL;
        }

        grcm_foe_request request{};
        request.slave = slave;
        request.password = password;
        request.timeout_ms = timeout_ms ? timeout_ms : kDefaultFoeTimeoutMs;
        request.data_length = length;
        request.source_kind = GRCM_FOE_SOURCE_FILE;
        std::snprintf(request.source_path, sizeof(request.source_path), "%s", sourcePath);
        std::snprintf(request.filename, sizeof(request.filename), "%s",
                      filename && *filename ? filename : GRCM_FOE_DEFAULT_FILENAME);
        const auto rc =
            grcm_client_foe_write_path(client, &request, timeout_ms, progress_cb, user, result);
        DeleteFileA(sourcePath);
        return rc;
#else
        (void)slave;
        (void)password;
        (void)filename;
        (void)timeout_ms;
        (void)progress_cb;
        (void)user;
        (void)result;
        return GRCM_ERR_INTERNAL;
#endif
    }

} // extern "C"
