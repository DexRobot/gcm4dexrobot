/**
* This software is dual-licensed under GPLv3 and a commercial
* license. See the file LICENSE.md distributed with this software for
* full license information.
*
* Date: Dec 2nd, 2026
* Author: Zuo, Ruoyu
*
**/
#pragma once
#include "grcm_ipc.h"
#include <cstdint>
#include <cstdio>
#include <string>

namespace DexRobot {
inline uint32_t interfaceGroupKey(const std::string &nic, const std::string &product) {
    uint32_t hash = 2166136261u;
    // A separator cannot alias another NIC/product pair, including long names.
    for (unsigned char value : "GRCM:interface:" + nic + "\nproduct:" + product) {
        hash ^= value;
        hash *= 16777619u;
    }
    hash &= 0x7fffffffu;
    if (!hash || hash == GRCM_IPC_KEY || hash == GRCM_REGISTRY_KEY) hash ^= 0x5A5A5A5Au;
    return hash;
}
inline std::string interfaceGroupName(const std::string &nic, const std::string &product) {
    char suffix[16]{};
    std::snprintf(suffix, sizeof(suffix), "@%08X", interfaceGroupKey(nic, product));
    return product.substr(0, GRCM_MAX_GROUP_NAME - 10) + suffix;
}
}
