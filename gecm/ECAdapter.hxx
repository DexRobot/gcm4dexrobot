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

#include <soem/soem.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <thread>

#include "typedef.hxx"
#include "IConnAdapter.h"

namespace DexRobot
{

class ECAdapter : public IConnAdapter
{
public:

private:
    struct Config
    {
        uint16_t cycleUs = 1000;
        bool     dcSync  = true;
    };

    struct Bus
    {
        ecx_contextt ctx {};
        uint8_t      ioMap[4096] = {};
        uint16_t     expectedWkc = 0;
        std::mutex   mtx;             // serializes PDO and SDO frames
    };

    struct Runtime
    {
        std::atomic<bool>     opened{false};
        std::atomic<bool>     running{false};
        std::atomic<bool>     pdoHealthy{false};
        std::atomic<uint16_t> lastWkc{0};
        std::thread           thread;
    };

    std::string ifName_;
    Config      cfg_;
    Bus         bus_;
    std::vector<EcSlaveInfo> slaves_;
    Runtime     rt_;

    // std::atomic<IEcProcessDataHandler*> handler_{nullptr};
};

}
