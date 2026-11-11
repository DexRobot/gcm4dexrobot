/**
* This software is dual-licensed under GPLv3 and a commercial
* license. See the file LICENSE.md distributed with this software for
* full license information.
*
* Date: Oct 23rd, 2026
* Author: Zuo, Ruoyu
*
**/

#include "GCMServerRWMem.hxx"

#include <sys/ipc.h>
#include <sys/shm.h>
#include <sys/stat.h>

#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <string>
#include <unistd.h>

namespace DexRobot
{

namespace
{

constexpr uint64_t kInvalidSequence = std::numeric_limits<uint64_t>::max();

bool processAlive(const int32_t pid)
{
    if (pid <= 0)
        return false;

    if (::kill(pid, 0) == 0)
        return true;

    return errno == EPERM;
}

std::string resolveRendezvousPath(const std::string &path)
{
    if (!path.empty())
        return path;

    const char *env = std::getenv("GCM4DR_SHM_RENDEZVOUS");
    return env != nullptr ? env : GCMServerRWMem::kDefaultRendezvousPath;
}

bool writeRendezvous(const std::string &path, const key_t key, const int shmid)
{
    if (path.empty())
        return true;

    const std::string temporary = path + ".tmp." + std::to_string(::getpid());

    std::ofstream out(temporary, std::ios::trunc);
    if (!out)
        return false;

    out << "GCM4DR-IPC\n"
        << "version=" << GCMServerRWMem::kLayoutVersion << "\n"
        << "key=0x" << std::hex << static_cast<unsigned>(key) << std::dec << "\n"
        << "shmid=" << shmid << "\n";
    out.close();

    if (!out)
    {
        std::remove(temporary.c_str());
        return false;
    }

    (void)::chmod(temporary.c_str(), 0666);

    if (std::rename(temporary.c_str(), path.c_str()) != 0)
    {
        std::remove(temporary.c_str());
        return false;
    }

    return true;
}

bool readRendezvous(const std::string &path, key_t &key, int &shmid)
{
    if (path.empty())
        return false;

    std::ifstream in(path);
    if (!in)
        return false;

    std::string line;
    if (!std::getline(in, line) || line != "GCM4DR-IPC")
        return false;

    bool haveKey = false;
    bool haveShmid = false;

    while (std::getline(in, line))
    {
        if (line.rfind("key=", 0) == 0)
        {
            key = static_cast<key_t>(std::strtoul(line.c_str() + 4, nullptr, 0));
            haveKey = true;
        }
        else if (line.rfind("shmid=", 0) == 0)
        {
            shmid = static_cast<int>(std::strtol(line.c_str() + 6, nullptr, 10));
            haveShmid = true;
        }
    }

    return haveKey && haveShmid;
}

void removeRendezvous(const std::string &path)
{
    if (!path.empty())
        (void)::unlink(path.c_str());
}

} // namespace

GCMServerRWMem::GCMServerRWMem(const key_t key)
    : key_(key)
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

GCMServerRWMem::LayoutDescription GCMServerRWMem::describe() const
{
    LayoutDescription description;

    description.layoutVersion         = kLayoutVersion;
    description.key                   = static_cast<uint32_t>(key_);
    description.segmentSize           = segmentSize();
    description.pdoSlotStride         = sizeof(PdoFrame);
    description.sdoSlotStride         = sizeof(SdoRequest);
    description.sdoResponseSlotStride = sizeof(SdoResponse);

    if (header_ != nullptr)
    {
        description.pdoFramesOffset    = header_->pdoFramesOffset;
        description.sdoRequestsOffset  = header_->sdoRequestsOffset;
        description.sdoResponsesOffset = header_->sdoResponsesOffset;
    }

    return description;
}

bool GCMServerRWMem::publishRendezvous()
{
    if (header_ == nullptr || !owner_ || shmId_ < 0 || rendezvousPath_.empty())
        return false;

    return writeRendezvous(rendezvousPath_, key_, shmId_);
}

bool GCMServerRWMem::publishDescriptor(const void *data, const size_t length)
{
    if (header_ == nullptr || data == nullptr || length == 0
        || length > kMaxDescriptorBytes)
    {
        return false;
    }

    std::memcpy(header_->descriptor, data, length);

    std::atomic_thread_fence(std::memory_order_release);
    std::atomic_ref<uint32_t>(header_->descriptorLength)
        .store(static_cast<uint32_t>(length), std::memory_order_release);
    return true;
}

bool GCMServerRWMem::readDescriptor(std::vector<uint8_t> &data) const
{
    if (header_ == nullptr)
        return false;

    const uint32_t length =
        std::atomic_ref<uint32_t>(header_->descriptorLength)
            .load(std::memory_order_acquire);

    if (length == 0 || length > kMaxDescriptorBytes)
        return false;

    data.resize(length);
    std::memcpy(data.data(), header_->descriptor, length);

    std::atomic_thread_fence(std::memory_order_acquire);
    return std::atomic_ref<uint32_t>(header_->descriptorLength)
               .load(std::memory_order_acquire) == length;
}

size_t GCMServerRWMem::segmentSize() const noexcept
{
    size_t offset = alignUp(sizeof(SharedHeader), alignof(PdoFrame));
    offset += static_cast<size_t>(kPdoQueueDepth) * sizeof(PdoFrame);
    offset = alignUp(offset, alignof(SdoRequest));
    offset += static_cast<size_t>(kSdoQueueDepth) * sizeof(SdoRequest);
    offset = alignUp(offset, alignof(SdoResponse));
    offset += static_cast<size_t>(kSdoResponseQueueDepth) * sizeof(SdoResponse);
    return offset;
}

GCMServerRWMem::PdoFrame * GCMServerRWMem::pdoFrames() const
{
    return reinterpret_cast<PdoFrame *>(
        static_cast<char *>(base_) + header_->pdoFramesOffset);
}

GCMServerRWMem::SdoRequest * GCMServerRWMem::sdoRequests() const
{
    return reinterpret_cast<SdoRequest *>(
        static_cast<char *>(base_) + header_->sdoRequestsOffset);
}

GCMServerRWMem::SdoResponse * GCMServerRWMem::sdoResponses() const
{
    return reinterpret_cast<SdoResponse *>(
        static_cast<char *>(base_) + header_->sdoResponsesOffset);
}

bool GCMServerRWMem::initialize(SharedHeader *header, const size_t size)
{
    // A fresh segment (or a re-created one) is zero filled; the kernel does
    // that for newly created System V segments, but be explicit about it.
    std::memset(header, 0, size);

    header->magic                 = 0;   // published last
    header->version               = kLayoutVersion;
    header->headerSize            = static_cast<uint32_t>(sizeof(SharedHeader));
    header->pdoDepth              = kPdoQueueDepth;
    header->sdoDepth              = kSdoQueueDepth;
    header->maxSlaves             = kMaxSlaves;
    header->maxPdoInputBytes      = kMaxPdoInputBytes;
    header->maxPdoOutputBytes     = kMaxPdoOutputBytes;
    header->maxSdoDataBytes       = kMaxSdoDataBytes;
    header->totalSize             = size;
    header->pdoFramesOffset       = alignUp(sizeof(SharedHeader), alignof(PdoFrame));
    header->sdoRequestsOffset     = alignUp(
        header->pdoFramesOffset + static_cast<uint64_t>(kPdoQueueDepth) * sizeof(PdoFrame),
        alignof(SdoRequest));
    header->sdoResponsesOffset    = alignUp(
        header->sdoRequestsOffset + static_cast<uint64_t>(kSdoQueueDepth) * sizeof(SdoRequest),
        alignof(SdoResponse));
    header->ownerPid              = static_cast<int32_t>(::getpid());
    header->layoutCount           = 0;
    header->pdoWriteSeq           = 0;
    header->sdoResponseWriteSeq   = 0;
    header->sdoHead               = 0;
    header->sdoTail               = 0;

    pthread_mutexattr_t attr;
    if (pthread_mutexattr_init(&attr) != 0)
        return false;

    bool ok = pthread_mutexattr_setpshared(&attr, PTHREAD_PROCESS_SHARED) == 0;
    if (ok)
        ok = pthread_mutexattr_setrobust(&attr, PTHREAD_MUTEX_ROBUST) == 0;
    if (ok)
        ok = pthread_mutex_init(&header->sdoMutex, &attr) == 0;

    pthread_mutexattr_destroy(&attr);

    if (!ok)
        return false;

    std::atomic_thread_fence(std::memory_order_release);
    std::atomic_ref<uint32_t>(header->magic).store(kMagic, std::memory_order_release);
    return true;
}

bool GCMServerRWMem::validate(const SharedHeader *header, const size_t size) const
{
    const uint32_t magic =
        std::atomic_ref<uint32_t>(const_cast<uint32_t &>(header->magic))
            .load(std::memory_order_acquire);

    return magic == kMagic
           && header->version == kLayoutVersion
           && header->totalSize == size
           && header->pdoDepth == kPdoQueueDepth
           && header->sdoDepth == kSdoQueueDepth
           && header->maxSlaves == kMaxSlaves
           && header->maxPdoInputBytes == kMaxPdoInputBytes
           && header->maxPdoOutputBytes == kMaxPdoOutputBytes
           && header->maxSdoDataBytes == kMaxSdoDataBytes
           && header->sdoResponsesOffset == alignUp(
                  header->sdoRequestsOffset
                      + static_cast<uint64_t>(kSdoQueueDepth) * sizeof(SdoRequest),
                  alignof(SdoResponse));
}

bool GCMServerRWMem::open(const bool createIfMissing, const std::string &rendezvousPath)
{
    if (header_ != nullptr)
        return true;

    rendezvousPath_ = resolveRendezvousPath(rendezvousPath);

    const size_t size = segmentSize();
    int id = -1;
    bool created = false;

    if (createIfMissing)
    {
        id = ::shmget(key_, size, IPC_CREAT | IPC_EXCL | 0666);
        if (id >= 0)
        {
            created = true;
        }
        else if (errno == EEXIST)
        {
            id = ::shmget(key_, 0, 0);
            if (id < 0)
                return false;

            void *existing = ::shmat(id, nullptr, 0);
            if (existing == reinterpret_cast<void *>(-1))
                return false;

            auto *existingHeader = static_cast<SharedHeader *>(existing);
            const bool valid = validate(existingHeader, size);
            const bool alive = valid && processAlive(existingHeader->ownerPid);

            ::shmdt(existing);

            if (valid && alive)
            {
                // Another server owns the segment; refuse to become a second
                // producer/consumer on the same queues.
                return false;
            }

            // Stale or incompatible segment: remove it and create a new one.
            ::shmctl(id, IPC_RMID, nullptr);
            id = ::shmget(key_, size, IPC_CREAT | IPC_EXCL | 0666);
            if (id < 0)
                return false;
            created = true;
        }
        else
        {
            return false;
        }
    }
    else
    {
        // A client attaches to the published shmid directly. The rendezvous
        // file is only discovery; the segment itself is mapped with shmat().
        key_t publishedKey = key_;
        int publishedId = -1;

        if (readRendezvous(rendezvousPath_, publishedKey, publishedId)
            && publishedId >= 0)
        {
            void *mapped = ::shmat(publishedId, nullptr, 0);
            if (mapped != reinterpret_cast<void *>(-1))
            {
                auto *mappedHeader = static_cast<SharedHeader *>(mapped);
                if (validate(mappedHeader, size))
                {
                    key_    = publishedKey;
                    shmId_  = publishedId;
                    header_ = mappedHeader;
                    base_   = mapped;
                    owner_  = false;
                    return true;
                }

                ::shmdt(mapped);
            }
        }

        // Fallback for a fixed-key deployment without a rendezvous file.
        id = ::shmget(key_, 0, 0);
        if (id < 0)
            return false;
    }

    void *base = ::shmat(id, nullptr, 0);
    if (base == reinterpret_cast<void *>(-1))
    {
        if (created)
            ::shmctl(id, IPC_RMID, nullptr);
        return false;
    }

    auto *header = static_cast<SharedHeader *>(base);

    if (created)
    {
        if (!initialize(header, size))
        {
            ::shmdt(base);
            ::shmctl(id, IPC_RMID, nullptr);
            return false;
        }

        // IPC modes are subject to the creator's umask; force the documented
        // permissions so clients with another uid can attach. Local trust is
        // assumed: any user who can write the SDO queue can request downloads.
        shmid_ds ds{};
        if (::shmctl(id, IPC_STAT, &ds) == 0)
        {
            ds.shm_perm.mode = 0666;
            (void)::shmctl(id, IPC_SET, &ds);
        }

    }
    else if (!validate(header, size))
    {
        ::shmdt(base);
        return false;
    }

    shmId_  = id;
    header_ = header;
    base_   = base;
    owner_  = created;
    return true;
}

void GCMServerRWMem::close()
{
    if (header_ == nullptr)
        return;

    if (owner_)
    {
        std::atomic_ref<int32_t>(header_->ownerPid).store(0, std::memory_order_release);
        ::shmdt(base_);
        if (shmId_ >= 0)
            ::shmctl(shmId_, IPC_RMID, nullptr);
        removeRendezvous(rendezvousPath_);
    }
    else
    {
        ::shmdt(base_);
    }

    header_ = nullptr;
    base_   = nullptr;
    shmId_  = -1;
    owner_  = false;
    rendezvousPath_.clear();
}

bool GCMServerRWMem::publishLayout(const std::vector<SlaveLayout> &layout)
{
    if (header_ == nullptr)
        return false;

    const uint32_t count =
        layout.size() > kMaxSlaves ? kMaxSlaves : static_cast<uint32_t>(layout.size());

    for (uint32_t i = 0; i < count; ++i)
        header_->layout[i] = layout[i];

    for (uint32_t i = count; i < kMaxSlaves; ++i)
        header_->layout[i] = SlaveLayout{};

    std::atomic_thread_fence(std::memory_order_release);
    std::atomic_ref<uint32_t>(header_->layoutCount)
        .store(count, std::memory_order_release);
    return true;
}

std::vector<GCMServerRWMem::SlaveLayout> GCMServerRWMem::slaveLayout() const
{
    std::vector<SlaveLayout> result;
    if (header_ == nullptr)
        return result;

    const uint32_t count =
        std::atomic_ref<uint32_t>(header_->layoutCount).load(std::memory_order_acquire);

    result.reserve(count < kMaxSlaves ? count : kMaxSlaves);
    for (uint32_t i = 0; i < count && i < kMaxSlaves; ++i)
        result.push_back(header_->layout[i]);

    return result;
}

bool GCMServerRWMem::publishPdo(const int64_t timestampUs, const uint32_t wkc,
                                const void *inputs, const uint16_t inputLength,
                                const void *outputs, const uint16_t outputLength)
{
    if (header_ == nullptr)
        return false;

    if (inputLength > kMaxPdoInputBytes || outputLength > kMaxPdoOutputBytes)
        return false;

    const uint64_t sequence =
        std::atomic_ref<uint64_t>(header_->pdoWriteSeq).load(std::memory_order_relaxed);

    PdoFrame &slot = pdoFrames()[sequence % kPdoQueueDepth];

    // Seqlock: invalidate, write, publish the sequence, then publish the slot
    // in the queue so readers can find it.
    std::atomic_ref<uint64_t>(slot.sequence)
        .store(kInvalidSequence, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);

    slot.timestampUs   = timestampUs;
    slot.wkc           = wkc;
    slot.inputLength   = inputLength;
    slot.outputLength  = outputLength;

    if (inputs != nullptr && inputLength > 0)
        std::memcpy(slot.inputs, inputs, inputLength);
    if (outputs != nullptr && outputLength > 0)
        std::memcpy(slot.outputs, outputs, outputLength);

    std::atomic_thread_fence(std::memory_order_release);
    std::atomic_ref<uint64_t>(slot.sequence)
        .store(sequence, std::memory_order_release);
    std::atomic_ref<uint64_t>(header_->pdoWriteSeq)
        .store(sequence + 1, std::memory_order_release);
    return true;
}

uint64_t GCMServerRWMem::pdoWriteSeq() const
{
    if (header_ == nullptr)
        return 0;

    return std::atomic_ref<uint64_t>(header_->pdoWriteSeq)
        .load(std::memory_order_acquire);
}

bool GCMServerRWMem::readPdoFrame(uint64_t &cursor, PdoFrame &out) const
{
    if (header_ == nullptr)
        return false;

    const uint64_t head =
        std::atomic_ref<uint64_t>(header_->pdoWriteSeq).load(std::memory_order_acquire);

    if (cursor >= head)
        return false;

    if (head - cursor > kPdoQueueDepth)
        cursor = head - kPdoQueueDepth;

    PdoFrame &slot = pdoFrames()[cursor % kPdoQueueDepth];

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
    const uint64_t after =
        std::atomic_ref<uint64_t>(slot.sequence).load(std::memory_order_acquire);
    if (before != after)
        return false;   // overwritten while copying, retry

    ++cursor;
    return true;
}

bool GCMServerRWMem::readLatestPdo(PdoFrame &out) const
{
    if (header_ == nullptr)
        return false;

    const uint64_t head =
        std::atomic_ref<uint64_t>(header_->pdoWriteSeq).load(std::memory_order_acquire);
    if (head == 0)
        return false;

    uint64_t cursor = head - 1;
    return readPdoFrame(cursor, out);
}

bool GCMServerRWMem::pushSdo(const SdoRequest &request, uint64_t *sequence)
{
    if (header_ == nullptr)
        return false;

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

    if (head - tail >= kSdoQueueDepth || request.dataLength > kMaxSdoDataBytes)
    {
        pthread_mutex_unlock(&header_->sdoMutex);
        return false;
    }

    SdoRequest &slot = sdoRequests()[head % kSdoQueueDepth];

    slot.sequence       = head;
    std::atomic_ref<int32_t>(slot.status).store(0, std::memory_order_relaxed);
    std::atomic_ref<int32_t>(slot.nativeCode).store(0, std::memory_order_relaxed);
    slot.slave          = request.slave;
    slot.index          = request.index;
    slot.subindex       = request.subindex;
    slot.read           = request.read;
    slot.completeAccess = request.completeAccess;
    slot.dataLength     = request.dataLength;

    if (slot.dataLength > 0)
        std::memcpy(slot.data, request.data, slot.dataLength);

    std::atomic_thread_fence(std::memory_order_release);
    std::atomic_ref<uint64_t>(header_->sdoHead)
        .store(head + 1, std::memory_order_release);

    pthread_mutex_unlock(&header_->sdoMutex);

    if (sequence != nullptr)
        *sequence = head;
    return true;
}

bool GCMServerRWMem::peekSdo(SdoRequest &request, uint64_t &sequence) const
{
    if (header_ == nullptr)
        return false;

    const uint64_t head =
        std::atomic_ref<uint64_t>(header_->sdoHead).load(std::memory_order_acquire);
    const uint64_t tail =
        std::atomic_ref<uint64_t>(header_->sdoTail).load(std::memory_order_relaxed);

    if (tail >= head)
        return false;

    std::memcpy(&request, &sdoRequests()[tail % kSdoQueueDepth], sizeof(SdoRequest));
    sequence = tail;
    return true;
}

void GCMServerRWMem::completeSdo(const uint64_t sequence, const int32_t status,
                                 const int32_t nativeCode)
{
    if (header_ == nullptr)
        return;

    const uint64_t tail =
        std::atomic_ref<uint64_t>(header_->sdoTail).load(std::memory_order_relaxed);
    if (sequence != tail)
        return;   // not the request at the head of the consumer queue

    SdoRequest &slot = sdoRequests()[sequence % kSdoQueueDepth];
    std::atomic_ref<int32_t>(slot.nativeCode).store(nativeCode, std::memory_order_release);
    std::atomic_ref<int32_t>(slot.status).store(status, std::memory_order_release);

    std::atomic_ref<uint64_t>(header_->sdoTail)
        .store(sequence + 1, std::memory_order_release);
}

int32_t GCMServerRWMem::sdoStatus(const uint64_t sequence) const
{
    if (header_ == nullptr)
        return -EAGAIN;

    const uint64_t head =
        std::atomic_ref<uint64_t>(header_->sdoHead).load(std::memory_order_acquire);
    if (sequence >= head)
        return -EAGAIN;

    if (head - sequence > kSdoQueueDepth)
        return -EAGAIN;   // slot has been reused

    const SdoRequest &slot = sdoRequests()[sequence % kSdoQueueDepth];
    return std::atomic_ref<int32_t>(const_cast<int32_t &>(slot.status))
        .load(std::memory_order_acquire);
}

void GCMServerRWMem::publishSdoResponse(const SdoResponse &response)
{
    if (header_ == nullptr)
        return;

    const uint64_t sequence =
        std::atomic_ref<uint64_t>(header_->sdoResponseWriteSeq)
            .load(std::memory_order_relaxed);

    SdoResponse &slot = sdoResponses()[sequence % kSdoResponseQueueDepth];

    std::atomic_ref<uint64_t>(slot.slotSequence)
        .store(kInvalidSequence, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);

    slot.requestSequence = response.requestSequence;
    slot.timestampUs     = response.timestampUs;
    slot.status          = response.status;
    slot.nativeCode      = response.nativeCode;
    slot.slave           = response.slave;
    slot.index           = response.index;
    slot.subindex        = response.subindex;
    slot.read            = response.read;
    slot.dataLength      = response.dataLength > kMaxSdoDataBytes
                               ? kMaxSdoDataBytes
                               : response.dataLength;

    if (slot.dataLength > 0)
        std::memcpy(slot.data, response.data, slot.dataLength);

    std::atomic_thread_fence(std::memory_order_release);
    std::atomic_ref<uint64_t>(slot.slotSequence)
        .store(sequence, std::memory_order_release);
    std::atomic_ref<uint64_t>(header_->sdoResponseWriteSeq)
        .store(sequence + 1, std::memory_order_release);
}

uint64_t GCMServerRWMem::sdoResponseSeq() const
{
    if (header_ == nullptr)
        return 0;

    return std::atomic_ref<uint64_t>(header_->sdoResponseWriteSeq)
        .load(std::memory_order_acquire);
}

bool GCMServerRWMem::readSdoResponse(uint64_t &cursor, SdoResponse &out) const
{
    if (header_ == nullptr)
        return false;

    const uint64_t head =
        std::atomic_ref<uint64_t>(header_->sdoResponseWriteSeq)
            .load(std::memory_order_acquire);

    if (cursor >= head)
        return false;

    if (head - cursor > kSdoResponseQueueDepth)
        cursor = head - kSdoResponseQueueDepth;

    SdoResponse &slot = sdoResponses()[cursor % kSdoResponseQueueDepth];

    const uint64_t before =
        std::atomic_ref<uint64_t>(slot.slotSequence).load(std::memory_order_acquire);
    if (before != cursor)
        return false;

    std::memcpy(&out, &slot, sizeof(SdoResponse));

    std::atomic_thread_fence(std::memory_order_acquire);
    const uint64_t after =
        std::atomic_ref<uint64_t>(slot.slotSequence).load(std::memory_order_acquire);
    if (before != after)
        return false;

    ++cursor;
    return true;
}

bool GCMServerRWMem::readLatestSdoResponse(SdoResponse &out) const
{
    if (header_ == nullptr)
        return false;

    const uint64_t head =
        std::atomic_ref<uint64_t>(header_->sdoResponseWriteSeq)
            .load(std::memory_order_acquire);
    if (head == 0)
        return false;

    uint64_t cursor = head - 1;
    return readSdoResponse(cursor, out);
}

bool GCMServerRWMem::sdoEmpty() const
{
    if (header_ == nullptr)
        return true;

    const uint64_t head =
        std::atomic_ref<uint64_t>(header_->sdoHead).load(std::memory_order_acquire);
    const uint64_t tail =
        std::atomic_ref<uint64_t>(header_->sdoTail).load(std::memory_order_acquire);
    return tail >= head;
}

size_t GCMServerRWMem::sdoPending() const
{
    if (header_ == nullptr)
        return 0;

    const uint64_t head =
        std::atomic_ref<uint64_t>(header_->sdoHead).load(std::memory_order_acquire);
    const uint64_t tail =
        std::atomic_ref<uint64_t>(header_->sdoTail).load(std::memory_order_acquire);
    return tail >= head ? 0 : static_cast<size_t>(head - tail);
}

} // namespace DexRobot
