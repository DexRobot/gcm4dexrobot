/**
* Copyright (C) 2025 - 2027 DexRobot CO., LTD. China
*
* This software is dual-licensed under GPLv3 and a commercial
* license. See the file LICENSE.md distributed with this software for
* full license information.
*
* Date: Nov 18th, 2026
* Author: Zuo, Ruoyu
*
**/

#pragma once

#include "grcm_ipc.h"
#include "logger.hxx"

#include "platform_ipc.hxx"

#include <cstdint>
#include <string>
#include <mutex>

namespace DexRobot
{

// Server-side owner of the GRCM group registry segment.
//
// The registry maps product-wise device-group names (for example
// "DexHand021Pro") to the System V key of their data segment. It is a small
// fixed-size segment at GRCM_REGISTRY_KEY and uses a seqlock
// (grcm_registry_header::write_seq) so clients can snapshot it without
// sharing a mutex.
class GrcmRegistry final
{
public:
    explicit GrcmRegistry(key_t key = static_cast<key_t>(GRCM_REGISTRY_KEY),
                          Logger::PTR logger = nullptr);
    ~GrcmRegistry();

    GrcmRegistry(const GrcmRegistry &) = delete;
    GrcmRegistry &operator=(const GrcmRegistry &) = delete;

    // createIfMissing = true: create the registry, or take over a stale one.
    // Returns false if a live process owns it.
    bool open(bool createIfMissing);
    void close();

    [[nodiscard]] bool isOpen() const noexcept { return registry_ != nullptr; }
    [[nodiscard]] key_t key() const noexcept { return key_; }

    // Adds or updates an active group. Bumps its generation.
    bool publish(const std::string &name, uint32_t groupKey,
                 uint64_t segmentSize, uint32_t layoutVersion);

    // Marks a group free. Returns false if it was not registered.
    bool remove(const std::string &name);

    void clear();

private:
    void log(const std::string &message, LOG_LEVEL level = LOG_LEVEL::DX_ERROR) const;
    void logSystemError(const char *operation, int id, int error) const;
    Logger::PTR logger_;
    bool initialize();
    grcm_group_info *find(const std::string &name);
    void beginWrite();
    void endWrite();
    void recomputeCount();

    std::mutex writeMutex_;
    key_t           key_;
    int             shmId_{ -1 };
    grcm_registry * registry_{ nullptr };
    void *          base_{ nullptr };
    bool            owner_{ false };
};

} // namespace DexRobot
