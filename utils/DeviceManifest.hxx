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

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace DexRobot
{

// One expected EC-device (slave) group inside a product-wise device inventory.
struct DeviceSlaveSpec
{
    uint32_t    vendorId = 0;
    uint32_t    productId = 0;
    uint32_t    revision = 0;
    uint32_t    count = 1;
    std::string name;     // expected SII device name (optional)
};

// One product-wise device type (for example DexHand021Pro). Multiple product
// types may be enabled at the same time; each enabled group has its own
// expected EC-slave inventory and completeness policy.
struct DeviceGroup
{
    std::string                  name;
    bool                         enabled = true;

    // Per-product completeness policy. When true, the group is not published
    // until every declared slave is present; when false, a partial group is
    // allowed to start (ScanResult::Incomplete).
    bool                         strictComplete = false;

    std::vector<DeviceSlaveSpec> slaves;

    [[nodiscard]] size_t totalSlaves() const noexcept;
};

// Reads the product-wise device inventory: EC-slave identity declarations
// plus the per-product completeness policy.
//
// File format:
//
//   [device-DexHand021Pro]
//   enable = true
//   strict_complete = true
//   slave0 = 0x00000001|0x00000002|0x00000001|2|DexHand021Pro
//   slave1 = 0x00FF2000|0x26483052|0x00020111|2|SEENPIN Servo Driver
//
//   [device-OtherProduct]
//   enable = false
//   strict_complete = false
//   slave0 = ...
//
// A section named [device] is accepted as a single legacy group. The group
// name comes from the section suffix or from an explicit `name` key. Keys are
// contiguous slave0..slaveN; fields are
// vendor|product|revision|expected-count|SII-name.
class DeviceManifest final
{
public:
    bool load(const std::string &path, std::string &error);

    [[nodiscard]] const std::vector<DeviceGroup> &groups() const noexcept
    {
        return groups_;
    }

    [[nodiscard]] bool empty() const noexcept { return groups_.empty(); }
    [[nodiscard]] size_t enabledGroupCount() const noexcept;

private:
    std::vector<DeviceGroup> groups_;
};

} // namespace DexRobot
