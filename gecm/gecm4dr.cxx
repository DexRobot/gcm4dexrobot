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

#if defined(__linux__)
#include <arpa/inet.h>
#include <linux/if_ether.h>
#include <linux/if_packet.h>
#include <net/if.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace {

const char *yesNo(bool value)
{
    return value ? "yes" : "no";
}

#if !defined(__linux__)
bool containsNoCase(std::string_view haystack, std::string_view needle)
{
    const auto it = std::search(
        haystack.begin(), haystack.end(), needle.begin(), needle.end(),
        [](char a, char b)
        {
            return std::tolower(static_cast<unsigned char>(a)) ==
                   std::tolower(static_cast<unsigned char>(b));
        });
    return it != haystack.end();
}

bool looksLikeLoopback(std::string_view name, std::string_view desc)
{
    return containsNoCase(name, "loopback") || containsNoCase(desc, "loopback");
}

// Best effort for platforms without an OS-level query: pcap descriptions are
// localized, so only English-looking wireless adapters are recognized.
bool looksLikeWireless(std::string_view desc)
{
    return containsNoCase(desc, "wireless") || containsNoCase(desc, "wi-fi") ||
           containsNoCase(desc, "wifi") || containsNoCase(desc, "wlan") ||
           containsNoCase(desc, "802.11");
}
#endif

void printUsage(const char *program)
{
    std::printf(
        "Usage: %s [-i <interface>] [options]\n"
        "\n"
        "Starts an EtherCAT master on <interface>, scans the bus and prints the\n"
        "detected slaves. If no interface is given, the first usable interface\n"
        "is selected automatically.\n"
        "\n"
        "Options:\n"
        "  -i, --interface <name>  network interface to use, e.g. eth0\n"
        "  -t, --test              check whether <interface> can run an EtherCAT\n"
        "                          master, then exit (no frames are sent)\n"
        "  -h, --help              show this help\n",
        program);
}

// Result of the local capability check. It only inspects the network
// interface, it never puts EtherCAT frames on the wire.
struct InterfaceProbe
{
    bool exists = false;
    bool linkUp = false;
    bool loopback = false;
    bool wireless = false;
    bool rawSocket = false;
    // False when the platform has no OS-level checks. Loopback/wireless are
    // then inferred from names, and link state and raw-socket access are left
    // for SOEM to validate in ecx_init().
    bool detailed = false;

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
};

InterfaceProbe probeInterface(const std::string &ifname, std::string &error)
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
            probe.linkUp = (ifr.ifr_flags & IFF_UP) != 0;
            probe.loopback = (ifr.ifr_flags & IFF_LOOPBACK) != 0;
        }
        ::close(ctl);
    }

    const std::string wirelessPath = "/sys/class/net/" + ifname + "/wireless";
    probe.wireless = ::access(wirelessPath.c_str(), F_OK) == 0;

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
            error = std::string("cannot bind raw socket to interface (") +
                    std::strerror(errno) + ")";
        }
        ::close(fd);
    }
#else
    // No portable OS query for link state or wireless capability. Match the
    // adapter SOEM lists and filter loopback/wireless from its name and
    // description; SOEM still validates the rest in ecx_init().
    ec_adaptert *adapters = ec_find_adapters();
    for (ec_adaptert *adapter = adapters; adapter != nullptr;
         adapter = adapter->next)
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

void printProbe(const std::string &ifname, const InterfaceProbe &probe,
                const std::string &error)
{
    std::printf("EtherCAT master capability on '%s':\n", ifname.c_str());
    std::printf("  interface exists: %s\n", yesNo(probe.exists));
    if (probe.detailed)
    {
        std::printf("  link is up:       %s\n", yesNo(probe.linkUp));
    }
    std::printf("  loopback:         %s\n", yesNo(probe.loopback));
    std::printf("  wireless:         %s\n", yesNo(probe.wireless));
    if (probe.detailed)
    {
        std::printf("  raw socket:       %s\n", yesNo(probe.rawSocket));
    }
    std::printf("  usable:           %s\n", probe.usable() ? "YES" : "NO");

    if (!probe.detailed)
    {
        std::printf("  note:             link state and raw-socket access are not checked\n"
                    "                    on this platform; SOEM validates the adapter in\n"
                    "                    ecx_init(). Loopback/wireless detection is based on\n"
                    "                    names and English descriptions only.\n");
    }

    if (!error.empty())
    {
        std::printf("  reason:           %s\n", error.c_str());
    }
    else if (!probe.usable())
    {
        std::printf("  reason:           interface cannot carry EtherCAT frames\n");
    }
}

// Returns the first interface that passes the capability check, or an empty
// string when none is usable. On platforms without OS-level checks, loopback
// and wireless adapters are filtered by name/description heuristics and the
// first remaining adapter wins.
std::string findFirstUsableInterface()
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
        if (probeInterface(adapter->name, error).usable())
        {
            selected = adapter->name;
            break;
        }
    }

    ec_free_adapters(adapters);
    return selected;
}

constexpr auto kBusRetryInterval = std::chrono::seconds(2);
constexpr unsigned kBusLogEvery = 30; // log once a minute while idle

