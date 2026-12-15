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

#include <cstring>
#include <algorithm>
#include <cctype>
#include <soem/soem.h>

#if defined(__linux__)
#include <arpa/inet.h>
#include <linux/if_ether.h>
#include <linux/if_packet.h>
#include <net/if.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "ConnInterfaceContainer.hxx"
#ifdef _WIN32
#include <iphlpapi.h>
#include <ipifcons.h>
#include <netioapi.h>
#include <vector>
#endif

namespace DexRobot::EC
{

/////////////////////////////////////////////////////////////////////////////////
///
///                           AdapterProbe
///
/////////////////////////////////////////////////////////////////////////////////
#if !defined(__linux__)
bool ConnInterfaceContainer::containsNoCase(std::string_view haystack, std::string_view needle)
{
    const auto it = std::search(haystack.begin(), haystack.end(), needle.begin(), needle.end(),
                                [](char a, char b)
                                {
                                    return std::tolower(static_cast<unsigned char>(a)) ==
                                           std::tolower(static_cast<unsigned char>(b));
                                });

    return it != haystack.end();
}

bool ConnInterfaceContainer::looksLikeLoopback(std::string_view name, std::string_view desc)
{
    return containsNoCase(name, "loopback") || containsNoCase(desc, "loopback");
}

// Best effort for platforms without an OS-level query: pcap descriptions are
// localized, so only English-looking wireless adapters are recognized.
bool ConnInterfaceContainer::looksLikeWireless(std::string_view desc)
{
    return containsNoCase(desc, "wireless") || containsNoCase(desc, "wi-fi") ||
           containsNoCase(desc, "wifi") || containsNoCase(desc, "wlan") ||

           containsNoCase(desc, "802.11");
}

#endif

ConnInterfaceContainer::ConnInterfaceContainer()
{
    initInterfaceList();
    if (empty())
    {
        fitr = this->end();
    }
    else
    {
        fitr = this->begin();
    }

}

bool ConnInterfaceContainer::isEmpty() const
{
    return this->empty();
}

[[nodiscard]] const std::string &ConnInterfaceContainer::nextInterface()
{
    if (empty())
    {
        return dummy_if_name;
    }

    if (this->fitr == this->begin())
    {
        return fitr->first;
    }

    if (this->fitr == this->end() || this->fitr == --this->end())
    {
        return dummy_if_name;
    }

    return (++fitr)->first;
}

InterfaceProbe ConnInterfaceContainer::testInterface(const std::string &ifname, std::string &error)
{
    InterfaceProbe probe;

#if defined(__linux__)
    probe.detailed = true;

    const unsigned ifindex = if_nametoindex(ifname.c_str());
    if (ifindex == 0)
    {
        error = "interface does not exist";
        return probe;
    }

    probe.exists = true;

    const int ctl = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (ctl >= 0)
    {
        ifreq ifr{};
        std::snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", ifname.c_str());
        if (::ioctl(ctl, SIOCGIFFLAGS, &ifr) == 0)
        {
            // IFF_UP is only the administrative state; IFF_RUNNING is what
            // carries the physical link (carrier). EtherCAT needs both.
            probe.linkUp = (ifr.ifr_flags & IFF_UP) != 0;
            probe.plugged = (ifr.ifr_flags & IFF_RUNNING) != 0;
            probe.loopback = (ifr.ifr_flags & IFF_LOOPBACK) != 0;
        }

        ::close(ctl);
    }

    if (!probe.plugged)
    {
        error = "no link (NO-CARRIER): cable is unplugged or the EtherCAT "
                "device is powered off";
    }

    const std::string wirelessPath = "/sys/class/net/" + ifname + "/wireless";
    probe.wireless = ::access(wirelessPath.c_str(), F_OK) == 0;
    probe.physicalEthernet =
        !probe.wireless && ::access(("/sys/class/net/" + ifname + "/device").c_str(), F_OK) == 0;

    // EtherCAT needs a raw packet socket, so this also checks for root or
    // CAP_NET_RAW the same way SOEM will when it opens the interface.
    //
    // Deliberately not ecx_init() here: SOEM's Linux setupnic() sets
    // IFF_PROMISC on the interface and never restores it, so using it as a
    // probe would leave the NIC in promiscuous mode. Binding a raw socket
    // performs the same permission check without that side effect.
    const int fd = ::socket(AF_PACKET, SOCK_RAW, htons(ETH_P_ALL));
    if (fd < 0)
    {
        error = std::string("cannot open raw socket (") + std::strerror(errno) +
                "); run as root or grant CAP_NET_RAW";
    }
    else
    {
        sockaddr_ll addr{};
        addr.sll_family = AF_PACKET;
        addr.sll_protocol = htons(ETH_P_ALL);
        addr.sll_ifindex = static_cast<int>(ifindex);

        if (::bind(fd, reinterpret_cast<const sockaddr *>(&addr), sizeof(addr)) == 0)
        {
            probe.rawSocket = true;
        }
        else
        {
            error =
                std::string("cannot bind raw socket to interface (") + std::strerror(errno) + ")";
        }

        ::close(fd);
    }

#else
    // No portable OS query for link state or wireless capability. Match the
    // adapter SOEM lists and filter loopback/wireless from its name and
    // description; SOEM still validates the rest in ecx_init().
    ec_adaptert *adapters = ec_find_adapters();
    for (ec_adaptert *adapter = adapters; adapter != nullptr; adapter = adapter->next)
    {
        if (ifname == adapter->name)
        {
            probe.exists = true;
            probe.loopback = looksLikeLoopback(adapter->name, adapter->desc);
            probe.wireless = looksLikeWireless(adapter->desc);
            break;
        }

    }

    ec_free_adapters(adapters);
#ifdef _WIN32
    ULONG bytes = 16384;
    std::vector<unsigned char> buffer(bytes);
    ULONG rc = GetAdaptersAddresses(
        AF_UNSPEC, 0, nullptr, reinterpret_cast<IP_ADAPTER_ADDRESSES *>(buffer.data()), &bytes);
    if (rc == ERROR_BUFFER_OVERFLOW)
    {
        buffer.resize(bytes);
        rc = GetAdaptersAddresses(AF_UNSPEC, 0, nullptr,
                                  reinterpret_cast<IP_ADAPTER_ADDRESSES *>(buffer.data()), &bytes);
    }

    if (rc == NO_ERROR && probe.exists)
    {
        for (auto *entry = reinterpret_cast<IP_ADAPTER_ADDRESSES *>(buffer.data()); entry;
             entry = entry->Next)
        {
            if (!containsNoCase(ifname, entry->AdapterName))
            {
                continue;
            }

            MIB_IF_ROW2 row{};
            row.InterfaceIndex = entry->IfIndex;
            probe.physicalEthernet = entry->IfType == IF_TYPE_ETHERNET_CSMACD &&
                                     GetIfEntry2(&row) == NO_ERROR &&
                                     row.InterfaceAndOperStatusFlags.HardwareInterface;
            probe.detailed = true;
            probe.linkUp = entry->OperStatus == IfOperStatusUp;
            probe.plugged = probe.linkUp;
            probe.loopback = entry->IfType == IF_TYPE_SOFTWARE_LOOPBACK;
            probe.wireless = entry->IfType == IF_TYPE_IEEE80211;
            if (!probe.loopback && !probe.wireless)
            {
                char pcapError[PCAP_ERRBUF_SIZE]{};
                pcap_t *capture = pcap_open_live(ifname.c_str(), 65536, 0, 1, pcapError);
                probe.rawSocket = capture != nullptr;
                if (capture)
                {
                    pcap_close(capture);
                }
                else
                {
                    error = std::string("cannot open packet capture: ") + pcapError;
                }

            }

            if (!probe.linkUp)
            {
                error = "Ethernet link is down; connect and power the EtherCAT device";
            }

            break;
        }

    }

#endif

    if (!probe.exists)
    {
        error = "interface does not exist";
    }
    else if (probe.loopback)
    {
        error = "loopback interface";
    }
    else if (probe.wireless)
    {
        error = "wireless interface cannot carry EtherCAT frames";
    }

#endif

    return probe;
}

IConnAdapter::PTR ConnInterfaceContainer::tryCreateMaster(const std::string &interface,
                                                          const AdapterType type)
{
    return IConnAdapter::createInstance(interface, type);
}

void ConnInterfaceContainer::initInterfaceList()
{
    ec_adaptert *adapters = ec_find_adapters();
    std::string selected;

    for (ec_adaptert *adapter = adapters; adapter != nullptr; adapter = adapter->next)
    {
        if (adapter->name[0] == '\0')
        {
            continue;
        }

        std::string error;
        const auto &probe = testInterface(adapter->name, error);
        if (probe.usable())
        {
            this->emplace(std::pair<std::string, InterfaceProbe>{adapter->name, probe});
        }

    }

    ec_free_adapters(adapters);
}

} // namespace DexRobot::EC
