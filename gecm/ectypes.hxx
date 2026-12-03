/**
* Copyright (C) 2025 - 2027 DexRobot CO., LTD. China
*
* This software is dual-licensed under GPLv3 and a commercial
* license. See the file LICENSE.md distributed with this software for
* full license information.
*
* Date: Oct 23rd, 2026
* Author: Zuo, Ruoyu
*         Sheng, Xiaolong
*
**/

#pragma once

#include <string>
#include <typedefs.hxx>

namespace DexRobot
{

struct EcSlaveInfo
{
    uint8_t     slave = 0;      // slave index number
    std::string name;
    uint32_t    vendorId = 0;
    uint32_t    productId = 0;
    uint16_t    inBytes = 0;
    uint16_t    outBytes = 0;
    bool        op = false;

    // Identity declared by the applicable source. Currently that is always the
    // device inventory; ESI XML matching is retained for a future revision.
    // `identityMapped` is true when the EEPROM identity did not match the
    // declared vendor/product and the association was made through the SII
    // device name instead.
    std::string deviceType;       // <Device><Type> text or inventory name
    uint32_t    esiVendorId = 0;  // declared vendor id
    uint32_t    esiProductId = 0; // declared product code
    uint32_t    esiRevision = 0;  // declared revision
    bool        identityMapped = false;
    std::string declarationSource; // "esi", "manifest", or empty
};

}
