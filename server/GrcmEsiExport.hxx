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
* Runtime IO-map to ESI XML exporter.
*
* The public client library does not depend on protobuf; this file contains a
* narrow wire-format reader for the fields of SegmentDescriptor that are
* relevant to the process-data map.
**/

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace DexRobot
{

struct GrcmEsiSlave
{
    uint32_t    slave = 0;
    uint32_t    vendorId = 0;
    uint32_t    productId = 0;
    uint32_t    revision = 0;
    uint32_t    inputOffset = 0;
    uint32_t    inputLength = 0;
    uint32_t    outputOffset = 0;
    uint32_t    outputLength = 0;
    std::string deviceType;
};

struct GrcmEsiMap
{
    uint32_t pdoInputBytes = 0;
    uint32_t pdoOutputBytes = 0;
    std::string groupName;
    std::vector<GrcmEsiSlave> slaves;
};

// Reads the serialized dexrobot.ipc.SegmentDescriptor without protobuf.
bool parseGrcmSegmentMap(const uint8_t *data, size_t size, GrcmEsiMap &out,
                         std::string &error);

// Renders one ESI XML document for a slave type.
bool renderGrcmEsiXml(const GrcmEsiSlave &slave, const GrcmEsiMap &map,
                      std::string &xml, std::string &error);

// Writes one ESI XML per unique vendor/product/revision in the group. The
// directory is created if necessary. `fileCount` receives the number written.
bool writeGrcmEsiXmlFiles(const GrcmEsiMap &map, const std::string &directory,
                          size_t &fileCount, std::string &error);

} // namespace DexRobot
