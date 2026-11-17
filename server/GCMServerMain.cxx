/**
* This software is dual-licensed under GPLv3 and a commercial
* license. See the file LICENSE.md distributed with this software for
* full license information.
*
* Date: Oct 23rd, 2026
* Author: Zuo, Ruoyu
*
**/

#include "ECAdapter.hxx"
#include "cpu_utils.hxx"

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string_view>
#include <thread>

#if defined(__linux__)
#include <linux/capability.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace
{

#if defined(__linux__)

constexpr const char *CAPABILITY_RETRY_ENV = "GCM4DEXROBOT_CAPABILITY_RETRY";

bool hasEffectiveCapability(const int capability=CAP_NET_RAW)
{
    __user_cap_header_struct header{};
    __user_cap_data_struct data[2]{};

    header.version = _LINUX_CAPABILITY_VERSION_3;
    header.pid = 0;

    if (::syscall(SYS_capget, &header, data) != 0)
        return false;

    const auto word = static_cast<unsigned>(capability) / 32;
    const auto bit  = static_cast<unsigned>(capability) % 32;
    return (data[word].effective & (1u << bit)) != 0;
}

bool isBeingTraced()
{
    std::ifstream status("/proc/self/status");
    std::string line;

    while (std::getline(status, line))
    {
        if (line.rfind("TracerPid:", 0) == 0)
            return std::strtol(line.c_str() + 10, nullptr, 10) != 0;
    }

    return false;
}

std::string findExecutable(const std::string_view name)
{
    const char *path = std::getenv("PATH");
    if (path == nullptr)
        return {};

    std::string_view remaining(path);
    while (!remaining.empty())
    {
        const auto separator = remaining.find(':');
        const auto directory = remaining.substr(0, separator);
        const std::string candidate =
            (directory.empty() ? std::string(".") : std::string(directory)) + "/" +
            std::string(name);

        if (::access(candidate.c_str(), X_OK) == 0)
            return candidate;

        if (separator == std::string_view::npos)
            break;

        remaining.remove_prefix(separator + 1);
    }

    return {};
}

std::string shellQuote(const std::string_view value)
{
    std::string quoted("'");
    for (const char c : value)
    {
        if (c == '\'')
            quoted += "'\\''";
        else
            quoted += c;
    }
    quoted += "'";
    return quoted;
}

// setcap only changes the file; capabilities are applied by the kernel at
// exec() time. The current process therefore has to re-exec itself once the
// file has been updated. Rebuilds replace the executable and drop its file
// capabilities, so this is repeated whenever they are missing.
void ensureCapabilities(int /*argc*/, char **argv)
{
    if (::geteuid() == 0 || hasEffectiveCapability(CAP_NET_RAW))
        return;

    // The kernel ignores file capabilities for a process that is being
    // traced, so pkexec+setcap on the executable cannot help a debug session.
    if (isBeingTraced())
    {
        std::fprintf(stderr,
                     "CAP_NET_RAW is unavailable because this process is being "
                     "traced by a debugger; file capabilities are ignored under "
                     "a tracer. Use Run instead of Debug, or run as root.\n");
        return;
    }

    if (std::getenv(CAPABILITY_RETRY_ENV) != nullptr)
    {
        std::fprintf(stderr,
                     "CAP_NET_RAW is still unavailable after re-exec; "
                     "run as root or grant the capability manually\n");
        return;
    }

    char exePath[4096];
    const ssize_t length = ::readlink("/proc/self/exe", exePath, sizeof(exePath) - 1);
    if (length <= 0)
    {
        std::fprintf(stderr, "cannot resolve the executable path: %s\n",
                     std::strerror(errno));
        return;
    }
    exePath[length] = '\0';

    const std::string setcap = findExecutable("setcap");
    if (setcap.empty())
    {
        std::fprintf(stderr,
                     "setcap not found; run as root or grant "
                     "cap_net_raw,cap_net_admin manually\n");
        return;
    }

    const std::string command = "pkexec " + shellQuote(setcap) +
                                " cap_net_raw,cap_net_admin+ep " + shellQuote(exePath);

    std::fprintf(stderr,
                 "requesting CAP_NET_RAW and CAP_NET_ADMIN for '%s' via pkexec\n",
                 exePath);
    if (std::system(command.c_str()) != 0)
    {
        std::fprintf(stderr,
                     "failed to grant capabilities; "
                     "run as root or grant them manually\n");
        return;
    }

    ::setenv(CAPABILITY_RETRY_ENV, "1", 1);
    ::execv(exePath, argv);

    std::fprintf(stderr, "failed to re-exec '%s': %s\n", exePath,
                 std::strerror(errno));
}

#else

void ensureCapabilities(int /*argc*/, char ** /*argv*/)
{
}

#endif

} // namespace

namespace DexRobot
{

using namespace EC;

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
        "  --ipc-config <file>     IPC sizing file (default\n"
        "                          /etc/dexrobot/gcm4dr.ini)\n"
        "  -h, --help              show this help\n",
        program);
}

