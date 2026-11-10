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
};

}
