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

#include "GCMServerRWMem.hxx"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <sstream>
#include <thread>

namespace DexRobot
{

namespace
{

static_assert(std::atomic_ref<uint64_t>::is_always_lock_free);
static_assert(std::atomic_ref<uint32_t>::is_always_lock_free);

constexpr uint64_t INVALID_SEQUENCE = std::numeric_limits<uint64_t>::max();

bool processAlive(const int32_t pid)
{
    if (pid <= 0)
    {
        return false;
    }

    if (::kill(pid, 0) == 0)
    {
        return true;
    }

    return errno == EPERM;
}

bool initProcessSharedMutex(pthread_mutex_t *mutex)
{
    pthread_mutexattr_t attr;
    if (pthread_mutexattr_init(&attr) != 0)
    {
        return false;
    }

    bool ok = pthread_mutexattr_setpshared(&attr, PTHREAD_PROCESS_SHARED) == 0;
    if (ok)
    {
        ok = pthread_mutexattr_setrobust(&attr, PTHREAD_MUTEX_ROBUST) == 0;
    }

    if (ok)
    {
        ok = pthread_mutex_init(mutex, &attr) == 0;
    }

    pthread_mutexattr_destroy(&attr);
    return ok;
}

bool lockRobust(pthread_mutex_t *mutex)
{
    const int rc = pthread_mutex_lock(mutex);

    if (rc == EOWNERDEAD)
    {
        (void)pthread_mutex_consistent(mutex);
        return true;
    }

    return rc == 0;
}

} // namespace

GCMServerRWMem::GCMServerRWMem(const key_t key, const Config &config) : key_(key), config_(config)
{
}

GCMServerRWMem::~GCMServerRWMem()
{
    close();
}

size_t GCMServerRWMem::alignUp(const size_t value, const size_t alignment)
{
    return (value + alignment - 1) & ~(alignment - 1);
}

size_t GCMServerRWMem::headerOffset() noexcept
{
    return alignUp(sizeof(PublicPrefix) + MAX_DESCRIPTOR_BYTES, alignof(SharedHeader));
}

size_t GCMServerRWMem::computeSize(const Config &config) noexcept
{
    size_t offset = headerOffset() + sizeof(SharedHeader);

    offset = alignUp(offset, alignof(PdoFrame));
    offset += static_cast<size_t>(config.pdoQueueDepth) * sizeof(PdoFrame);

    offset = alignUp(offset, alignof(PdoOutputFrame));
    offset += static_cast<size_t>(config.pdoOutputQueueDepth) * sizeof(PdoOutputFrame);

    offset = alignUp(offset, alignof(SdoRequest));
    offset += static_cast<size_t>(config.sdoQueueDepth) * sizeof(SdoRequest);

    offset = alignUp(offset, alignof(SdoResponse));
    offset += static_cast<size_t>(config.sdoResponseQueueDepth) * sizeof(SdoResponse);

    return offset;
}

size_t GCMServerRWMem::segmentSize() const noexcept
{
    if (header_ != nullptr)
    {
        return static_cast<size_t>(header_->totalSize);
    }

    return computeSize(config_);
}

GCMServerRWMem::PdoFrame *GCMServerRWMem::pdoFrames() const
{
    return reinterpret_cast<PdoFrame *>(static_cast<char *>(base_) + header_->pdoFramesOffset);
}

GCMServerRWMem::PdoOutputFrame *GCMServerRWMem::pdoOutputs() const
{
    return reinterpret_cast<PdoOutputFrame *>(static_cast<char *>(base_) +
                                              header_->pdoOutputOffset);
}

GCMServerRWMem::SdoRequest *GCMServerRWMem::sdoRequests() const
{
    return reinterpret_cast<SdoRequest *>(static_cast<char *>(base_) + header_->sdoRequestsOffset);
}

GCMServerRWMem::SdoResponse *GCMServerRWMem::sdoResponses() const
{
    return reinterpret_cast<SdoResponse *>(static_cast<char *>(base_) +
                                           header_->sdoResponsesOffset);
}

GCMServerRWMem::LayoutDescription GCMServerRWMem::describe() const
{
    LayoutDescription description;

    description.abiVersion = ABI_VERSION;
    description.layoutVersion = LAYOUT_VERSION;
    description.key = static_cast<uint32_t>(key_);
    description.segmentSize = segmentSize();

    description.pdoSlotStride = sizeof(PdoFrame);
    description.pdoOutputSlotStride = sizeof(PdoOutputFrame);
    description.sdoSlotStride = sizeof(SdoRequest);
    description.sdoResponseSlotStride = sizeof(SdoResponse);

    if (header_ != nullptr)
    {
        description.pdoFramesOffset = header_->pdoFramesOffset;
        description.pdoOutputOffset = header_->pdoOutputOffset;
        description.sdoRequestsOffset = header_->sdoRequestsOffset;
        description.sdoResponsesOffset = header_->sdoResponsesOffset;

        description.config.pdoQueueDepth = header_->pdoDepth;
        description.config.pdoOutputQueueDepth = header_->pdoOutputDepth;
        description.config.sdoQueueDepth = header_->sdoDepth;
        description.config.sdoResponseQueueDepth = header_->sdoResponseDepth;
        description.config.maxSlaves = header_->maxSlaves;
        description.config.pdoInputBytes = header_->maxPdoInputBytes;
        description.config.pdoOutputBytes = header_->maxPdoOutputBytes;
        description.config.sdoDataBytes = header_->maxSdoDataBytes;
        description.config.pdoLayoutVersion = header_->pdoLayoutVersion;
        description.config.sdoLayoutVersion = header_->sdoLayoutVersion;
        description.config.slaveGroupEdition = header_->slaveGroupEdition;

        description.pdoLayoutVersion = header_->pdoLayoutVersion;
        description.sdoLayoutVersion = header_->sdoLayoutVersion;
        description.slaveGroupEdition = header_->slaveGroupEdition;

        description.foeSupported = header_->foeSupported != 0;
        description.foeMaxImageBytes = header_->foeMaxImageBytes;
    }
    else
    {
        description.config = config_;
        description.pdoLayoutVersion = config_.pdoLayoutVersion;
        description.sdoLayoutVersion = config_.sdoLayoutVersion;
        description.slaveGroupEdition = config_.slaveGroupEdition;
        description.foeSupported = true;
        description.foeMaxImageBytes = GRCM_MAX_FOE_IMAGE_BYTES;

        size_t offset = headerOffset() + sizeof(SharedHeader);
        offset = alignUp(offset, alignof(PdoFrame));
        description.pdoFramesOffset = offset;
        offset += static_cast<size_t>(config_.pdoQueueDepth) * sizeof(PdoFrame);
        offset = alignUp(offset, alignof(PdoOutputFrame));
        description.pdoOutputOffset = offset;
        offset += static_cast<size_t>(config_.pdoOutputQueueDepth) * sizeof(PdoOutputFrame);
        offset = alignUp(offset, alignof(SdoRequest));
        description.sdoRequestsOffset = offset;
        offset += static_cast<size_t>(config_.sdoQueueDepth) * sizeof(SdoRequest);
        offset = alignUp(offset, alignof(SdoResponse));
        description.sdoResponsesOffset = offset;
    }

    return description;
}

bool GCMServerRWMem::probeSegment(const int shmid) noexcept
{
    if (shmid < 0)
    {
        return false;
    }

    shmid_ds ds{};
    if (::shmctl(shmid, IPC_STAT, &ds) != 0)
    {
        return false;
    }

    void *base = ::shmat(shmid, nullptr, SHM_RDONLY);
    if (base == reinterpret_cast<void *>(-1))
    {
        return false;
    }

    auto *prefix = static_cast<const PublicPrefix *>(base);
    const uint32_t magic = std::atomic_ref<uint32_t>(const_cast<uint32_t &>(prefix->magic))
                               .load(std::memory_order_acquire);

    bool valid = magic == MAGIC && prefix->abi_version == ABI_VERSION &&
                 prefix->prefix_size == sizeof(PublicPrefix) &&
                 prefix->data_layout_version == LAYOUT_VERSION &&
                 prefix->segment_size >= sizeof(PublicPrefix) + MAX_DESCRIPTOR_BYTES &&
                 prefix->segment_size <= static_cast<uint64_t>(ds.shm_segsz);

    if (valid)
    {
        const size_t headerOff = headerOffset();
        if (headerOff + sizeof(SharedHeader) <= ds.shm_segsz)
        {
            auto *header =
                reinterpret_cast<const SharedHeader *>(static_cast<const char *>(base) + headerOff);
            valid = header->magic == MAGIC && header->version == LAYOUT_VERSION;
        }
        else
        {
            valid = false;
        }

    }

    ::shmdt(base);
    return valid;
}

size_t GCMServerRWMem::reclaimStaleSegments()
{
    std::ifstream table("/proc/sysvipc/shm");
    if (!table)
    {
        return 0;
    }

    std::string line;
    std::getline(table, line); // column header

    size_t removed = 0;

    while (std::getline(table, line))
    {
        std::istringstream row(line);

        unsigned long key = 0;
        int shmid = 0;
        if (!(row >> key >> shmid) || shmid < 0)
        {
            continue;
        }

        shmid_ds status{};
        if (::shmctl(shmid, IPC_STAT, &status) != 0)
        {
            continue;
        }

        if (status.shm_segsz < static_cast<size_t>(headerOffset() + sizeof(SharedHeader)))
        {
            continue;
        }

        void *base = ::shmat(shmid, nullptr, SHM_RDONLY);
        if (base == reinterpret_cast<void *>(-1))
        {
            continue;
        }

        auto *prefix = static_cast<const PublicPrefix *>(base);
        const uint32_t magic = std::atomic_ref<uint32_t>(const_cast<uint32_t &>(prefix->magic))
                                   .load(std::memory_order_acquire);

        bool stale = false;

        if (magic == MAGIC && prefix->abi_version == ABI_VERSION &&
            prefix->prefix_size == sizeof(PublicPrefix) &&
            prefix->data_layout_version == LAYOUT_VERSION &&
            prefix->segment_size <= static_cast<uint64_t>(status.shm_segsz))
        {
            auto *header = reinterpret_cast<const SharedHeader *>(static_cast<const char *>(base) +
                                                                  headerOffset());

            if (header->magic == MAGIC && header->version == LAYOUT_VERSION &&
                header->headerSize == sizeof(SharedHeader))
            {
                stale = !processAlive(header->ownerPid);
            }

        }

        ::shmdt(base);

        if (stale && ::shmctl(shmid, IPC_RMID, nullptr) == 0)
        {
            ++removed;
        }

    }

    return removed;
}

bool GCMServerRWMem::publishDescriptor(const void *data, const size_t length)
{
    if (prefix_ == nullptr || data == nullptr || length == 0 || length > MAX_DESCRIPTOR_BYTES)
    {
        return false;
    }

    std::memcpy(static_cast<char *>(base_) + prefix_->descriptor_offset, data, length);

    std::atomic_thread_fence(std::memory_order_release);
    std::atomic_ref<uint32_t>(prefix_->descriptor_length)
        .store(static_cast<uint32_t>(length), std::memory_order_release);
    return true;
}

bool GCMServerRWMem::readDescriptor(std::vector<uint8_t> &data) const
{
    if (prefix_ == nullptr)
    {
        return false;
    }

    const uint32_t length =
        std::atomic_ref<uint32_t>(prefix_->descriptor_length).load(std::memory_order_acquire);

    if (length == 0 || length > MAX_DESCRIPTOR_BYTES)
    {
        return false;
    }

    data.resize(length);
    std::memcpy(data.data(), static_cast<const char *>(base_) + prefix_->descriptor_offset, length);

    std::atomic_thread_fence(std::memory_order_acquire);
    return std::atomic_ref<uint32_t>(prefix_->descriptor_length).load(std::memory_order_acquire) ==
           length;
}

bool GCMServerRWMem::initialize(PublicPrefix *prefix, SharedHeader *header, const size_t size) const
{
    std::memset(prefix, 0, size);

    prefix->magic = 0; // published last
    prefix->abi_version = ABI_VERSION;
    prefix->prefix_size = static_cast<uint16_t>(sizeof(PublicPrefix));
    prefix->segment_size = size;
    prefix->descriptor_offset = static_cast<uint32_t>(sizeof(PublicPrefix));
    prefix->descriptor_length = 0;
    prefix->data_layout_version = LAYOUT_VERSION;
    prefix->reserved = 0;

    header->magic = MAGIC;
    header->version = LAYOUT_VERSION;
    header->headerSize = static_cast<uint32_t>(sizeof(SharedHeader));
    header->pdoDepth = config_.pdoQueueDepth;
    header->pdoOutputDepth = config_.pdoOutputQueueDepth;
    header->sdoDepth = config_.sdoQueueDepth;
    header->sdoResponseDepth = config_.sdoResponseQueueDepth;
    header->maxSlaves = config_.maxSlaves;
    header->pdoLayoutVersion = config_.pdoLayoutVersion;
    header->sdoLayoutVersion = config_.sdoLayoutVersion;
    header->slaveGroupEdition = config_.slaveGroupEdition;
    header->maxPdoInputBytes = config_.pdoInputBytes;
    header->maxPdoOutputBytes = config_.pdoOutputBytes;
    header->maxSdoDataBytes = config_.sdoDataBytes;
    header->totalSize = size;
    header->ownerPid = static_cast<int32_t>(::getpid());
    header->layoutCount = 0;
    header->pdoWriteSeq = 0;
    header->pdoOutputWriteSeq = 0;
    header->pdoOutputTail = 0;
    header->sdoResponseWriteSeq = 0;
    header->sdoHead = 0;
    header->sdoTail = 0;

    header->foeSupported = 1;
    header->foeMaxImageBytes = GRCM_MAX_FOE_IMAGE_BYTES;
    header->foeRequestSeq = 0;
    header->foeActiveSeq = 0;
    header->foeState = GRCM_FOE_STATE_FREE;
    header->foeReserved = 0;
    header->foeProgressSeq = 0;
    header->foeRequest = FoeRequest{};
    header->foeProgress = FoeProgress{};

    size_t offset = headerOffset() + sizeof(SharedHeader);

    offset = alignUp(offset, alignof(PdoFrame));
    header->pdoFramesOffset = offset;
    offset += static_cast<size_t>(config_.pdoQueueDepth) * sizeof(PdoFrame);

    offset = alignUp(offset, alignof(PdoOutputFrame));
    header->pdoOutputOffset = offset;
    offset += static_cast<size_t>(config_.pdoOutputQueueDepth) * sizeof(PdoOutputFrame);

    offset = alignUp(offset, alignof(SdoRequest));
    header->sdoRequestsOffset = offset;
    offset += static_cast<size_t>(config_.sdoQueueDepth) * sizeof(SdoRequest);

    offset = alignUp(offset, alignof(SdoResponse));
    header->sdoResponsesOffset = offset;

    if (!initProcessSharedMutex(&header->pdoOutputMutex))
    {
        return false;
    }

    if (!initProcessSharedMutex(&header->sdoMutex))
    {
        return false;
    }

    if (!initProcessSharedMutex(&header->rulesMutex))
    {
        return false;
    }

    if (!initProcessSharedMutex(&header->foeMutex))
    {
        return false;
    }

    std::atomic_thread_fence(std::memory_order_release);
    std::atomic_ref<uint32_t>(prefix->magic).store(MAGIC, std::memory_order_release);
    return true;
}

bool GCMServerRWMem::validateOwner(const PublicPrefix *prefix, const SharedHeader *header,
                                   const size_t size) const
{
    std::string error;
    if (!config_.validate(error))
    {
        return false;
    }

    const uint32_t magic = std::atomic_ref<uint32_t>(const_cast<uint32_t &>(prefix->magic))
                               .load(std::memory_order_acquire);

    const uint64_t descriptorEnd =
        static_cast<uint64_t>(prefix->descriptor_offset) + prefix->descriptor_length;

    return magic == MAGIC && prefix->abi_version == ABI_VERSION &&
           prefix->prefix_size == sizeof(PublicPrefix) && prefix->segment_size == size &&
           prefix->descriptor_offset == sizeof(PublicPrefix) &&
           prefix->data_layout_version == LAYOUT_VERSION && descriptorEnd <= headerOffset() &&
           header->magic == MAGIC && header->version == LAYOUT_VERSION &&
           header->headerSize == sizeof(SharedHeader) && header->totalSize == size &&
           header->pdoDepth == config_.pdoQueueDepth &&
           header->pdoOutputDepth == config_.pdoOutputQueueDepth &&
           header->sdoDepth == config_.sdoQueueDepth &&
           header->sdoResponseDepth == config_.sdoResponseQueueDepth &&
           header->maxSlaves == config_.maxSlaves &&
           header->pdoLayoutVersion == config_.pdoLayoutVersion &&
           header->sdoLayoutVersion == config_.sdoLayoutVersion &&
           header->slaveGroupEdition == config_.slaveGroupEdition &&
           header->maxPdoInputBytes == config_.pdoInputBytes &&
           header->maxPdoOutputBytes == config_.pdoOutputBytes &&
           header->maxSdoDataBytes == config_.sdoDataBytes && header->foeSupported == 1 &&
           header->foeMaxImageBytes == GRCM_MAX_FOE_IMAGE_BYTES;
}

bool GCMServerRWMem::validateClient(const PublicPrefix *prefix, const SharedHeader *header,
                                    const size_t shmSize) const
{
    const uint32_t magic = std::atomic_ref<uint32_t>(const_cast<uint32_t &>(prefix->magic))
                               .load(std::memory_order_acquire);

    if (magic != MAGIC || prefix->abi_version != ABI_VERSION ||
        prefix->prefix_size != sizeof(PublicPrefix) ||
        prefix->descriptor_offset != sizeof(PublicPrefix) ||
        prefix->data_layout_version != LAYOUT_VERSION)
    {
        return false;
    }

    const uint64_t total = prefix->segment_size;

    if (total > static_cast<uint64_t>(shmSize) || total < headerOffset() + sizeof(SharedHeader))
    {
        return false;
    }

    const uint64_t descriptorEnd =
        static_cast<uint64_t>(prefix->descriptor_offset) + prefix->descriptor_length;

    if (descriptorEnd > headerOffset())
    {
        return false;
    }

    if (header->magic != MAGIC || header->version != LAYOUT_VERSION ||
        header->headerSize != sizeof(SharedHeader) || header->totalSize != total ||
        header->foeSupported != 1 || header->foeMaxImageBytes != GRCM_MAX_FOE_IMAGE_BYTES)
    {
        return false;
    }

    Config config;
    config.pdoQueueDepth = header->pdoDepth;
    config.pdoOutputQueueDepth = header->pdoOutputDepth;
    config.sdoQueueDepth = header->sdoDepth;
    config.sdoResponseQueueDepth = header->sdoResponseDepth;
    config.maxSlaves = header->maxSlaves;
    config.pdoLayoutVersion = header->pdoLayoutVersion;
    config.sdoLayoutVersion = header->sdoLayoutVersion;
    config.slaveGroupEdition = header->slaveGroupEdition;
    config.pdoInputBytes = header->maxPdoInputBytes;
    config.pdoOutputBytes = header->maxPdoOutputBytes;
    config.sdoDataBytes = header->maxSdoDataBytes;

    std::string error;
    if (!config.validate(error))
    {
        return false;
    }

    const auto within = [&](const uint64_t offset, const uint64_t depth, const uint64_t stride)
    {
        return offset >= headerOffset() + sizeof(SharedHeader) && offset + depth * stride <= total;
    };

    return within(header->pdoFramesOffset, header->pdoDepth, sizeof(PdoFrame)) &&
           within(header->pdoOutputOffset, header->pdoOutputDepth, sizeof(PdoOutputFrame)) &&
           within(header->sdoRequestsOffset, header->sdoDepth, sizeof(SdoRequest)) &&
           within(header->sdoResponsesOffset, header->sdoResponseDepth, sizeof(SdoResponse));
}

bool GCMServerRWMem::open(const bool createIfMissing)
{
    if (header_ != nullptr)
    {
        return true;
    }

    int id = -1;
    bool created = false;
    size_t size = 0;

    if (createIfMissing)
    {
        std::string configError;
        if (!config_.validate(configError))
        {
            return false;
        }

        size = computeSize(config_);

        id = ::shmget(key_, size, IPC_CREAT | IPC_EXCL | 0666);
        if (id >= 0)
        {
            created = true;
        }
        else if (errno == EEXIST)
        {
            id = ::shmget(key_, 0, 0);
            if (id < 0)
            {
                return false;
            }

            void *existing = ::shmat(id, nullptr, 0);
            if (existing == reinterpret_cast<void *>(-1))
            {
                return false;
            }

            auto *existingHeader =
                reinterpret_cast<SharedHeader *>(static_cast<char *>(existing) + headerOffset());
            const bool alive = processAlive(existingHeader->ownerPid);

            ::shmdt(existing);

            if (alive)
            {
                // Another server owns the segment, regardless of its config.
                return false;
            }

            // Stale segment: remove and create a fresh one.
            ::shmctl(id, IPC_RMID, nullptr);
            id = ::shmget(key_, size, IPC_CREAT | IPC_EXCL | 0666);
            if (id < 0)
            {
                return false;
            }

            created = true;
        }
        else
        {
            return false;
        }

    }
    else
    {
        id = ::shmget(key_, 0, 0);
        if (id < 0)
        {
            return false;
        }

        void *existing = ::shmat(id, nullptr, 0);
        if (existing == reinterpret_cast<void *>(-1))
        {
            return false;
        }

        shmid_ds ds{};
        if (::shmctl(id, IPC_STAT, &ds) != 0)
        {
            ::shmdt(existing);
            return false;
        }

        auto *existingPrefix = static_cast<PublicPrefix *>(existing);
        auto *existingHeader =
            reinterpret_cast<SharedHeader *>(static_cast<char *>(existing) + headerOffset());

        if (!validateClient(existingPrefix, existingHeader, ds.shm_segsz))
        {
            ::shmdt(existing);
            return false;
        }

        config_.pdoQueueDepth = existingHeader->pdoDepth;
        config_.pdoOutputQueueDepth = existingHeader->pdoOutputDepth;
        config_.sdoQueueDepth = existingHeader->sdoDepth;
        config_.sdoResponseQueueDepth = existingHeader->sdoResponseDepth;
        config_.maxSlaves = existingHeader->maxSlaves;
        config_.pdoInputBytes = existingHeader->maxPdoInputBytes;
        config_.pdoOutputBytes = existingHeader->maxPdoOutputBytes;
        config_.sdoDataBytes = existingHeader->maxSdoDataBytes;

        shmId_ = id;
        prefix_ = existingPrefix;
        header_ = existingHeader;
        base_ = existing;
        owner_ = false;
        return true;
    }

    void *base = ::shmat(id, nullptr, 0);
    if (base == reinterpret_cast<void *>(-1))
    {
        if (created)
        {
            ::shmctl(id, IPC_RMID, nullptr);
        }

        return false;
    }

    auto *prefix = static_cast<PublicPrefix *>(base);
    auto *header = reinterpret_cast<SharedHeader *>(static_cast<char *>(base) + headerOffset());

    if (created)
    {
        if (!initialize(prefix, header, size))
        {
            ::shmdt(base);
            ::shmctl(id, IPC_RMID, nullptr);
            return false;
        }

        shmid_ds ds{};
        if (::shmctl(id, IPC_STAT, &ds) == 0)
        {
            ds.shm_perm.mode = 0666;
            (void)::shmctl(id, IPC_SET, &ds);
        }

    }

    shmId_ = id;
    prefix_ = prefix;
    header_ = header;
    base_ = base;
    owner_ = created;
    return true;
}

void GCMServerRWMem::close()
{
    if (header_ == nullptr)
    {
        return;
    }

    if (owner_)
    {
        std::atomic_ref<int32_t>(header_->ownerPid).store(0, std::memory_order_release);
        ::shmdt(base_);
        if (shmId_ >= 0)
        {
            ::shmctl(shmId_, IPC_RMID, nullptr);
        }

    }
    else
    {
        ::shmdt(base_);
    }

    prefix_ = nullptr;
    header_ = nullptr;
    base_ = nullptr;
    shmId_ = -1;
    owner_ = false;
}

bool GCMServerRWMem::publishLayout(const std::vector<SlaveLayout> &layout)
{
    if (header_ == nullptr)
    {
        return false;
    }

    const uint32_t count = layout.size() > header_->maxSlaves
                               ? header_->maxSlaves
                               : static_cast<uint32_t>(layout.size());

    for (uint32_t i = 0; i < count; ++i)
    {
        header_->layout[i] = layout[i];
    }

    for (uint32_t i = count; i < header_->maxSlaves; ++i)
    {
        header_->layout[i] = SlaveLayout{};
    }

    std::atomic_thread_fence(std::memory_order_release);
    std::atomic_ref<uint32_t>(header_->layoutCount).store(count, std::memory_order_release);
    return true;
}

std::vector<GCMServerRWMem::SlaveLayout> GCMServerRWMem::slaveLayout() const
{
    std::vector<SlaveLayout> result;
    if (header_ == nullptr)
    {
        return result;
    }

    const uint32_t count =
        std::atomic_ref<uint32_t>(header_->layoutCount).load(std::memory_order_acquire);

    result.reserve(count < header_->maxSlaves ? count : header_->maxSlaves);
    for (uint32_t i = 0; i < count && i < header_->maxSlaves; ++i)
    {
        result.push_back(header_->layout[i]);
    }

    return result;
}

bool GCMServerRWMem::publishPdo(const int64_t timestampUs, const uint32_t wkc, const void *inputs,
                                const uint16_t inputLength, const void *outputs,
                                const uint16_t outputLength)
{
    if (header_ == nullptr)
    {
        return false;
    }

    if (inputLength > header_->maxPdoInputBytes || outputLength > header_->maxPdoOutputBytes)
    {
        return false;
    }

    const uint64_t sequence =
        std::atomic_ref<uint64_t>(header_->pdoWriteSeq).load(std::memory_order_relaxed);

    PdoFrame &slot = pdoFrames()[sequence % header_->pdoDepth];

    // Seqlock: invalidate, write, publish the sequence, then publish the slot
    // in the queue so readers can find it.
    std::atomic_ref<uint64_t>(slot.sequence).store(INVALID_SEQUENCE, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);

    slot.timestampUs = timestampUs;
    slot.wkc = wkc;
    slot.inputLength = inputLength;
    slot.outputLength = outputLength;

    if (inputs != nullptr && inputLength > 0)
    {
        std::memcpy(slot.inputs, inputs, inputLength);
    }

    if (outputs != nullptr && outputLength > 0)
    {
        std::memcpy(slot.outputs, outputs, outputLength);
    }

    std::atomic_thread_fence(std::memory_order_release);
    std::atomic_ref<uint64_t>(slot.sequence).store(sequence, std::memory_order_release);
    std::atomic_ref<uint64_t>(header_->pdoWriteSeq).store(sequence + 1, std::memory_order_release);
    return true;
}

uint64_t GCMServerRWMem::pdoWriteSeq() const
{
    if (header_ == nullptr)
    {
        return 0;
    }

    return std::atomic_ref<uint64_t>(header_->pdoWriteSeq).load(std::memory_order_acquire);
}

bool GCMServerRWMem::readPdoFrame(uint64_t &cursor, PdoFrame &out) const
{
    if (header_ == nullptr)
    {
        return false;
    }

    const uint64_t head =
        std::atomic_ref<uint64_t>(header_->pdoWriteSeq).load(std::memory_order_acquire);

    if (cursor >= head)
    {
        return false;
    }

    if (head - cursor > header_->pdoDepth)
    {
        cursor = head - header_->pdoDepth;
    }

    PdoFrame &slot = pdoFrames()[cursor % header_->pdoDepth];

    const uint64_t before =
        std::atomic_ref<uint64_t>(slot.sequence).load(std::memory_order_acquire);
    if (before != cursor)
    {
        // The slot already contains a newer frame; the caller's cursor is
        // stale. Do not advance: the next call skips to the oldest entry.
        return false;
    }

    std::memcpy(&out, &slot, sizeof(PdoFrame));

    std::atomic_thread_fence(std::memory_order_acquire);
    const uint64_t after = std::atomic_ref<uint64_t>(slot.sequence).load(std::memory_order_acquire);
    if (before != after)
    {
        return false; // overwritten while copying, retry
    }

    ++cursor;
    return true;
}

bool GCMServerRWMem::readLatestPdo(PdoFrame &out) const
{
    if (header_ == nullptr)
    {
        return false;
    }

    const uint64_t head =
        std::atomic_ref<uint64_t>(header_->pdoWriteSeq).load(std::memory_order_acquire);
    if (head == 0)
    {
        return false;
    }

    uint64_t cursor = head - 1;
    return readPdoFrame(cursor, out);
}

bool GCMServerRWMem::pushPdoOutput(const void *outputs, const uint16_t length,
                                   const uint64_t slaveMask, uint64_t *token)
{
    if (header_ == nullptr || outputs == nullptr || length == 0 ||
        length > header_->maxPdoOutputBytes)
    {
        return false;
    }

    if (!lockRobust(&header_->pdoOutputMutex))
    {
        return false;
    }

    const uint64_t sequence =
        std::atomic_ref<uint64_t>(header_->pdoOutputWriteSeq).load(std::memory_order_relaxed);

    PdoOutputFrame &slot = pdoOutputs()[sequence % header_->pdoOutputDepth];

    std::atomic_ref<uint64_t>(slot.sequence).store(INVALID_SEQUENCE, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);

    slot.timestampUs = std::chrono::duration_cast<std::chrono::microseconds>(
                           std::chrono::steady_clock::now().time_since_epoch())
                           .count();
    slot.slaveMask = slaveMask;
    slot.outputLength = length;
    std::memcpy(slot.outputs, outputs, length);

    std::atomic_thread_fence(std::memory_order_release);
    std::atomic_ref<uint64_t>(slot.sequence).store(sequence, std::memory_order_release);
    std::atomic_ref<uint64_t>(header_->pdoOutputWriteSeq)
        .store(sequence + 1, std::memory_order_release);

    if (token)
    {
        *token = sequence + 1;
    }

    pthread_mutex_unlock(&header_->pdoOutputMutex);
    return true;
}

uint64_t GCMServerRWMem::pdoOutputSeq() const
{
    if (header_ == nullptr)
    {
        return 0;
    }

    return std::atomic_ref<uint64_t>(header_->pdoOutputWriteSeq).load(std::memory_order_acquire);
}

bool GCMServerRWMem::readPdoOutput(PdoOutputFrame &out) const
{
    if (header_ == nullptr)
    {
        return false;
    }

    const uint64_t head =
        std::atomic_ref<uint64_t>(header_->pdoOutputWriteSeq).load(std::memory_order_acquire);

    uint64_t tail =
        std::atomic_ref<uint64_t>(header_->pdoOutputTail).load(std::memory_order_relaxed);

    if (tail >= head)
    {
        return false;
    }

    if (head - tail > header_->pdoOutputDepth)
    {
        tail = head - header_->pdoOutputDepth;
    }

    PdoOutputFrame &slot = pdoOutputs()[tail % header_->pdoOutputDepth];

    const uint64_t before =
        std::atomic_ref<uint64_t>(slot.sequence).load(std::memory_order_acquire);

    if (before != tail)
    {
        // Entry was overwritten by the producer; skip it.
        std::atomic_ref<uint64_t>(header_->pdoOutputTail)
            .store(tail + 1, std::memory_order_release);
        return false;
    }

    std::memcpy(&out, &slot, sizeof(PdoOutputFrame));

    std::atomic_thread_fence(std::memory_order_acquire);
    const uint64_t after = std::atomic_ref<uint64_t>(slot.sequence).load(std::memory_order_acquire);
    if (before != after)
    {
        return false;
    }

    std::atomic_ref<uint64_t>(header_->pdoOutputTail).store(tail + 1, std::memory_order_release);
    return true;
}

void GCMServerRWMem::completePdoOutput(uint64_t token, const grcm_pdo_write_result &r)
{
    auto &slot = header_->outputResults[token % 256];
    std::atomic_ref<uint64_t>(slot.sequence).store(0, std::memory_order_seq_cst);
    std::atomic_ref<uint64_t>(slot.version).store(r.rules_version);
    std::atomic_ref<uint32_t>(slot.status).store(r.status);
    std::atomic_ref<uint32_t>(slot.slave).store(r.slave);
    std::atomic_ref<uint32_t>(slot.rule).store(r.rule);
    const uint32_t length = std::min<uint32_t>(r.output_length, GRCM_MAX_PDO_OUTPUT_BYTES);
    std::atomic_ref<uint32_t>(slot.length).store(length);
    for (size_t n = 0; n < (length + 7) / 8; ++n)
    {
        uint64_t word = 0;
        std::memcpy(&word, r.outputs + n * 8, std::min<size_t>(8, length - n * 8));
        std::atomic_ref<uint64_t>(slot.outputs[n]).store(word);
    }

    std::atomic_ref<uint64_t>(slot.sequence).store(token, std::memory_order_release);
}

bool GCMServerRWMem::pdoOutputResult(uint64_t token, grcm_pdo_write_result &r) const
{
    if (!header_ || !token)
    {
        return false;
    }

    r = {};
    auto &slot = header_->outputResults[token % 256];
    if (std::atomic_ref<uint64_t>(slot.sequence).load(std::memory_order_acquire) == token)
    {
        r.rules_version = std::atomic_ref<uint64_t>(slot.version).load();
        r.status = std::atomic_ref<uint32_t>(slot.status).load();
        r.slave = std::atomic_ref<uint32_t>(slot.slave).load();
        r.rule = std::atomic_ref<uint32_t>(slot.rule).load();
        r.output_length = std::min<uint32_t>(std::atomic_ref<uint32_t>(slot.length).load(),
                                             GRCM_MAX_PDO_OUTPUT_BYTES);
        for (size_t n = 0; n < (r.output_length + 7) / 8; ++n)
        {
            const uint64_t word = std::atomic_ref<uint64_t>(slot.outputs[n]).load();
            std::memcpy(r.outputs + n * 8, &word, std::min<size_t>(8, r.output_length - n * 8));
        }

        if (std::atomic_ref<uint64_t>(slot.sequence).load(std::memory_order_acquire) == token)
        {
            return true;
        }

        r = {};
    }

    if (std::atomic_ref<uint64_t>(slot.sequence).load(std::memory_order_acquire) > token)
    {
        r.status = 3;
        return true;
    }

    const auto head = pdoOutputSeq();
    if (head >= token && head - token >= header_->pdoOutputDepth &&
        std::atomic_ref<uint64_t>(header_->pdoOutputTail).load(std::memory_order_acquire) >= token)
    {
        r.status = 3;
    }

    return true;
}

bool GCMServerRWMem::requestRulesReload(uint16_t slave, uint64_t &sequence)
{
    if (!header_ || !slave || !lockRobust(&header_->rulesMutex))
    {
        return false;
    }

    auto &r = header_->rulesStatus;
    const bool idle = r.state != 1 && r.state != 2;
    if (idle)
    {
        ++r.sequence;
        r.slave = slave;
        r.state = 1;
        r.detail[0] = 0;
        sequence = r.sequence;
    }

    pthread_mutex_unlock(&header_->rulesMutex);
    return idle;
}

bool GCMServerRWMem::takeRulesReload(uint16_t &slave, uint64_t &sequence)
{
    if (!header_ || !lockRobust(&header_->rulesMutex))
    {
        return false;
    }

    auto &r = header_->rulesStatus;
    const bool pending = r.state == 1;
    if (pending)
    {
        r.state = 2;
        slave = static_cast<uint16_t>(r.slave);
        sequence = r.sequence;
    }

    pthread_mutex_unlock(&header_->rulesMutex);
    return pending;
}

void GCMServerRWMem::completeRulesReload(uint64_t sequence, bool ok, const std::string &detail,
                                         uint64_t version)
{
    if (!header_ || !lockRobust(&header_->rulesMutex))
    {
        return;
    }

    auto &r = header_->rulesStatus;
    if (r.sequence == sequence)
    {
        r.state = ok ? 3 : 4;
        if (ok)
        {
            r.active_version = version;
        }

        std::snprintf(r.detail, sizeof(r.detail), "%s", detail.c_str());
    }

    pthread_mutex_unlock(&header_->rulesMutex);
}

void GCMServerRWMem::setRulesVersion(uint64_t version)
{
    if (!header_ || !lockRobust(&header_->rulesMutex))
    {
        return;
    }

    header_->rulesStatus.active_version = version;
    pthread_mutex_unlock(&header_->rulesMutex);
}

bool GCMServerRWMem::rulesStatus(grcm_secure_rules_status &status) const
{
    if (!header_ || !lockRobust(&header_->rulesMutex))
    {
        return false;
    }

    status = header_->rulesStatus;
    pthread_mutex_unlock(&header_->rulesMutex);
    return true;
}

bool GCMServerRWMem::pushSdo(const SdoRequest &request, uint64_t *sequence)
{
    if (header_ == nullptr || request.dataLength > header_->maxSdoDataBytes)
    {
        return false;
    }

    int rc = pthread_mutex_lock(&header_->sdoMutex);
    if (rc == EOWNERDEAD)
    {
        // The previous producer died while holding the lock; recover it.
        (void)pthread_mutex_consistent(&header_->sdoMutex);
    }
    else if (rc == ENOTRECOVERABLE || rc != 0)
    {
        return false;
    }

    const uint64_t head =
        std::atomic_ref<uint64_t>(header_->sdoHead).load(std::memory_order_relaxed);
    const uint64_t tail =
        std::atomic_ref<uint64_t>(header_->sdoTail).load(std::memory_order_acquire);

    if (head - tail >= header_->sdoDepth || request.dataLength > MAX_SDO_DATA_BYTES)
    {
        pthread_mutex_unlock(&header_->sdoMutex);
        return false;
    }

    SdoRequest &slot = sdoRequests()[head % header_->sdoDepth];

    slot.sequence = head;
    std::atomic_ref<int32_t>(slot.status).store(0, std::memory_order_relaxed);
    std::atomic_ref<int32_t>(slot.nativeCode).store(0, std::memory_order_relaxed);
    slot.slave = request.slave;
    slot.index = request.index;
    slot.subindex = request.subindex;
    slot.read = request.read;
    slot.completeAccess = request.completeAccess;
    slot.dataLength = request.dataLength;

    if (slot.dataLength > 0)
    {
        std::memcpy(slot.data, request.data, slot.dataLength);
    }

    std::atomic_thread_fence(std::memory_order_release);
    std::atomic_ref<uint64_t>(header_->sdoHead).store(head + 1, std::memory_order_release);

    pthread_mutex_unlock(&header_->sdoMutex);

    if (sequence != nullptr)
    {
        *sequence = head;
    }

    return true;
}

bool GCMServerRWMem::peekSdo(SdoRequest &request, uint64_t &sequence) const
{
    if (header_ == nullptr)
    {
        return false;
    }

    const uint64_t head =
        std::atomic_ref<uint64_t>(header_->sdoHead).load(std::memory_order_acquire);
    const uint64_t tail =
        std::atomic_ref<uint64_t>(header_->sdoTail).load(std::memory_order_relaxed);

    if (tail >= head)
    {
        return false;
    }

    std::memcpy(&request, &sdoRequests()[tail % header_->sdoDepth], sizeof(SdoRequest));
    sequence = tail;
    return true;
}

void GCMServerRWMem::completeSdo(const uint64_t sequence, const int32_t status,
                                 const int32_t nativeCode)
{
    if (header_ == nullptr)
    {
        return;
    }

    const uint64_t tail =
        std::atomic_ref<uint64_t>(header_->sdoTail).load(std::memory_order_relaxed);
    if (sequence != tail)
    {
        return; // not the request at the head of the consumer queue
    }

    SdoRequest &slot = sdoRequests()[sequence % header_->sdoDepth];
    std::atomic_ref<int32_t>(slot.nativeCode).store(nativeCode, std::memory_order_release);
    std::atomic_ref<int32_t>(slot.status).store(status, std::memory_order_release);

    std::atomic_ref<uint64_t>(header_->sdoTail).store(sequence + 1, std::memory_order_release);
}

int32_t GCMServerRWMem::sdoStatus(const uint64_t sequence) const
{
    if (header_ == nullptr)
    {
        return -EAGAIN;
    }

    const uint64_t head =
        std::atomic_ref<uint64_t>(header_->sdoHead).load(std::memory_order_acquire);
    if (sequence >= head)
    {
        return -EAGAIN;
    }

    if (head - sequence > header_->sdoDepth)
    {
        return -EAGAIN; // slot has been reused
    }

    const SdoRequest &slot = sdoRequests()[sequence % header_->sdoDepth];
    return std::atomic_ref<int32_t>(const_cast<int32_t &>(slot.status))
        .load(std::memory_order_acquire);
}

void GCMServerRWMem::publishSdoResponse(const SdoResponse &response)
{
    if (header_ == nullptr)
    {
        return;
    }

    const uint64_t sequence =
        std::atomic_ref<uint64_t>(header_->sdoResponseWriteSeq).load(std::memory_order_relaxed);

    SdoResponse &slot = sdoResponses()[sequence % header_->sdoResponseDepth];

    std::atomic_ref<uint64_t>(slot.slotSequence).store(INVALID_SEQUENCE, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);

    slot.requestSequence = response.requestSequence;
    slot.timestampUs = response.timestampUs;
    slot.status = response.status;
    slot.nativeCode = response.nativeCode;
    slot.slave = response.slave;
    slot.index = response.index;
    slot.subindex = response.subindex;
    slot.read = response.read;
    slot.dataLength = response.dataLength > header_->maxSdoDataBytes ? header_->maxSdoDataBytes
                                                                     : response.dataLength;

    if (slot.dataLength > 0)
    {
        std::memcpy(slot.data, response.data, slot.dataLength);
    }

    std::atomic_thread_fence(std::memory_order_release);
    std::atomic_ref<uint64_t>(slot.slotSequence).store(sequence, std::memory_order_release);
    std::atomic_ref<uint64_t>(header_->sdoResponseWriteSeq)
        .store(sequence + 1, std::memory_order_release);
}

uint64_t GCMServerRWMem::sdoResponseSeq() const
{
    if (header_ == nullptr)
    {
        return 0;
    }

    return std::atomic_ref<uint64_t>(header_->sdoResponseWriteSeq).load(std::memory_order_acquire);
}

bool GCMServerRWMem::readSdoResponse(uint64_t &cursor, SdoResponse &out) const
{
    if (header_ == nullptr)
    {
        return false;
    }

    const uint64_t head =
        std::atomic_ref<uint64_t>(header_->sdoResponseWriteSeq).load(std::memory_order_acquire);

    if (cursor >= head)
    {
        return false;
    }

    if (head - cursor > header_->sdoResponseDepth)
    {
        cursor = head - header_->sdoResponseDepth;
    }

    SdoResponse &slot = sdoResponses()[cursor % header_->sdoResponseDepth];

    const uint64_t before =
        std::atomic_ref<uint64_t>(slot.slotSequence).load(std::memory_order_acquire);
    if (before != cursor)
    {
        return false;
    }

    std::memcpy(&out, &slot, sizeof(SdoResponse));

    std::atomic_thread_fence(std::memory_order_acquire);
    const uint64_t after =
        std::atomic_ref<uint64_t>(slot.slotSequence).load(std::memory_order_acquire);
    if (before != after)
    {
        return false;
    }

    ++cursor;
    return true;
}

bool GCMServerRWMem::readLatestSdoResponse(SdoResponse &out) const
{
    if (header_ == nullptr)
    {
        return false;
    }

    const uint64_t head =
        std::atomic_ref<uint64_t>(header_->sdoResponseWriteSeq).load(std::memory_order_acquire);
    if (head == 0)
    {
        return false;
    }

    uint64_t cursor = head - 1;
    return readSdoResponse(cursor, out);
}

bool GCMServerRWMem::sdoEmpty() const
{
    if (header_ == nullptr)
    {
        return true;
    }

    const uint64_t head =
        std::atomic_ref<uint64_t>(header_->sdoHead).load(std::memory_order_acquire);
    const uint64_t tail =
        std::atomic_ref<uint64_t>(header_->sdoTail).load(std::memory_order_acquire);
    return tail >= head;
}

size_t GCMServerRWMem::sdoPending() const
{
    if (header_ == nullptr)
    {
        return 0;
    }

    const uint64_t head =
        std::atomic_ref<uint64_t>(header_->sdoHead).load(std::memory_order_acquire);
    const uint64_t tail =
        std::atomic_ref<uint64_t>(header_->sdoTail).load(std::memory_order_acquire);
    return tail >= head ? 0 : static_cast<size_t>(head - tail);
}

bool GCMServerRWMem::foeSupported() const
{
    return header_ != nullptr && header_->foeSupported != 0;
}

uint32_t GCMServerRWMem::foeMaxImageBytes() const
{
    return header_ != nullptr ? header_->foeMaxImageBytes : 0;
}

bool GCMServerRWMem::foeBusy() const
{
    if (header_ == nullptr)
    {
        return false;
    }

    if (!lockRobust(&header_->foeMutex))
    {
        return true;
    }

    const bool busy =
        header_->foeState == GRCM_FOE_STATE_QUEUED || header_->foeState == GRCM_FOE_STATE_RUNNING;
    pthread_mutex_unlock(&header_->foeMutex);
    return busy;
}

bool GCMServerRWMem::pushFoe(const FoeRequest &request, uint64_t *sequence)
{
    if (header_ == nullptr || !foeSupported())
    {
        return false;
    }

    if (request.data_length == 0 || request.data_length > header_->foeMaxImageBytes ||
        request.data_offset > header_->foeMaxImageBytes ||
        request.data_offset + request.data_length > header_->foeMaxImageBytes ||
        request.source_kind > GRCM_FOE_SOURCE_FILE ||
        std::memchr(request.source_path, '\0', sizeof(request.source_path)) == nullptr ||
        request.source_path[0] == '\0' ||
        std::memchr(request.filename, '\0', sizeof(request.filename)) == nullptr)
    {
        return false;
    }

    if (!lockRobust(&header_->foeMutex))
    {
        return false;
    }

    if (header_->foeState == GRCM_FOE_STATE_QUEUED || header_->foeState == GRCM_FOE_STATE_RUNNING)
    {
        pthread_mutex_unlock(&header_->foeMutex);
        return false;
    }

    if (++header_->foeRequestSeq == 0)
    {
        ++header_->foeRequestSeq; // skip the 0 sentinel
    }

    header_->foeActiveSeq = header_->foeRequestSeq;
    header_->foeRequest = request;

    // Invalidate the progress snapshot, write it, then publish it.
    const uint64_t seq =
        std::atomic_ref<uint64_t>(header_->foeProgressSeq).load(std::memory_order_relaxed);
    std::atomic_ref<uint64_t>(header_->foeProgressSeq).store(seq + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);

    header_->foeProgress = FoeProgress{};
    header_->foeProgress.request_sequence = header_->foeActiveSeq;
    header_->foeProgress.slave = request.slave;
    header_->foeProgress.state = GRCM_FOE_STATE_QUEUED;

    std::atomic_thread_fence(std::memory_order_release);
    std::atomic_ref<uint64_t>(header_->foeProgressSeq).store(seq + 2, std::memory_order_release);

    header_->foeState = GRCM_FOE_STATE_QUEUED;
    const uint64_t active = header_->foeActiveSeq;
    pthread_mutex_unlock(&header_->foeMutex);

    if (sequence != nullptr)
    {
        *sequence = active;
    }

    return true;
}

bool GCMServerRWMem::peekFoe(FoeRequest &request, uint64_t &sequence) const
{
    if (header_ == nullptr || !foeSupported())
    {
        return false;
    }

    if (!lockRobust(&header_->foeMutex))
    {
        return false;
    }

    if (header_->foeState != GRCM_FOE_STATE_QUEUED)
    {
        pthread_mutex_unlock(&header_->foeMutex);
        return false;
    }

    request = header_->foeRequest;
    sequence = header_->foeActiveSeq;
    header_->foeState = GRCM_FOE_STATE_RUNNING;
    pthread_mutex_unlock(&header_->foeMutex);
    return true;
}

bool GCMServerRWMem::publishFoeProgress(const uint64_t sequence, const uint32_t percent,
                                        const uint64_t bytesDone)
{
    if (header_ == nullptr || sequence == 0 || sequence != header_->foeActiveSeq)
    {
        return false;
    }

    const uint64_t snap =
        std::atomic_ref<uint64_t>(header_->foeProgressSeq).load(std::memory_order_relaxed);

    std::atomic_ref<uint64_t>(header_->foeProgressSeq).store(snap + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);

    header_->foeProgress.request_sequence = sequence;
    header_->foeProgress.state = GRCM_FOE_STATE_RUNNING;
    header_->foeProgress.percent = percent > 100 ? 100 : percent;
    header_->foeProgress.bytes_done = bytesDone;
    header_->foeProgress.status = 0;
    header_->foeProgress.native_code = 0;
    header_->foeProgress.slave = header_->foeRequest.slave;
    std::snprintf(header_->foeProgress.detail, sizeof(header_->foeProgress.detail), "running");

    std::atomic_thread_fence(std::memory_order_release);
    std::atomic_ref<uint64_t>(header_->foeProgressSeq).store(snap + 2, std::memory_order_release);
    return true;
}

bool GCMServerRWMem::completeFoe(const uint64_t sequence, const uint32_t state,
                                 const int32_t status, const int32_t nativeCode,
                                 const std::string &detail)
{
    if (header_ == nullptr || sequence == 0 ||
        (state != GRCM_FOE_STATE_DONE && state != GRCM_FOE_STATE_FAILED))
    {
        return false;
    }

    if (!lockRobust(&header_->foeMutex))
    {
        return false;
    }

    if (sequence != header_->foeActiveSeq)
    {
        pthread_mutex_unlock(&header_->foeMutex);
        return false;
    }

    const uint64_t snap =
        std::atomic_ref<uint64_t>(header_->foeProgressSeq).load(std::memory_order_relaxed);
    std::atomic_ref<uint64_t>(header_->foeProgressSeq).store(snap + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);

    header_->foeProgress.request_sequence = sequence;
    header_->foeProgress.state = state;
    header_->foeProgress.percent =
        state == GRCM_FOE_STATE_DONE ? 100 : header_->foeProgress.percent;
    header_->foeProgress.bytes_done = state == GRCM_FOE_STATE_DONE
                                          ? header_->foeRequest.data_length
                                          : header_->foeProgress.bytes_done;
    header_->foeProgress.status = status;
    header_->foeProgress.native_code = nativeCode;
    header_->foeProgress.slave = header_->foeRequest.slave;
    std::snprintf(header_->foeProgress.detail, sizeof(header_->foeProgress.detail), "%s",
                  detail.empty() ? (state == GRCM_FOE_STATE_DONE ? "ok" : "failed")
                                 : detail.c_str());

    std::atomic_thread_fence(std::memory_order_release);
    std::atomic_ref<uint64_t>(header_->foeProgressSeq).store(snap + 2, std::memory_order_release);

    header_->foeState = state;
    pthread_mutex_unlock(&header_->foeMutex);
    return true;
}

bool GCMServerRWMem::readFoeProgress(const uint64_t sequence, FoeProgress &out) const
{
    if (header_ == nullptr || sequence == 0)
    {
        return false;
    }

    for (int attempt = 0; attempt < 16; ++attempt)
    {
        const uint64_t before =
            std::atomic_ref<uint64_t>(header_->foeProgressSeq).load(std::memory_order_acquire);

        if ((before & 1u) != 0)
        {
            std::this_thread::yield();
            continue;
        }

        std::memcpy(&out, &header_->foeProgress, sizeof(FoeProgress));
        std::atomic_thread_fence(std::memory_order_acquire);

        const uint64_t after =
            std::atomic_ref<uint64_t>(header_->foeProgressSeq).load(std::memory_order_acquire);

        if (before == after && out.request_sequence == sequence)
        {
            return true;
        }

    }

    return false;
}

} // namespace DexRobot
