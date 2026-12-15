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
#include "InterfaceIdentity.hxx"

#include "platform_ipc.hxx"

#include <cstdio>
#include <cstring>
#include <thread>
#include <string>

namespace
{

int failures = 0;

void check(const bool condition, const char *what)
{
    if (condition)
    {
        std::printf("ok:   %s\n", what);
    }
    else
    {
        std::printf("FAIL: %s\n", what);
        ++failures;
    }

}

grcm_group_info *find(grcm_registry *registry, const char *name)
{
    for (uint32_t i = 0; i < GRCM_MAX_GROUPS; ++i)
    {
        grcm_group_info &entry = registry->groups[i];
        if (entry.state == GRCM_GROUP_ACTIVE &&
            std::strncmp(entry.name, name, GRCM_MAX_GROUP_NAME) == 0)
        {
            return &entry;
        }

    }

    return nullptr;
}

} // namespace

int main()
{
    const key_t key = static_cast<key_t>(0x5A5A1234u);

    const int oldId = ::shmget(key, 0, 0);
    if (oldId >= 0)
    {
        (void)::shmctl(oldId, IPC_RMID, nullptr);
    }

    DexRobot::GrcmRegistry registry(key);
    check(registry.open(true), "open registry");
    check(registry.isOpen(), "registry is open");

    const int id = ::shmget(key, 0, 0);
    check(id >= 0, "registry segment exists");

    auto *view = static_cast<grcm_registry *>(::shmat(id, nullptr, SHM_RDONLY));
    check(view != reinterpret_cast<void *>(-1), "attach registry");

    if (view == reinterpret_cast<void *>(-1))
    {
        registry.close();
        return 1;
    }

    check(view->header.magic == GRCM_REGISTRY_MAGIC, "registry magic");
    check(view->header.version == GRCM_IPC_ABI_VERSION, "registry version");
    check(view->header.capacity == GRCM_MAX_GROUPS, "registry capacity");

    check(registry.publish("Boards", 0x111u, 4096u, 5u), "publish Boards");
    check(registry.publish("Actuators", 0x222u, 8192u, 5u), "publish Actuators");
    check(view->header.count == 2, "active count is 2");

    grcm_group_info *boards = find(view, "Boards");
    check(boards != nullptr, "Boards entry exists");
    if (boards != nullptr)
    {
        check(boards->key == 0x111u, "Boards key");
        check(boards->segment_size == 4096u, "Boards segment size");
        check(boards->layout_version == 5u, "Boards layout version");
        check(boards->generation == 1u, "Boards first generation");
    }

    check(registry.publish("Boards", 0x333u, 4096u, 5u), "update Boards");
    boards = find(view, "Boards");
    check(boards != nullptr && boards->key == 0x333u && boards->generation == 2u,
          "Boards update bumps generation");

    const std::string tooLong(GRCM_MAX_GROUP_NAME, 'x');
    check(!registry.publish(tooLong, 0x444u, 4096u, 5u), "over-long group name rejected");

    check(registry.remove("Boards"), "remove Boards");
    check(view->header.count == 1, "active count is 1");
    check(find(view, "Boards") == nullptr, "Boards entry removed");
    check(!registry.remove("Missing"), "removing missing group fails");

    registry.clear();
    check(view->header.count == 0, "clear removes all groups");

    const auto nameA = DexRobot::interfaceGroupName("eth0", "DexHand021Pro");
    const auto nameB = DexRobot::interfaceGroupName("eth1", "DexHand021Pro");
    const auto keyA = DexRobot::interfaceGroupKey("eth0", "DexHand021Pro");
    const auto keyB = DexRobot::interfaceGroupKey("eth1", "DexHand021Pro");
    check(keyA != keyB && nameA != nameB, "same product is isolated per interface");
    check(keyA == DexRobot::interfaceGroupKey("eth0", "DexHand021Pro"),
          "interface keys are stable");
    check(registry.publish(nameA, keyA, 4096, 6) && registry.publish(nameB, keyB, 4096, 6),
          "publish identical products on two interfaces");
    check(view->header.count == 2 && find(view, nameA.c_str()) && find(view, nameB.c_str()),
          "both interface groups discoverable");
    std::thread writerA(
        [&]
        {
            for (int i = 0; i < 100; ++i)
            {
                registry.publish(nameA, keyA, 4096, 6);
            }

        });

    std::thread writerB(
        [&]
        {
            for (int i = 0; i < 100; ++i)
            {
                registry.publish(nameB, keyB, 4096, 6);
            }

        });

    writerA.join();
    writerB.join();
    check(view->header.count == 2 && find(view, nameA.c_str())->generation == 101 &&
              find(view, nameB.c_str())->generation == 101,
          "concurrent interface publication preserves both groups");
    check(registry.remove(nameA) && find(view, nameB.c_str()) && view->header.count == 1,
          "removing one interface preserves the other");
    registry.clear();
    ::shmdt(view);
    registry.close();
    check(::shmget(key, 0, 0) < 0, "registry segment removed on close");

    // A segment owned by a dead PID must be reclaimed.
    const int staleId = ::shmget(key, sizeof(grcm_registry), IPC_CREAT | IPC_EXCL | 0666);
    check(staleId >= 0, "create stale registry segment");

    if (staleId >= 0)
    {
        auto *stale = static_cast<grcm_registry *>(::shmat(staleId, nullptr, 0));
        check(stale != reinterpret_cast<void *>(-1), "attach stale registry");

        if (stale != reinterpret_cast<void *>(-1))
        {
            std::memset(stale, 0, sizeof(grcm_registry));
            stale->header.magic = GRCM_REGISTRY_MAGIC;
            stale->header.version = GRCM_IPC_ABI_VERSION;
            stale->header.capacity = GRCM_MAX_GROUPS;
            stale->header.segment_size = sizeof(grcm_registry);
            stale->header.owner_pid = 0x7FFFFFF0;
            ::shmdt(stale);
        }

        DexRobot::GrcmRegistry takeover(key);
        check(takeover.open(true), "take over stale registry");
        check(takeover.isOpen(), "takeover registry open");
        takeover.close();
        check(::shmget(key, 0, 0) < 0, "stale registry removed");
    }

    if (failures == 0)
    {
        std::printf("registry tests passed\n");
    }
    else
    {
        std::printf("registry tests FAILED: %d\n", failures);
    }

    return failures == 0 ? 0 : 1;
}
