/**
* Copyright (C) 2025 - 2027 DexRobot CO., LTD. China
*
* This software is dual-licensed under GPLv3 and a commercial
* license. See the file LICENSE.md distributed with this software for
* full license information.
*
* Date: Nov 17th, 2026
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

// One <Device> entry of an EtherCAT Slave Information (ESI) file:
//
//   <Device>
//     <Type ProductCode="#x00009252" RevisionNo="#x00020111">DexHand021Pro</Type>
//     ...
//   </Device>
//
// `typeName` is the text of the <Type> element; `vendorId` comes from the
// document's <Vendor><Id>.
struct EsiDevice
{
    uint32_t    vendorId = 0;
    uint32_t    productCode = 0;
    uint32_t    revisionNo = 0;
    std::string typeName;
    std::string sourceFile;
};

// Result of mapping an actual EEPROM identity to an ESI declaration.
struct EsiMatch
{
    const EsiDevice *device = nullptr;

    // True when vendor id, product code and revision number all agree.
    // False when the match came from the device type name (a compatibility
    // mapping between an ESI edition and an EEPROM identity that do not
    // share all three numeric values).
    bool exact = false;
};

// Reads ESI XML files and indexes their Device/Type declarations.
//
// The parser is deliberately narrow: it only extracts the vendor id and the
// Device/Type attributes needed for identity validation. It accepts a single
// XML file or a directory (all *.xml and *.esi files, loaded in sorted order).
class EsiCatalog final
{
public:
    // Loads `path` (file or directory). Returns false with a human-readable
    // error for an unreadable path, malformed XML, or a Device without a
    // ProductCode. Comments are ignored.
    bool load(const std::string &path, std::string &error);

    // First device matching vendor/product, or nullptr.
    [[nodiscard]] const EsiDevice *find(uint32_t vendorId,
                                        uint32_t productCode) const;

    // Maps an actual EEPROM identity to an ESI device. An exact match of
    // vendor id + product code + revision number wins. Otherwise, when
    // `typeName` (the SII device name) equals a Device/Type text, that
    // device is returned with exact=false. This keeps ESI editions that
    // disagree on the numeric identity but declare the same device type
    // usable during a transition.
    [[nodiscard]] EsiMatch match(uint32_t vendorId, uint32_t productCode,
                                 uint32_t revisionNo,
                                 const std::string &typeName) const;

    [[nodiscard]] bool hasVendor(uint32_t vendorId) const;

    [[nodiscard]] std::vector<const EsiDevice *> devicesForVendor(
        uint32_t vendorId) const;

    [[nodiscard]] const std::vector<EsiDevice> &devices() const noexcept
    {
        return devices_;
    }

    [[nodiscard]] size_t size() const noexcept { return devices_.size(); }
    [[nodiscard]] bool empty() const noexcept { return devices_.empty(); }

private:
    bool loadFile(const std::string &path, std::string &error);

    std::vector<EsiDevice> devices_;
};

} // namespace DexRobot
