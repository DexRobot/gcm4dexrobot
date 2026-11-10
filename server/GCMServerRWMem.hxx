/**
* This software is dual-licensed under GPLv3 and a commercial
* license. See the file LICENSE.md distributed with this software for
* full license information.
*
* Date: Oct 23rd, 2026
* Author: Zuo, Ruoyu
*
**/

#pragma once

#include <pthread.h>
#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace DexRobot
{

// System V shared-memory IPC for the EtherCAT server.
//
// The segment contains two independent lock-free-ish queues:
//
//   PDO queue: one entry per PDO cycle, produced by ECAdapter::pdoSyncProc()
//              and read by any number of external processes. Each reader
//              keeps its own cursor; the ring overwrites the oldest entry.
//
//   SDO queue: requests produced by external processes and consumed by
//              ECAdapter, which forwards them to ecx_SDOwrite(). Producers
//              are serialized by a process-shared robust mutex; the server
//              is the single consumer.
//
// All participants must use this header and the same key. The queue metadata
// and the frame/request arrays are laid out by the creator and described by
// the immutable fields of SharedHeader.
class GCMServerRWMem final
{
public:
    static constexpr key_t kDefaultKey = 0x47434D52;   // "GCMR"
    static constexpr uint32_t kMagic = 0x47434D52;
    static constexpr uint32_t kLayoutVersion = 2;      // v2: SDO read + responses

    // 1 kHz PDO rate: 30 s of history and 10 s of SDO buffering.
    static constexpr uint32_t kPdoQueueDepth = 1000 * 30;
    static constexpr uint32_t kSdoQueueDepth = 1000 * 10;
    static constexpr uint32_t kSdoResponseQueueDepth = 1000 * 10;

    static constexpr uint32_t kMaxSlaves = 16;
    static constexpr uint32_t kMaxPdoInputBytes = 1024;
    static constexpr uint32_t kMaxPdoOutputBytes = 512;
    static constexpr uint32_t kMaxSdoDataBytes = 256;

    // Where each slave's process data lives inside PdoFrame::inputs/outputs.
    struct SlaveLayout
    {
        uint16_t slave = 0;
        uint16_t inputOffset = 0;
        uint16_t inputLength = 0;
        uint16_t outputOffset = 0;
        uint16_t outputLength = 0;
    };

    // One PDO cycle. `sequence` is written last and is used as a seqlock so a
    // reader never accepts a frame that was overwritten while being copied.
    struct PdoFrame
    {
        uint64_t sequence = 0;
        int64_t  timestampUs = 0;
        uint32_t wkc = 0;
        uint16_t inputLength = 0;
        uint16_t outputLength = 0;
        uint8_t  inputs[kMaxPdoInputBytes] = {};
        uint8_t  outputs[kMaxPdoOutputBytes] = {};
    };

    // One SDO request. `status`/`nativeCode` are filled in by the server once
    // the transfer completes (0 = pending, 1 = ok, <0 = error).
    struct SdoRequest
    {
        uint64_t sequence = 0;
        int32_t  status = 0;
        int32_t  nativeCode = 0;
        uint16_t slave = 0;
        uint16_t index = 0;
        uint8_t  subindex = 0;
        uint8_t  read = 0;           // 0 = download/write, 1 = upload/read
        uint8_t  completeAccess = 0;
        uint16_t dataLength = 0;
        uint8_t  data[kMaxSdoDataBytes] = {};
    };

    // One SDO completion. Produced by the server and read by any number of
    // clients; `requestSequence` matches SdoRequest::sequence.
    // SlotSequence is the internal ring sequence written last (seqlock).
    struct SdoResponse
    {
        uint64_t slotSequence = 0;
        uint64_t requestSequence = 0;
        int64_t  timestampUs = 0;
        int32_t  status = 0;         // 1 = ok, <0 = error
        int32_t  nativeCode = 0;
        uint16_t slave = 0;
        uint16_t index = 0;
        uint8_t  subindex = 0;
        uint8_t  read = 0;
        uint16_t dataLength = 0;
        uint8_t  data[kMaxSdoDataBytes] = {};
    };

    explicit GCMServerRWMem(key_t key = kDefaultKey);
    ~GCMServerRWMem();

    GCMServerRWMem(const GCMServerRWMem &) = delete;
    GCMServerRWMem & operator=(const GCMServerRWMem &) = delete;

    // createIfMissing = true: create the segment, or take over a stale one.
    // createIfMissing = false: attach to an existing segment (client).
    bool open(bool createIfMissing);
    void close();

    [[nodiscard]] bool isOpen() const noexcept { return header_ != nullptr; }
    [[nodiscard]] key_t key() const noexcept { return key_; }
    [[nodiscard]] size_t segmentSize() const noexcept;

    // ---- PDO queue: server produces, clients consume --------------------
    bool publishLayout(const std::vector<SlaveLayout> &layout);
    bool publishPdo(int64_t timestampUs, uint32_t wkc,
                    const void *inputs, uint16_t inputLength,
                    const void *outputs, uint16_t outputLength);

    [[nodiscard]] uint64_t pdoWriteSeq() const;
    [[nodiscard]] std::vector<SlaveLayout> slaveLayout() const;

    // Reads the frame at `cursor` and advances it on success. Returns false if
    // there is nothing new, or if the slot was being overwritten; the caller
    // may simply retry, and the cursor is eventually skipped to the oldest
    // available frame when the reader falls more than the queue depth behind.
    bool readPdoFrame(uint64_t &cursor, PdoFrame &out) const;

    // Reads the most recent frame without touching any caller cursor.
    bool readLatestPdo(PdoFrame &out) const;

    // ---- SDO queue: clients produce, server consumes --------------------
    // Returns false when the queue is full. On success `sequence` (optional)
    // receives the slot id that can be passed to sdoStatus().
    bool pushSdo(const SdoRequest &request, uint64_t *sequence = nullptr);

    // Peeks at the oldest pending request without consuming it. The server
    // then calls completeSdo() exactly once with the same sequence.
    bool peekSdo(SdoRequest &request, uint64_t &sequence) const;
    void completeSdo(uint64_t sequence, int32_t status, int32_t nativeCode = 0);

    // Producer-side result polling: 0 while pending, otherwise the status set
    // by completeSdo(). Returns -EAGAIN when the slot has already been reused.
    [[nodiscard]] int32_t sdoStatus(uint64_t sequence) const;

    // ---- SDO response queue: server produces, clients consume ------------
    void publishSdoResponse(const SdoResponse &response);

    [[nodiscard]] uint64_t sdoResponseSeq() const;
    bool readSdoResponse(uint64_t &cursor, SdoResponse &out) const;
    bool readLatestSdoResponse(SdoResponse &out) const;

    [[nodiscard]] bool sdoEmpty() const;
    [[nodiscard]] size_t sdoPending() const;

private:
    struct SharedHeader
    {
        // Immutable after initialization.
        uint32_t magic = 0;
        uint32_t version = 0;
        uint32_t headerSize = 0;
        uint32_t pdoDepth = 0;
        uint32_t sdoDepth = 0;
        uint32_t maxSlaves = 0;
        uint32_t maxPdoInputBytes = 0;
        uint32_t maxPdoOutputBytes = 0;
        uint32_t maxSdoDataBytes = 0;
        uint64_t totalSize = 0;
        uint64_t pdoFramesOffset = 0;
        uint64_t sdoRequestsOffset = 0;
        uint64_t sdoResponsesOffset = 0;
        int32_t  ownerPid = 0;

        // Mutable state.
        uint32_t layoutCount = 0;
        SlaveLayout layout[kMaxSlaves] = {};

        uint64_t pdoWriteSeq = 0;
        uint64_t sdoResponseWriteSeq = 0;

        pthread_mutex_t sdoMutex {};
        uint64_t sdoHead = 0;
        uint64_t sdoTail = 0;
    };

    static size_t alignUp(size_t value, size_t alignment);

    bool initialize(SharedHeader *header, size_t size);
    bool validate(const SharedHeader *header, size_t size) const;

    [[nodiscard]] PdoFrame * pdoFrames() const;
    [[nodiscard]] SdoRequest * sdoRequests() const;
    [[nodiscard]] SdoResponse * sdoResponses() const;

private:
    key_t    key_;
    int      shmId_{ -1 };
    SharedHeader *header_{ nullptr };
    void *   base_{ nullptr };
    bool     owner_{ false };
};

} // namespace DexRobot
