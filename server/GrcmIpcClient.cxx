/**
* This software is dual-licensed under GPLv3 and a commercial
* license. See the file LICENSE.md distributed with this software for
* full license information.
*
* Date: Oct 23rd, 2026
* Author: Zuo, Ruoyu
*
**/

// Public C ABI implementation. Third-party applications link
// libgrcm_ipc_client and include grcm_ipc.h; this file is the only place
// that bridges the public ABI to the internal GCMServerRWMem class.

#include "grcm_ipc.h"

#include "GCMServerRWMem.hxx"

#include <sys/ipc.h>
#include <sys/shm.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <thread>
#include <vector>

struct grcm_client
{
    std::unique_ptr<DexRobot::GCMServerRWMem> shm;
};

namespace
{

grcm_result copyPdo(const DexRobot::GCMServerRWMem::PdoFrame &source,
                    grcm_pdo_frame *target)
{
    if (target == nullptr)
        return GRCM_ERR_INVALID;

    std::memset(target, 0, sizeof(*target));
    target->sequence      = source.sequence;
    target->timestamp_us  = source.timestampUs;
    target->wkc           = source.wkc;
    target->input_length  = source.inputLength;
    target->output_length = source.outputLength;
    std::memcpy(target->inputs, source.inputs,
                source.inputLength <= GRCM_MAX_PDO_INPUT_BYTES
                    ? source.inputLength : GRCM_MAX_PDO_INPUT_BYTES);
    std::memcpy(target->outputs, source.outputs,
                source.outputLength <= GRCM_MAX_PDO_OUTPUT_BYTES
                    ? source.outputLength : GRCM_MAX_PDO_OUTPUT_BYTES);
    return GRCM_OK;
}

grcm_result copySdoResponse(const DexRobot::GCMServerRWMem::SdoResponse &source,
                            grcm_sdo_response *target)
{
    if (target == nullptr)
        return GRCM_ERR_INVALID;

    std::memset(target, 0, sizeof(*target));
    target->request_sequence = source.requestSequence;
    target->timestamp_us     = source.timestampUs;
    target->status           = source.status;
    target->native_code      = source.nativeCode;
    target->slave            = source.slave;
    target->index            = source.index;
    target->subindex         = source.subindex;
    target->read             = source.read;
    target->data_length      = source.dataLength;
    std::memcpy(target->data, source.data,
                source.dataLength <= GRCM_MAX_SDO_DATA_BYTES
                    ? source.dataLength : GRCM_MAX_SDO_DATA_BYTES);
    return GRCM_OK;
}

grcm_result toInternalSdo(const grcm_sdo_request *request,
                          DexRobot::GCMServerRWMem::SdoRequest &internal)
{
    if (request == nullptr || request->data_length > GRCM_MAX_SDO_DATA_BYTES)
        return GRCM_ERR_INVALID;

    internal.slave          = request->slave;
    internal.index          = request->index;
    internal.subindex       = request->subindex;
    internal.read           = request->read;
    internal.completeAccess = request->complete_access;
    internal.dataLength     = request->data_length;
    std::memcpy(internal.data, request->data, request->data_length);
    return GRCM_OK;
}

grcm_result snapshotRegistry(grcm_registry &snapshot)
{
    const int id = ::shmget(static_cast<key_t>(GRCM_REGISTRY_KEY), 0, 0);
    if (id < 0)
        return GRCM_ERR_NOT_READY;

    void *base = ::shmat(id, nullptr, SHM_RDONLY);
    if (base == reinterpret_cast<void *>(-1))
        return GRCM_ERR_ATTACH;

    auto *live = static_cast<grcm_registry *>(base);
    grcm_result result = GRCM_ERR_PROTOCOL;

    for (int attempt = 0; attempt < 16; ++attempt)
    {
        const uint64_t first =
            std::atomic_ref<uint64_t>(live->header.write_seq)
                .load(std::memory_order_acquire);

        if ((first & 1u) != 0)
        {
            std::this_thread::yield();
            continue;
        }

        if (live->header.magic != GRCM_REGISTRY_MAGIC
            || live->header.version != GRCM_IPC_ABI_VERSION)
        {
            result = GRCM_ERR_PROTOCOL;
            break;
        }

        std::memcpy(&snapshot, live, sizeof(snapshot));
        std::atomic_thread_fence(std::memory_order_acquire);

        const uint64_t second =
            std::atomic_ref<uint64_t>(live->header.write_seq)
                .load(std::memory_order_acquire);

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

} // namespace

extern "C" {

grcm_result grcm_client_open(grcm_client_t **client)
{
    if (client == nullptr)
        return GRCM_ERR_INVALID;

    *client = nullptr;

    auto *handle = new (std::nothrow) grcm_client;
    if (handle == nullptr)
        return GRCM_ERR_INTERNAL;

    handle->shm = std::make_unique<DexRobot::GCMServerRWMem>(
        static_cast<key_t>(GRCM_IPC_KEY));

    if (!handle->shm->open(false))
    {
        delete handle;
        return GRCM_ERR_ATTACH;
    }

    *client = handle;
    return GRCM_OK;
}

grcm_result grcm_client_list_groups(grcm_group_info *groups,
                                    const size_t capacity, size_t *count)
{
    if (count == nullptr || (groups == nullptr && capacity > 0))
        return GRCM_ERR_INVALID;

    *count = 0;

    grcm_registry snapshot{};
    const grcm_result rc = snapshotRegistry(snapshot);
    if (rc != GRCM_OK)
        return rc;

    size_t written = 0;
    for (uint32_t i = 0; i < GRCM_MAX_GROUPS && written < capacity; ++i)
    {
        if (snapshot.groups[i].state != GRCM_GROUP_ACTIVE
            || snapshot.groups[i].name[0] == '\0')
        {
            continue;
        }

        groups[written++] = snapshot.groups[i];
    }

    *count = written;
    return GRCM_OK;
}

grcm_result grcm_client_open_group(grcm_client_t **client,
                                   const char *group_name)
{
    if (client == nullptr || group_name == nullptr || *group_name == '\0')
        return GRCM_ERR_INVALID;

    if (std::strlen(group_name) >= GRCM_MAX_GROUP_NAME)
        return GRCM_ERR_INVALID;

    *client = nullptr;

    grcm_group_info entries[GRCM_MAX_GROUPS]{};
    size_t count = 0;
    const grcm_result listed =
        grcm_client_list_groups(entries, GRCM_MAX_GROUPS, &count);
    if (listed != GRCM_OK)
        return listed;

    for (size_t i = 0; i < count; ++i)
    {
        if (entries[i].state != GRCM_GROUP_ACTIVE
            || std::strncmp(entries[i].name, group_name,
                            GRCM_MAX_GROUP_NAME) != 0)
        {
            continue;
        }

        auto *handle = new (std::nothrow) grcm_client;
        if (handle == nullptr)
            return GRCM_ERR_INTERNAL;

        handle->shm = std::make_unique<DexRobot::GCMServerRWMem>(
            static_cast<key_t>(entries[i].key));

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

void grcm_client_close(grcm_client_t *client)
{
    delete client;
}

grcm_result grcm_client_get_descriptor(grcm_client_t *client,
                                       uint8_t **data, size_t *size)
{
    if (client == nullptr || data == nullptr || size == nullptr)
        return GRCM_ERR_INVALID;

    *data = nullptr;
    *size = 0;

    std::vector<uint8_t> descriptor;
    if (!client->shm->readDescriptor(descriptor))
        return GRCM_ERR_NOT_READY;

    auto *buffer = static_cast<uint8_t *>(std::malloc(descriptor.size()));
    if (buffer == nullptr)
        return GRCM_ERR_INTERNAL;

    std::memcpy(buffer, descriptor.data(), descriptor.size());
    *data = buffer;
    *size = descriptor.size();
    return GRCM_OK;
}

void grcm_client_free(void *ptr)
{
    std::free(ptr);
}

grcm_result grcm_client_pdo_next(grcm_client_t *client, uint64_t *cursor,
                                 grcm_pdo_frame *frame)
{
    if (client == nullptr || cursor == nullptr || frame == nullptr)
        return GRCM_ERR_INVALID;

    DexRobot::GCMServerRWMem::PdoFrame source;
    if (!client->shm->readPdoFrame(*cursor, source))
        return GRCM_NO_DATA;

    return copyPdo(source, frame);
}

grcm_result grcm_client_pdo_latest(grcm_client_t *client,
                                   grcm_pdo_frame *frame)
{
    if (client == nullptr || frame == nullptr)
        return GRCM_ERR_INVALID;

    DexRobot::GCMServerRWMem::PdoFrame source;
    if (!client->shm->readLatestPdo(source))
        return GRCM_NO_DATA;

    return copyPdo(source, frame);
}

grcm_result grcm_client_pdo_write(grcm_client_t *client,
                                  const grcm_pdo_output *output)
{
    if (client == nullptr || output == nullptr)
        return GRCM_ERR_INVALID;

    if (output->output_length == 0
        || output->output_length > GRCM_MAX_PDO_OUTPUT_BYTES)
    {
        return GRCM_ERR_INVALID;
    }

    if (!client->shm->pushPdoOutput(output->outputs, output->output_length,
                                    output->slave_mask))
    {
        return GRCM_ERR_QUEUE;
    }

    return GRCM_OK;
}

grcm_result grcm_client_sdo_transfer(grcm_client_t *client,
                                     const grcm_sdo_request *request,
                                     grcm_sdo_response *response,
                                     uint32_t timeout_ms)
{
    if (client == nullptr || request == nullptr || response == nullptr)
        return GRCM_ERR_INVALID;

    DexRobot::GCMServerRWMem::SdoRequest internal;
    const grcm_result converted = toInternalSdo(request, internal);
    if (converted != GRCM_OK)
        return converted;

    // Start at the current response head so old completions are ignored.
    uint64_t cursor = client->shm->sdoResponseSeq();

    uint64_t sequence = 0;
    if (!client->shm->pushSdo(internal, &sequence))
        return GRCM_ERR_QUEUE;

    const auto deadline = std::chrono::steady_clock::now()
                          + std::chrono::milliseconds(timeout_ms > 0 ? timeout_ms : 1);

    DexRobot::GCMServerRWMem::SdoResponse source;

    while (std::chrono::steady_clock::now() < deadline)
    {
        while (client->shm->readSdoResponse(cursor, source))
        {
            if (source.requestSequence == sequence)
                return copySdoResponse(source, response);
        }

        std::this_thread::sleep_for(std::chrono::microseconds(100));
    }

    return GRCM_ERR_TIMEOUT;
}

grcm_result grcm_client_sdo_push(grcm_client_t *client,
                                 const grcm_sdo_request *request,
                                 uint64_t *sequence)
{
    if (client == nullptr || request == nullptr)
        return GRCM_ERR_INVALID;

    DexRobot::GCMServerRWMem::SdoRequest internal;
    const grcm_result converted = toInternalSdo(request, internal);
    if (converted != GRCM_OK)
        return converted;

    if (!client->shm->pushSdo(internal, sequence))
        return GRCM_ERR_QUEUE;

    return GRCM_OK;
}

grcm_result grcm_client_sdo_next(grcm_client_t *client, uint64_t *cursor,
                                 grcm_sdo_response *response)
{
    if (client == nullptr || cursor == nullptr || response == nullptr)
        return GRCM_ERR_INVALID;

    DexRobot::GCMServerRWMem::SdoResponse source;
    if (!client->shm->readSdoResponse(*cursor, source))
        return GRCM_NO_DATA;

    return copySdoResponse(source, response);
}

int32_t grcm_client_sdo_status(grcm_client_t *client, uint64_t sequence)
{
    if (client == nullptr)
        return -1;

    return client->shm->sdoStatus(sequence);
}

} // extern "C"
