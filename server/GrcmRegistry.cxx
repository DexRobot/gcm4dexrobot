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

#include "GrcmRegistry.hxx"

#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <sstream>
#include <utility>

namespace DexRobot
{

namespace
{

bool processAlive(const int32_t pid)
{
    if (pid <= 0)
    {
        return false;
    }

    if (::kill(static_cast<pid_t>(pid), 0) == 0)
    {
        return true;
    }

    return errno == EPERM;
}

} // namespace

GrcmRegistry::GrcmRegistry(const key_t key, Logger::PTR logger)
    : logger_(std::move(logger)), key_(key)
{
}

GrcmRegistry::~GrcmRegistry()
{
    close();
}

void GrcmRegistry::log(const std::string &message, const LOG_LEVEL level) const
{
    if (logger_ && level <= logger_->logLevel())
    {
        logger_->writeLine("[GrcmRegistry] " + message);
    }

}

void GrcmRegistry::logSystemError(const char *operation, int id, int error) const
{
    std::ostringstream message;
    message << operation << " failed: key=0x" << std::hex << static_cast<uint32_t>(key_) << std::dec
            << " shmid=" << id << " requested_size=" << sizeof(grcm_registry)
            << " pid=" << ::getpid() << " uid=" << ::geteuid() << " errno=" << error << " ("
            << std::strerror(error) << ")";
    log(message.str());
}

bool GrcmRegistry::open(const bool createIfMissing)
{
    close();

    const size_t size = sizeof(grcm_registry);
    int id = ::shmget(key_, size, IPC_CREAT | IPC_EXCL | 0666);

    if (id < 0)
    {
        const int error = errno;
        if (!createIfMissing || error != EEXIST)
        {
            logSystemError("shmget(create)", id, error);
            return false;
        }

        id = ::shmget(key_, 0, 0);
        if (id < 0)
        {
            logSystemError("shmget(existing/recreate)", id, errno);
            return false;
        }

        void *existingBase = ::shmat(id, nullptr, 0);
        if (existingBase == reinterpret_cast<void *>(-1))
        {
            logSystemError("shmat(existing)", id, errno);
            return false;
        }

        const auto *existing = static_cast<const grcm_registry *>(existingBase);

        struct shmid_ds status
        {
        };

        const int statResult = ::shmctl(id, IPC_STAT, &status);
        if (statResult != 0)
        {
            const int error = errno;
            logSystemError("shmctl(IPC_STAT)", id, error);
            if (::shmdt(existingBase) != 0)
            {
                logSystemError("shmdt(after IPC_STAT failure)", id, errno);
            }

            return false;
        }

        const bool sizeOk = status.shm_segsz == sizeof(grcm_registry);

        const bool stale = !sizeOk || existing->header.magic != GRCM_REGISTRY_MAGIC ||
                           existing->header.version != GRCM_IPC_ABI_VERSION ||
                           !processAlive(existing->header.owner_pid);

        const int32_t ownerPid = sizeOk ? existing->header.owner_pid : -1;
        if (!sizeOk)
        {
            log("Existing segment size/stat mismatch: shmid=" + std::to_string(id) +
                " size=" + std::to_string(status.shm_segsz));
        }

        if (::shmdt(existingBase) != 0)
        {
            logSystemError("shmdt(existing)", id, errno);
        }

        if (!stale)
        {
            log("Registry already owned by a live process: owner_pid=" + std::to_string(ownerPid) +
                " shmid=" + std::to_string(id));
            return false;
        }

        log("Reclaiming stale/incompatible registry: shmid=" + std::to_string(id) +
                " owner_pid=" + std::to_string(ownerPid),
            LOG_LEVEL::DX_WARN);

        if (::shmctl(id, IPC_RMID, nullptr) != 0)
        {
            logSystemError("shmctl(IPC_RMID)", id, errno);
        }

        id = ::shmget(key_, size, IPC_CREAT | IPC_EXCL | 0666);
        if (id < 0)
        {
            logSystemError("shmget(existing/recreate)", id, errno);
            return false;
        }

    }

    base_ = ::shmat(id, nullptr, 0);
    if (base_ == reinterpret_cast<void *>(-1))
    {
        logSystemError("shmat(new)", id, errno);
        base_ = nullptr;
        if (::shmctl(id, IPC_RMID, nullptr) != 0)
        {
            logSystemError("shmctl(IPC_RMID)", id, errno);
        }

        return false;
    }

    shmId_ = id;
    registry_ = static_cast<grcm_registry *>(base_);
    owner_ = true;

    if (!initialize())
    {
        close();
        return false;
    }

    return true;
}

bool GrcmRegistry::initialize()
{
    if (registry_ == nullptr)
    {
        log("initialize failed: registry is not attached");
        return false;
    }

    std::memset(registry_, 0, sizeof(grcm_registry));

    registry_->header.magic = GRCM_REGISTRY_MAGIC;
    registry_->header.version = GRCM_IPC_ABI_VERSION;
    registry_->header.capacity = GRCM_MAX_GROUPS;
    registry_->header.count = 0;
    registry_->header.segment_size = sizeof(grcm_registry);
    registry_->header.owner_pid = static_cast<int32_t>(::getpid());
    registry_->header.reserved = 0;
    registry_->header.write_seq = 0;

    return true;
}

void GrcmRegistry::close()
{
    if (base_ != nullptr)
    {
        if (::shmdt(base_) != 0)
        {
            logSystemError("shmdt(close)", shmId_, errno);
        }

        base_ = nullptr;
    }

    if (owner_ && shmId_ >= 0)
    {
        if (::shmctl(shmId_, IPC_RMID, nullptr) != 0)
        {
            logSystemError("shmctl(close IPC_RMID)", shmId_, errno);
        }

    }

    shmId_ = -1;
    registry_ = nullptr;
    owner_ = false;
}

void GrcmRegistry::beginWrite()
{
    std::atomic_ref<uint64_t>(registry_->header.write_seq).fetch_add(1, std::memory_order_acq_rel);
}

void GrcmRegistry::endWrite()
{
    std::atomic_ref<uint64_t>(registry_->header.write_seq).fetch_add(1, std::memory_order_release);
}

grcm_group_info *GrcmRegistry::find(const std::string &name)
{
    for (uint32_t i = 0; i < GRCM_MAX_GROUPS; ++i)
    {
        grcm_group_info &group = registry_->groups[i];
        if (group.state == GRCM_GROUP_ACTIVE && name == group.name)
        {
            return &group;
        }

    }

    return nullptr;
}

void GrcmRegistry::recomputeCount()
{
    uint32_t count = 0;
    for (uint32_t i = 0; i < GRCM_MAX_GROUPS; ++i)
    {
        if (registry_->groups[i].state == GRCM_GROUP_ACTIVE)
        {
            ++count;
        }

    }

    registry_->header.count = count;
}

bool GrcmRegistry::publish(const std::string &name, const uint32_t groupKey,
                           const uint64_t segmentSize, const uint32_t layoutVersion)
{
    std::lock_guard guard(writeMutex_);
    if (registry_ == nullptr || name.empty() || name.size() >= GRCM_MAX_GROUP_NAME)
    {
        return false;
    }

    grcm_group_info *group = find(name);
    grcm_group_info *freeSlot = nullptr;

    if (group == nullptr)
    {
        for (uint32_t i = 0; i < GRCM_MAX_GROUPS; ++i)
        {
            if (registry_->groups[i].state != GRCM_GROUP_ACTIVE)
            {
                freeSlot = &registry_->groups[i];
                break;
            }

        }

        if (freeSlot == nullptr)
        {
            return false;
        }

    }

    beginWrite();

    if (group == nullptr)
    {
        group = freeSlot;
        std::memset(group, 0, sizeof(*group));
        std::memcpy(group->name, name.c_str(), name.size() + 1);
        group->key = groupKey;
        group->state = GRCM_GROUP_ACTIVE;
        group->segment_size = segmentSize;
        group->layout_version = layoutVersion;
        group->generation = 1;
    }
    else
    {
        group->key = groupKey;
        group->state = GRCM_GROUP_ACTIVE;
        group->segment_size = segmentSize;
        group->layout_version = layoutVersion;
        ++group->generation;
    }

    recomputeCount();
    endWrite();
    return true;
}

bool GrcmRegistry::remove(const std::string &name)
{
    std::lock_guard guard(writeMutex_);
    if (registry_ == nullptr)
    {
        return false;
    }

    grcm_group_info *group = find(name);
    if (group == nullptr)
    {
        return false;
    }

    beginWrite();
    std::memset(group, 0, sizeof(*group));
    group->state = GRCM_GROUP_FREE;
    recomputeCount();
    endWrite();
    return true;
}

void GrcmRegistry::clear()
{
    std::lock_guard guard(writeMutex_);
    if (registry_ == nullptr)
    {
        return;
    }

    beginWrite();
    std::memset(registry_->groups, 0, sizeof(registry_->groups));
    registry_->header.count = 0;
    endWrite();
}

} // namespace DexRobot
