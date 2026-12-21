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

#pragma once

#include "GrcmIpcConfig.hxx"
#include "grcm_ipc.h"

#include "platform_ipc.hxx"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace DexRobot
{

// System V shared-memory IPC for the EtherCAT server.
//
// Public layout (offset 0):
//   grcm_shm_prefix          fixed 32-byte discovery manifest
//   SegmentDescriptor bytes  serialized protobuf, up to MAX_DESCRIPTOR_BYTES
//   private SharedHeader     queue metadata (not part of the public ABI)
//   PDO input ring           EC slaves -> clients (single producer, multi-reader)
//   PDO output ring          clients -> EC slaves (multi-producer, single consumer)
//   SDO request ring         clients -> server (multi-producer, single consumer)
//   SDO response ring        server -> clients (single producer, multi-reader)
//
// Third parties should not use this class. They use include/grcm_ipc.h and
// libgrcm_ipc_client, or parse the public prefix and .proto themselves.
class GCMServerRWMem final
{
public:
    using PublicPrefix = grcm_shm_prefix;

    static constexpr key_t DEFAULT_KEY = static_cast<key_t>(GRCM_IPC_KEY);
    static constexpr uint32_t MAGIC = GRCM_SHM_MAGIC;
    static constexpr uint32_t ABI_VERSION = GRCM_IPC_ABI_VERSION;
    static constexpr uint32_t LAYOUT_VERSION = GRCM_IPC_DATA_LAYOUT_VERSION;

    static constexpr uint32_t MAX_DESCRIPTOR_BYTES = 4096;

    using Config = GCMServerRWMemConfig;

    // Compile-time caps: slot payload arrays and the slave-layout table are
    // fixed-size. Runtime Config values must stay within these.
    static constexpr uint32_t MAX_SLAVES = Config::MAX_SLAVES;
    static constexpr uint32_t MAX_PDO_INPUT_BYTES = Config::MAX_PDO_INPUT_BYTES;
    static constexpr uint32_t MAX_PDO_OUTPUT_BYTES = Config::MAX_PDO_OUTPUT_BYTES;
    static constexpr uint32_t MAX_SDO_DATA_BYTES = Config::MAX_SDO_DATA_BYTES;

    static constexpr Config DEFAULT_CONFIG{};

    // Defaults (kept as named constants for existing code).
    static constexpr uint32_t PDO_QUEUE_DEPTH = DEFAULT_CONFIG.pdoQueueDepth;
    static constexpr uint32_t PDO_OUTPUT_QUEUE_DEPTH = DEFAULT_CONFIG.pdoOutputQueueDepth;
    static constexpr uint32_t SDO_QUEUE_DEPTH = DEFAULT_CONFIG.sdoQueueDepth;
    static constexpr uint32_t SDO_RESPONSE_QUEUE_DEPTH = DEFAULT_CONFIG.sdoResponseQueueDepth;

    struct LayoutDescription
    {
        uint32_t abiVersion              = ABI_VERSION;
        uint32_t layoutVersion           = LAYOUT_VERSION;
        uint32_t key                     = static_cast<uint32_t>(DEFAULT_KEY);
        uint64_t segmentSize             = 0;
        Config   config;

        uint32_t pdoLayoutVersion        = 1;
        uint32_t sdoLayoutVersion        = 1;
        uint32_t slaveGroupEdition       = 0;

        uint64_t pdoFramesOffset         = 0;
        uint64_t pdoSlotStride           = 0;
        uint64_t pdoOutputOffset         = 0;
        uint64_t pdoOutputSlotStride     = 0;
        uint64_t sdoRequestsOffset       = 0;
        uint64_t sdoSlotStride           = 0;
        uint64_t sdoResponsesOffset      = 0;
        uint64_t sdoResponseSlotStride   = 0;

        bool     foeSupported            = false;
        uint32_t foeMaxImageBytes        = 0;
    };

    struct SlaveLayout
    {
        uint16_t slave = 0;
        uint16_t inputOffset = 0;
        uint16_t inputLength = 0;
        uint16_t outputOffset = 0;
        uint16_t outputLength = 0;
        uint32_t vendorId = 0;
        uint32_t productId = 0;
        uint32_t revision = 0;
    };

    // One input PDO cycle. `sequence` is written last (seqlock).
    struct PdoFrame
    {
        uint64_t sequence = 0;
        int64_t  timestampUs = 0;
        uint32_t wkc = 0;
        uint16_t inputLength = 0;
        uint16_t outputLength = 0;
        uint8_t  inputs[MAX_PDO_INPUT_BYTES] = {};
        uint8_t  outputs[MAX_PDO_OUTPUT_BYTES] = {};
    };

    // One client output command. `sequence` is written last (seqlock).
    // slaveMask bit 0 = slave 1; zero means "all slaves".
    struct PdoOutputFrame
    {
        uint64_t sequence = 0;
        int64_t  timestampUs = 0;
        uint64_t slaveMask = 0;
        uint16_t outputLength = 0;
        uint16_t reserved = 0;
        uint8_t  outputs[MAX_PDO_OUTPUT_BYTES] = {};
    };

    struct SdoRequest
    {
        uint64_t sequence = 0;
        int32_t  status = 0;
        int32_t  nativeCode = 0;
        uint16_t slave = 0;
        uint16_t index = 0;
        uint8_t  subindex = 0;
        uint8_t  read = 0;
        uint8_t  completeAccess = 0;
        uint16_t dataLength = 0;
        uint8_t  data[MAX_SDO_DATA_BYTES] = {};
    };

    struct SdoResponse
    {
        uint64_t slotSequence = 0;
        uint64_t requestSequence = 0;
        int64_t  timestampUs = 0;
        int32_t  status = 0;
        int32_t  nativeCode = 0;
        uint16_t slave = 0;
        uint16_t index = 0;
        uint8_t  subindex = 0;
        uint8_t  read = 0;
        uint16_t dataLength = 0;
        uint8_t  data[MAX_SDO_DATA_BYTES] = {};
    };

    explicit GCMServerRWMem(key_t key = DEFAULT_KEY,
                            const Config &config = DEFAULT_CONFIG);
    ~GCMServerRWMem();

    GCMServerRWMem(const GCMServerRWMem &) = delete;
    GCMServerRWMem & operator=(const GCMServerRWMem &) = delete;

    // createIfMissing = true: create the segment or take over a stale one.
    // createIfMissing = false: attach to the existing segment using the
    // fixed key (shmget + shmat).
    bool open(bool createIfMissing);
    void close();

    [[nodiscard]] bool isOpen() const noexcept { return header_ != nullptr; }
    [[nodiscard]] key_t key() const noexcept { return key_; }
    [[nodiscard]] size_t segmentSize() const noexcept;
    [[nodiscard]] LayoutDescription describe() const;

    // Public manifest (first bytes of the segment); valid once open() ran.
    [[nodiscard]] const PublicPrefix * publicPrefix() const noexcept
    {
        return prefix_;
    }

    // Protobuf SegmentDescriptor stored in the public region.
    bool publishDescriptor(const void *data, size_t length);
    bool readDescriptor(std::vector<uint8_t> &data) const;

    // Validates a System V segment by id without knowing the server state.
    [[nodiscard]] static bool probeSegment(int shmid) noexcept;

    // Removes orphaned GRCM data segments whose owner process is gone.
    // Returns the number of segments removed.
    static size_t reclaimStaleSegments();

    // ---- Input PDO: server produces, clients consume --------------------
    bool publishLayout(const std::vector<SlaveLayout> &layout);
    bool publishPdo(int64_t timestampUs, uint32_t wkc,
                    const void *inputs, uint16_t inputLength,
                    const void *outputs, uint16_t outputLength);

    [[nodiscard]] uint64_t pdoWriteSeq() const;
    [[nodiscard]] std::vector<SlaveLayout> slaveLayout() const;
    bool readPdoFrame(uint64_t &cursor, PdoFrame &out) const;
    bool readLatestPdo(PdoFrame &out) const;

    // ---- Output PDO: clients produce, server consumes -------------------
    bool pushPdoOutput(const void *outputs, uint16_t length, uint64_t slaveMask,
                       uint64_t *sequence = nullptr);
    [[nodiscard]] uint64_t pdoOutputSeq() const;
    // Single consumer (the server); advances the shared output tail.
    bool readPdoOutput(PdoOutputFrame &out) const;

    void completePdoOutput(uint64_t sequence, const grcm_pdo_write_result &result);
    bool pdoOutputResult(uint64_t sequence, grcm_pdo_write_result &result) const;
    bool requestRulesReload(uint16_t slave, uint64_t &sequence);
    bool takeRulesReload(uint16_t &slave, uint64_t &sequence);
    void completeRulesReload(uint64_t sequence, bool ok, const std::string &detail,
                             uint64_t version);
    void setRulesVersion(uint64_t version);
    bool rulesStatus(grcm_secure_rules_status &status) const;

    // ---- SDO requests: clients produce, server consumes -----------------
    bool pushSdo(const SdoRequest &request, uint64_t *sequence = nullptr);
    bool peekSdo(SdoRequest &request, uint64_t &sequence) const;
    void completeSdo(uint64_t sequence, int32_t status, int32_t nativeCode = 0);
    [[nodiscard]] int32_t sdoStatus(uint64_t sequence) const;
    [[nodiscard]] bool sdoEmpty() const;
    [[nodiscard]] size_t sdoPending() const;

    // ---- SDO responses: server produces, clients consume ----------------
    void publishSdoResponse(const SdoResponse &response);
    [[nodiscard]] uint64_t sdoResponseSeq() const;
    bool readSdoResponse(uint64_t &cursor, SdoResponse &out) const;
    bool readLatestSdoResponse(SdoResponse &out) const;

    // ---- FoE control (data is read from a client-created mmap) ----------
    //
    // Exactly one FoE request per group can be queued/running. The image
    // bytes are not stored in this segment: FoeRequest::source_path names a
    // client-owned memfd/file that the server maps read-only.
    using FoeRequest = grcm_foe_request;
    using FoeProgress = grcm_foe_progress;

    [[nodiscard]] bool foeSupported() const;
    [[nodiscard]] uint32_t foeMaxImageBytes() const;
    [[nodiscard]] bool foeBusy() const;

    // Client: queue a request. Returns false if one is already queued/running
    // or the request is malformed.
    bool pushFoe(const FoeRequest &request, uint64_t *sequence = nullptr);

    // Server worker: take the queued request and mark it RUNNING.
    bool peekFoe(FoeRequest &request, uint64_t &sequence) const;

    // Server worker: update the progress snapshot (RUNNING).
    bool publishFoeProgress(uint64_t sequence, uint32_t percent,
                            uint64_t bytesDone);
    // Server worker: publish the terminal state (DONE or FAILED).
    bool completeFoe(uint64_t sequence, uint32_t state, int32_t status,
                     int32_t nativeCode, const std::string &detail);

    // Client: snapshot the progress for one request sequence.
    bool readFoeProgress(uint64_t sequence, FoeProgress &out) const;

private:
    struct SharedHeader
    {
        // Immutable after initialization.
        uint32_t magic = 0;
        uint32_t version = 0;
        uint32_t headerSize = 0;
        uint32_t pdoDepth = 0;
        uint32_t pdoOutputDepth = 0;
        uint32_t sdoDepth = 0;
        uint32_t sdoResponseDepth = 0;
        uint32_t maxSlaves = 0;
        uint32_t pdoLayoutVersion = 0;
        uint32_t sdoLayoutVersion = 0;
        uint32_t slaveGroupEdition = 0;
        uint32_t maxPdoInputBytes = 0;
        uint32_t maxPdoOutputBytes = 0;
        uint32_t maxSdoDataBytes = 0;
        uint64_t totalSize = 0;
        uint64_t pdoFramesOffset = 0;
        uint64_t pdoOutputOffset = 0;
        uint64_t sdoRequestsOffset = 0;
        uint64_t sdoResponsesOffset = 0;
        int32_t  ownerPid = 0;

        // Mutable state.
        uint32_t layoutCount = 0;
        SlaveLayout layout[MAX_SLAVES] = {};

        uint64_t pdoWriteSeq = 0;
        uint64_t pdoOutputWriteSeq = 0;
        uint64_t pdoOutputTail = 0;
        uint64_t sdoResponseWriteSeq = 0;

        pthread_mutex_t pdoOutputMutex {};
        pthread_mutex_t sdoMutex {};
        uint64_t sdoHead = 0;
        uint64_t sdoTail = 0;

        struct OutputResult
        {
            uint64_t sequence = 0, version = 0;
            uint32_t status = 0, slave = 0, rule = 0, length = 0;
            uint64_t outputs[GRCM_MAX_PDO_OUTPUT_BYTES / 8]{};
        } outputResults[256]{};

        pthread_mutex_t rulesMutex{};
        grcm_secure_rules_status rulesStatus{};

        // FoE control. `foeState` and the request slot are guarded by
        // foeMutex; the progress snapshot is published with foeProgressSeq
        // (seqlock). The image data lives outside the segment.
        uint32_t          foeSupported = 0;
        uint32_t          foeMaxImageBytes = 0;
        uint64_t          foeRequestSeq = 0;
        uint64_t          foeActiveSeq = 0;
        uint32_t          foeState = GRCM_FOE_STATE_FREE;
        uint32_t          foeReserved = 0;
        uint64_t          foeProgressSeq = 0;
        grcm_foe_request  foeRequest {};
        grcm_foe_progress foeProgress {};
        pthread_mutex_t   foeMutex {};
    };

    static size_t alignUp(size_t value, size_t alignment);
    static size_t headerOffset() noexcept;
    static size_t computeSize(const Config &config) noexcept;

    bool initialize(PublicPrefix *prefix, SharedHeader *header, size_t size) const;
    bool validateOwner(const PublicPrefix *prefix, const SharedHeader *header,
                       size_t size) const;
    bool validateClient(const PublicPrefix *prefix, const SharedHeader *header,
                        size_t shmSize) const;

    [[nodiscard]] PdoFrame * pdoFrames() const;
    [[nodiscard]] PdoOutputFrame * pdoOutputs() const;
    [[nodiscard]] SdoRequest * sdoRequests() const;
    [[nodiscard]] SdoResponse * sdoResponses() const;

private:
    key_t         key_;
    Config        config_;
    int           shmId_{ -1 };
    PublicPrefix *prefix_{ nullptr };
    SharedHeader *header_{ nullptr };
    void *        base_{ nullptr };
    bool          owner_{ false };
};

} // namespace DexRobot
