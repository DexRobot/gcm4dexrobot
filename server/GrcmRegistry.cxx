/**
* This software is dual-licensed under GPLv3 and a commercial
* license. See the file LICENSE.md distributed with this software for
* full license information.
*
* Date: Nov 18th, 2026
* Author: Zuo, Ruoyu
*
**/

#include "GrcmRegistry.hxx"

#include <sys/ipc.h>
#include <sys/shm.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstring>

namespace DexRobot
{

namespace
{

bool processAlive(const int32_t pid)
{
    if (pid <= 0)
        return false;

    if (::kill(static_cast<pid_t>(pid), 0) == 0)
        return true;

    return errno == EPERM;
}

} // namespace

GrcmRegistry::GrcmRegistry(const key_t key)
: key_(key)
{
}

GrcmRegistry::~GrcmRegistry()
{
    close();
}

bool GrcmRegistry::open(const bool createIfMissing)
{
    close();

    const size_t size = sizeof(grcm_registry);
    int id = ::shmget(key_, size, IPC_CREAT | IPC_EXCL | 0666);

    if (id < 0)
    {
        if (!createIfMissing || errno != EEXIST)
            return false;

        id = ::shmget(key_, 0, 0);
        if (id < 0)
            return false;

        void *existingBase = ::shmat(id, nullptr, 0);
        if (existingBase == reinterpret_cast<void *>(-1))
            return false;

        const auto *existing =
            static_cast<const grcm_registry *>(existingBase);

        struct shmid_ds status {};
        const bool sizeOk =
            ::shmctl(id, IPC_STAT, &status) == 0
            && status.shm_segsz == sizeof(grcm_registry);

        const bool stale = !sizeOk
                           || existing->header.magic != GRCM_REGISTRY_MAGIC
                           || existing->header.version
                                  != GRCM_IPC_ABI_VERSION
                           || !processAlive(existing->header.owner_pid);

        ::shmdt(existingBase);

        if (!stale)
            return false;

        (void)::shmctl(id, IPC_RMID, nullptr);

        id = ::shmget(key_, size, IPC_CREAT | IPC_EXCL | 0666);
        if (id < 0)
            return false;
    }

    base_ = ::shmat(id, nullptr, 0);
    if (base_ == reinterpret_cast<void *>(-1))
    {
        base_ = nullptr;
        (void)::shmctl(id, IPC_RMID, nullptr);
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
        return false;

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
        ::shmdt(base_);
        base_ = nullptr;
    }

    if (owner_ && shmId_ >= 0)
        (void)::shmctl(shmId_, IPC_RMID, nullptr);

    shmId_ = -1;
    registry_ = nullptr;
    owner_ = false;
}

void GrcmRegistry::beginWrite()
{
    std::atomic_ref<uint64_t>(registry_->header.write_seq)
        .fetch_add(1, std::memory_order_acq_rel);
}

void GrcmRegistry::endWrite()
{
    std::atomic_ref<uint64_t>(registry_->header.write_seq)
        .fetch_add(1, std::memory_order_release);
}

grcm_group_info *GrcmRegistry::find(const std::string &name)
{
    for (uint32_t i = 0; i < GRCM_MAX_GROUPS; ++i)
    {
        grcm_group_info &group = registry_->groups[i];
        if (group.state == GRCM_GROUP_ACTIVE && name == group.name)
            return &group;
    }

    return nullptr;
}

void GrcmRegistry::recomputeCount()
{
    uint32_t count = 0;
    for (uint32_t i = 0; i < GRCM_MAX_GROUPS; ++i)
    {
        if (registry_->groups[i].state == GRCM_GROUP_ACTIVE)
            ++count;
    }
    registry_->header.count = count;
}

bool GrcmRegistry::publish(const std::string &name, const uint32_t groupKey,
                           const uint64_t segmentSize,
                           const uint32_t layoutVersion)
{
    if (registry_ == nullptr || name.empty()
        || name.size() >= GRCM_MAX_GROUP_NAME)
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
            return false;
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
    if (registry_ == nullptr)
        return false;

    grcm_group_info *group = find(name);
    if (group == nullptr)
        return false;

    beginWrite();
    std::memset(group, 0, sizeof(*group));
    group->state = GRCM_GROUP_FREE;
    recomputeCount();
    endWrite();
    return true;
}

void GrcmRegistry::clear()
{
    if (registry_ == nullptr)
        return;

    beginWrite();
    std::memset(registry_->groups, 0, sizeof(registry_->groups));
    registry_->header.count = 0;
    endWrite();
}

} // namespace DexRobot