const char *yesNo(bool value)
{
    return value ? "yes" : "no";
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
        std::printf("  note:       link state and raw-socket access are not checked\n"
                    "                    on this platform; SOEM validates the adapter in\n"
                    "                    ecx_init(). Loopback/wireless detection is based on\n"
                    "                    names and English descriptions only.\n");
    }

    if (!error.empty())
    {
        std::printf("  reason: %s\n", error.c_str());
    }
    else if (!probe.usable())
    {
        std::printf("  reason: interface cannot carry EtherCAT frames\n");
    }
}

}

using namespace DexRobot;

namespace
{

// Set from a signal handler. Only a plain sig_atomic_t store is safe there;
// std::promise, SOEM teardown and logging are not async-signal-safe.
volatile std::sig_atomic_t g_stopRequested = 0;

void onStopSignal(int)
{
    g_stopRequested = 1;
}

} // namespace

int main(int argc, char **argv)
{
    IConnAdapter::PTR adapter = nullptr;

    std::string interface_name;
    bool testOnly = false;

    std::string ipcConfigPath;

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
            interface_name = argv[++i];
        }
        else if (arg == "-t" || arg == "--test")
        {
            testOnly = true;
        }
        else if (arg == "--ipc-config")
        {
            if (i + 1 >= argc)
            {
                std::fprintf(stderr, "%s: missing value for %s\n", argv[0], argv[i]);
                return 2;
            }
            ipcConfigPath = argv[++i];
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

    // Probing interfaces needs CAP_NET_RAW (and the running master also needs
    // CAP_NET_ADMIN for promiscuous mode), so make sure the executable has
    // them before the first testInterface() call.
    ensureCapabilities(argc, argv);

    if (interface_name.empty())
    {
        if (testOnly)
        {
            std::fprintf(stderr, "%s: -t requires an interface (-i <interface>)\n\n",
                         argv[0]);
            printUsage(argv[0]);
            return 2;
        }

        if (interface_name.empty())
        {
            ConnInterfaceContainer ifContainer;

            if (ifContainer.isEmpty())
            {
                std::fprintf(stderr, "%s: no usable EtherCAT interface found. Please provide a specific interface name "
                             "by using -t -i <interface> for more details to see if it's usable\n",
                             argv[0]);
                return 1;
            }

            for (const auto &kv: ifContainer)
            {
                adapter = ConnInterfaceContainer::tryCreateMaster(kv.first, EtherCAT);
                if (adapter == nullptr)
                    continue;

                interface_name = kv.first;
                break;
            }
        }

        std::printf("Selected interface '%s' (first usable)\n", interface_name.c_str());
        std::fflush(stdout);
    }

    std::string probeError;

    const auto probe = ConnInterfaceContainer::testInterface(interface_name, probeError);
    if (testOnly)
    {
        printProbe(interface_name, probe, probeError);
        return probe.usable() ? 0 : 1;
    }

    if (probe.usable() && adapter == nullptr)
    {
        adapter = ConnInterfaceContainer::tryCreateMaster(interface_name, EtherCAT);
    }

    if (!probe.usable() || adapter == nullptr)
    {
        printProbe(interface_name, probe, probeError);
        std::fflush(stdout);
        std::fprintf(stderr, "interface '%s' is not usable for EtherCAT\n",
                     interface_name.c_str());
        return 1;
    }

    std::signal(SIGINT, onStopSignal);
    std::signal(SIGTERM, onStopSignal);
    // SIGKILL cannot be caught or deferred: the kernel terminates the process
    // without running a handler, so there is no cleanup path for it.

    // start() blocks while it waits for slaves; let it poll the signal flag
    // so a signal also interrupts the scan. close() wakes it immediately via
    // the scan promise when it is called instead.
    if (auto *ec = dynamic_cast<DexRobot::EC::ECAdapter *>(adapter.get()); ec != nullptr)
    {
        ec->setIpcConfigFile(ipcConfigPath);
        ec->watchStopFlag(&g_stopRequested);
    }

    if (!adapter->start())
    {
        // Stopped by a signal: a clean shutdown, not a failure.
        return g_stopRequested != 0 ? 0 : 1;
    }

    adapter->listen(true);

    // Busy-wait instead of sleep_for(): sleeping parks the thread, and the
    // signal is only handled after the scheduler wakes it again. This loop
    // never yields, so a SIGINT/SIGTERM is observed on the next iteration.
    auto nextStatus = std::chrono::steady_clock::now();

    while (g_stopRequested == 0)
    {
        DexRobot::cpuRelax();

        const auto now = std::chrono::steady_clock::now();
        if (now >= nextStatus)
        {
            std::printf("Running......\n");
            std::fflush(stdout);
            nextStatus = now + std::chrono::seconds(2);
        }
    }

    adapter->close();
    return 0;
}
