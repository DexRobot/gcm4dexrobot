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

#include <cstdint>
#include <string>

namespace DexRobot
{

// Runtime configuration of the shared-memory IPC segment.
//
// The maximum values are compile-time limits: slot payload arrays and the
// slave-layout table are fixed-size, so these are upper bounds. Queue depths
// and logical payload lengths may be chosen at startup within these bounds.
struct GCMServerRWMemConfig
{
    static constexpr uint32_t MAX_PDO_QUEUE_DEPTH          = 1000 * 120;
    static constexpr uint32_t MAX_PDO_OUTPUT_QUEUE_DEPTH    = 1000 * 10;
    static constexpr uint32_t MAX_SDO_QUEUE_DEPTH          = 1000 * 60;
    static constexpr uint32_t MAX_SDO_RESPONSE_QUEUE_DEPTH  = 1000 * 60;
    static constexpr uint32_t MAX_SLAVES                 = 16;
    static constexpr uint32_t MAX_PDO_INPUT_BYTES          = 1024;
    static constexpr uint32_t MAX_PDO_OUTPUT_BYTES         = 512;
    static constexpr uint32_t MAX_SDO_DATA_BYTES           = 256;

    uint32_t pdoQueueDepth         = 1000 * 30;
    uint32_t pdoOutputQueueDepth   = 1000;
    uint32_t sdoQueueDepth         = 1000 * 10;
    uint32_t sdoResponseQueueDepth = 1000 * 10;
    uint32_t maxSlaves             = 16;
    uint32_t pdoInputBytes         = 1024;
    uint32_t pdoOutputBytes        = 512;
    uint32_t sdoDataBytes          = 256;

    // Layout edition identifiers. These do not size the segment; they let
    // clients distinguish device/group editions that share a layout version.
    uint32_t pdoLayoutVersion  = 1;
    uint32_t sdoLayoutVersion  = 1;
    uint32_t slaveGroupEdition = 0;

    [[nodiscard]] bool validate(std::string &error) const
    {
        if (pdoLayoutVersion == 0)
        {
            error = "pdo_layout_version must be >= 1";
            return false;
        }

        if (sdoLayoutVersion == 0)
        {
            error = "sdo_layout_version must be >= 1";
            return false;
        }

        const auto check = [&error](const char *name, const uint32_t value,
                                    const uint32_t maximum)
        {
            if (value == 0 || value > maximum)
            {
                error = std::string(name) + " must be in [1, "
                        + std::to_string(maximum) + "]";
                return false;
            }
            return true;
        };

        return check("pdo_queue_depth", pdoQueueDepth, MAX_PDO_QUEUE_DEPTH)
               && check("pdo_output_queue_depth", pdoOutputQueueDepth,
                        MAX_PDO_OUTPUT_QUEUE_DEPTH)
               && check("sdo_queue_depth", sdoQueueDepth, MAX_SDO_QUEUE_DEPTH)
               && check("sdo_response_queue_depth", sdoResponseQueueDepth,
                        MAX_SDO_RESPONSE_QUEUE_DEPTH)
               && check("max_slaves", maxSlaves, MAX_SLAVES)
               && check("pdo_input_bytes", pdoInputBytes, MAX_PDO_INPUT_BYTES)
               && check("pdo_output_bytes", pdoOutputBytes, MAX_PDO_OUTPUT_BYTES)
               && check("sdo_data_bytes", sdoDataBytes, MAX_SDO_DATA_BYTES);
    }
};

} // namespace DexRobot
