/**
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

    // Identity declared by the slave's ESI XML. `identityMapped` is true when
    // the EEPROM identity did not match all three ESI numeric fields and the
    // association was made through the device type name instead.
    std::string deviceType;       // text of <Device><Type>...</Type>
    uint32_t    esiVendorId = 0;  // ESI <Vendor><Id>
    uint32_t    esiProductId = 0; // ESI <Type ProductCode>
    uint32_t    esiRevision = 0;  // ESI <Type RevisionNo>
    bool        identityMapped = false;
};

}