// Broadcast read of the register SOEM itself uses to detect slaves. The
// returned working counter is the number of slaves that responded.
int detectSlaveCount(ecx_contextt *context)
{
    uint16 type = 0;
    return ecx_BRD(&context->port, 0x0000, ECT_REG_TYPE, sizeof(type), &type,
                   EC_TIMEOUTSAFE);
}

const char *stateName(uint16 state)
{
    switch (state & 0x0F)
    {
    case EC_STATE_INIT:        return "INIT";
    case EC_STATE_PRE_OP:      return "PRE-OP";
    case EC_STATE_BOOT:        return "BOOT";
    case EC_STATE_SAFE_OP:     return "SAFE-OP";
    case EC_STATE_OPERATIONAL: return "OP";
    default:                   return "UNKNOWN";
    }
}

void printSlaves(const ecx_contextt &context)
{
    std::printf("Found %d slave(s):\n\n", context.slavecount);

    std::printf("%-4s %-24s %-8s %-8s %-12s %-12s %-12s %-12s %-10s %-10s\n",
                "Idx", "Name", "Config", "Alias", "Vendor", "Product", "Revision",
                "State", "Out(bits)", "In(bits)");

    for (int i = 1; i <= context.slavecount; ++i)
    {
        const ec_slavet &slave = context.slavelist[i];
        const char *name = slave.name[0] != '\0' ? slave.name : "-";

        std::printf("%-4d %-24s 0x%04X   0x%04X   0x%08X   0x%08X   0x%08X   %-12s %-10u %-10u\n",
                    i, name, slave.configadr, slave.aliasadr, slave.eep_man,
                    slave.eep_id, slave.eep_rev, stateName(slave.state),
                    static_cast<unsigned>(slave.Obits),
                    static_cast<unsigned>(slave.Ibits));
    }

    for (int i = 1; i <= context.slavecount; ++i)
    {
        const ec_slavet &slave = context.slavelist[i];
        if (slave.ALstatuscode != 0)
        {
            std::printf("Slave %d AL status 0x%04X: %s\n", i, slave.ALstatuscode,
                        ec_ALstatuscode2string(slave.ALstatuscode));
        }
    }
}

} // namespace

int main(int argc, char **argv)
{
    std::string ifname;
    bool testOnly = false;

    for (int i = 1; i < argc; ++i)
    {
        const std::string arg = argv[i];

        if (arg == "-i" || arg == "--interface")
        {
            if (i + 1 >= argc)
            {
                std::fprintf(stderr, "%s: missing value for %s\n", argv[0], argv[i]);
                return 2;
            }
            ifname = argv[++i];
        }
        else if (arg == "-t" || arg == "--test")
        {
            testOnly = true;
        }
        else if (arg == "-h" || arg == "--help")
        {
            printUsage(argv[0]);
            return 0;
        }
        else
        {
            std::fprintf(stderr, "%s: unknown argument '%s'\n", argv[0], argv[i]);
            printUsage(argv[0]);
            return 2;
        }
    }

    if (ifname.empty())
    {
        if (testOnly)
        {
            std::fprintf(stderr, "%s: -t requires an interface (-i <interface>)\n\n",
                         argv[0]);
            printUsage(argv[0]);
            return 2;
        }

        ifname = findFirstUsableInterface();
        if (ifname.empty())
        {
            std::fprintf(stderr, "%s: no usable EtherCAT interface found; "
                                 "use -t -i <interface> for details\n",
                         argv[0]);
            return 1;
        }
        std::printf("Selected interface '%s' (first usable)\n", ifname.c_str());
        std::fflush(stdout);
    }

    std::string probeError;
    const InterfaceProbe probe = probeInterface(ifname, probeError);

    if (testOnly)
    {
        printProbe(ifname, probe, probeError);
        return probe.usable() ? 0 : 1;
    }

    if (!probe.usable())
    {
        printProbe(ifname, probe, probeError);
        std::fflush(stdout);
        std::fprintf(stderr, "interface '%s' is not usable for EtherCAT\n",
                     ifname.c_str());
        return 1;
    }

    static ecx_contextt context = {};

    if (ecx_init(&context, ifname.c_str()) <= 0)
    {
        std::fprintf(stderr, "failed to open network interface '%s'\n", ifname.c_str());
        return 1;
    }

    // Wait for at least one slave to appear. Staying alive here keeps the
    // process (and its systemd unit) running instead of exiting and being
    // restarted. Only a detected slave triggers the full configuration pass.
    int slaveCount = 0;
    unsigned attempts = 0;

    while (slaveCount <= 0)
    {
        if (detectSlaveCount(&context) > 0)
        {
            slaveCount = ecx_config_init(&context);
        }

        if (slaveCount > 0)
        {
            break;
        }

        ++attempts;
        if (attempts == 1 || attempts % kBusLogEvery == 0)
        {
            std::fprintf(stderr,
                         "no EtherCAT slaves found on '%s'; retrying every %llds\n",
                         ifname.c_str(),
                         static_cast<long long>(kBusRetryInterval.count()));
        }
        std::this_thread::sleep_for(kBusRetryInterval);
    }

    ecx_readstate(&context);
    printSlaves(context);

    // TODO: continue with the master workflow once it is defined.
    ecx_close(&context);
    return 0;
}
