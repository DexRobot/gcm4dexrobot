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
