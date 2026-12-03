/**
* Copyright (C) 2025 - 2027 DexRobot CO., LTD. China
*
* This software is dual-licensed under GPLv3 and a commercial
* license. See the file LICENSE.md distributed with this software for
* full license information.
*
* Date: Oct 23rd, 2026
* Author: Zuo, Ruoyu
*
**/

#pragma once

#include <map>
#include <string>
#include "IConnAdapter.hxx"

namespace DexRobot::EC
{

// Result of the local capability check. It only inspects the network
// interface, it never puts EtherCAT frames on the wire.
struct InterfaceProbe
{
    bool exists    = false;
    bool linkUp    = false;
    bool plugged   = false;
    bool loopback  = false;
    bool wireless  = false;
    bool rawSocket = false;
    // False when the platform has no OS-level checks. Loopback/wireless are
    // then inferred from names, and link state and raw-socket access are left
    // for SOEM to validate in ecx_init().
    bool detailed = false;
    bool physicalEthernet = false;

    InterfaceProbe() = default;
    InterfaceProbe(const bool exist,
        const bool lkUp,
        const bool lb,
        const bool wl,
        const bool raw,
        const bool detailed)
        : exists(exist), linkUp(lkUp), loopback(lb), wireless(wl), rawSocket(raw), detailed(detailed)
    {}

    InterfaceProbe(const InterfaceProbe & rhs)
    {
        this->exists    = rhs.exists;
        this->linkUp    = rhs.linkUp;
        this->loopback  = rhs.loopback;
        this->wireless  = rhs.wireless;
        this->rawSocket = rhs.rawSocket;
        this->detailed  = rhs.detailed;
        this->physicalEthernet = rhs.physicalEthernet;
        this->plugged = rhs.plugged;
    }

    [[nodiscard]] bool usable() const
    {
        if (!exists || loopback || wireless)
        {
            return false;
        }
        if (!detailed)
        {
            return true;
        }
        return linkUp && rawSocket;
    }

    [[nodiscard]] bool pluggedIn() const
    {
        return plugged;
    }
};

class ConnInterfaceContainer final : public std::map<std::string, InterfaceProbe>
{
public:
    static InterfaceProbe testInterface(const std::string &interface_name, std::string &error);
    static IConnAdapter::PTR tryCreateMaster(const std::string &interface, AdapterType type);

private:
    void initInterfaceList();

#if !defined(__linux__)
    static bool containsNoCase(std::string_view haystack, std::string_view needle);
    static bool looksLikeLoopback(std::string_view name, std::string_view desc);
    static bool looksLikeWireless(std::string_view desc);
#endif

public:

    ConnInterfaceContainer();
    ~ConnInterfaceContainer() = default;

    [[nodiscard]] bool isEmpty() const;
    [[nodiscard]] const std::string & nextInterface();

private:
    /// Iterators for forward accessing
    iterator fitr;
    std::string dummy_if_name;
    InterfaceProbe dummy_if_desc;
};

}
