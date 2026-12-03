/**
* Copyright (C) 2025 - 2027 DexRobot CO., LTD. China
*
* This software is dual-licensed under GPLv3 and a commercial
* license. See the file LICENSE.md distributed with this software for
* full license information.
*
* Date: Dec 2nd, 2026
* Author: Zuo, Ruoyu
*
**/
#pragma once
#include "ConnInterfaceContainer.hxx"
#include <atomic>
#include <cstdio>
#include <memory>
#include <thread>
#ifdef __linux__
#include <net/if.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

extern "C" void ecx_init_context(ecx_contextt *context);

#ifdef __linux__
// SOEM enables promiscuous mode through interface flags on Linux. Restore the
// bit we introduced when temporary inspection ends, including failed startup.
struct InspectionInterfaceFlags {
    std::string name;
    bool captured = false, originallyPromiscuous = false;
    explicit InspectionInterfaceFlags(const std::string &nic) : name(nic) {
        int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
        if (fd < 0) return;
        ifreq request{};
        std::snprintf(request.ifr_name, sizeof(request.ifr_name), "%s", name.c_str());
        if (::ioctl(fd, SIOCGIFFLAGS, &request) == 0) {
            captured = true; originallyPromiscuous = (request.ifr_flags & IFF_PROMISC) != 0;
        }
        ::close(fd);
    }
    ~InspectionInterfaceFlags() {
        if (!captured || originallyPromiscuous) return;
        int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
        if (fd < 0) return;
        ifreq request{};
        std::snprintf(request.ifr_name, sizeof(request.ifr_name), "%s", name.c_str());
        if (::ioctl(fd, SIOCGIFFLAGS, &request) == 0) {
            request.ifr_flags &= ~IFF_PROMISC;
            (void)::ioctl(fd, SIOCSIFFLAGS, &request);
        }
        ::close(fd);
    }
};
#endif

inline int listInspectionInterfaces() {
    auto *adapters = ec_find_adapters();
    for (auto *adapter = adapters; adapter; adapter = adapter->next) {
        std::string error;
        const auto probe = DexRobot::EC::ConnInterfaceContainer::testInterface(adapter->name, error);
        if (probe.exists && probe.physicalEthernet && !probe.loopback && !probe.wireless)
            std::printf("%s\t%s\n", adapter->name, adapter->desc);
    }
    ec_free_adapters(adapters);
    return 0;
}

// Inspection is PRE_OP only: read SII identity and CoE mapping objects, never
// enter OP, transmit PDO outputs, or write application objects. The GUI owns
// stdin: sending quit or closing the pipe cancels and releases the NIC.
inline int inspectInterface(const std::string &interface) {
    setvbuf(stdout, nullptr, _IONBF, 0);
#ifdef __linux__
    InspectionInterfaceFlags flags(interface);
#endif
    auto context = std::make_unique<ecx_contextt>();
    ecx_init_context(context.get());
    if (!ecx_init(context.get(), interface.c_str())) {
        std::fprintf(stderr, "Cannot open %s; check link and packet-capture permissions\n", interface.c_str());
        ecx_close(context.get()); return 1;
    }
    std::atomic<bool> stop{false};
    std::thread control([&] { char command[32]; (void)std::fgets(command, sizeof(command), stdin); stop = true; });
    const int count = ecx_config_init(context.get());
    std::printf("Interface: %s\nDiscovered slaves: %d\n", interface.c_str(), count);
    for (int slave = 1; slave <= count && !stop; ++slave) {
        const auto &device = context->slavelist[slave];
        std::printf("\nSlave %d: %s\nSII identity: vendor=0x%08X product=0x%08X revision=0x%08X\n",
                    slave, device.name, device.eep_man, device.eep_id, device.eep_rev);
        auto read = [&](uint16_t index, uint8_t sub, uint32_t &value) {
            value = 0; int size = sizeof(value);
            if (stop) return false;
            const int rc = ecx_SDOread(context.get(), slave, index, sub, FALSE, &size, &value, 20000);
            if (rc <= 0) std::printf("  SDO 0x%04X:%u unavailable (rc=%d)\n", index, sub, rc);
            value = etohl(value);
            return rc > 0;
        };
        for (uint16_t assignment : {uint16_t(0x1C12), uint16_t(0x1C13)}) {
            std::printf("%s active CoE mapping:\n", assignment == 0x1C12 ? "RxPDO" : "TxPDO");
            uint32_t assignments = 0;
            if (!read(assignment, 0, assignments) || assignments > 255) continue;
            for (uint32_t a = 1; a <= assignments && !stop; ++a) {
                uint32_t mapping = 0, entries = 0;
                if (!read(assignment, a, mapping) || mapping > 65535 || !read(mapping, 0, entries) || entries > 255) continue;
                for (uint32_t e = 1; e <= entries && !stop; ++e) {
                    uint32_t entry = 0;
                    if (read(mapping, e, entry))
                        std::printf("  PDO 0x%04X: 0x%04X:%u %u bits\n", mapping, entry >> 16, (entry >> 8) & 255, entry & 255);
                }
            }
        }
    }
    std::puts("\nInspection complete. Waiting for editor to release interface.");
    control.join();
    ecx_close(context.get());
    return 0;
}
