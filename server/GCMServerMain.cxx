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

#include "ECAdapter.hxx"
#include "cpu_utils.hxx"
#include "IniConfig.hxx"
#include "SystemInspection.hxx"
#include <sstream>
#include <algorithm>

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

bool hasEffectiveCapability(const int capability = CAP_NET_RAW)
{
    __user_cap_header_struct header{};
    __user_cap_data_struct data[2]{};

    header.version = _LINUX_CAPABILITY_VERSION_3;
    header.pid = 0;

    if (::syscall(SYS_capget, &header, data) != 0)
    {
        return false;
    }

    const auto word = static_cast<unsigned>(capability) / 32;
    const auto bit = static_cast<unsigned>(capability) % 32;
    return (data[word].effective & (1u << bit)) != 0;
}

bool isBeingTraced()
{
    std::ifstream status("/proc/self/status");
    std::string line;

    while (std::getline(status, line))
    {
        if (line.rfind("TracerPid:", 0) == 0)
        {
            return std::strtol(line.c_str() + 10, nullptr, 10) != 0;
        }

    }

    return false;
}

std::string findExecutable(const std::string_view name)
{
    const char *path = std::getenv("PATH");
    if (path == nullptr)
    {
        return {};
    }

    std::string_view remaining(path);
    while (!remaining.empty())
    {
        const auto separator = remaining.find(':');
        const auto directory = remaining.substr(0, separator);
        const std::string candidate =
            (directory.empty() ? std::string(".") : std::string(directory)) + "/" +
            std::string(name);

        if (::access(candidate.c_str(), X_OK) == 0)
        {
            return candidate;
        }

        if (separator == std::string_view::npos)
        {
            break;
        }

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
        {
            quoted += "'\\''";
        }
        else
        {
            quoted += c;
        }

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
    {
        return;
    }

    // The kernel ignores file capabilities for a process that is being
    // traced, so pkexec+setcap on the executable cannot help a debug session.
    if (isBeingTraced())
    {
        std::fprintf(stderr, "CAP_NET_RAW is unavailable because this process is being "
                             "traced by a debugger; file capabilities are ignored under "
                             "a tracer. Use Run instead of Debug, or run as root.\n");
        return;
    }

    if (std::getenv(CAPABILITY_RETRY_ENV) != nullptr)
    {
        std::fprintf(stderr, "CAP_NET_RAW is still unavailable after re-exec; "
                             "run as root or grant the capability manually\n");
        return;
    }

    char exePath[4096];
    const ssize_t length = ::readlink("/proc/self/exe", exePath, sizeof(exePath) - 1);
    if (length <= 0)
    {
        std::fprintf(stderr, "cannot resolve the executable path: %s\n", std::strerror(errno));
        return;
    }

    exePath[length] = '\0';

    const std::string setcap = findExecutable("setcap");
    if (setcap.empty())
    {
        std::fprintf(stderr, "setcap not found; run as root or grant "
                             "cap_net_raw,cap_net_admin manually\n");
        return;
    }

    const std::string command =
        "pkexec " + shellQuote(setcap) + " cap_net_raw,cap_net_admin+ep " + shellQuote(exePath);

    std::fprintf(stderr, "requesting CAP_NET_RAW and CAP_NET_ADMIN for '%s' via pkexec\n", exePath);
    if (std::system(command.c_str()) != 0)
    {
        std::fprintf(stderr, "failed to grant capabilities; "
                             "run as root or grant them manually\n");
        return;
    }

    ::setenv(CAPABILITY_RETRY_ENV, "1", 1);
    ::execv(exePath, argv);

    std::fprintf(stderr, "failed to re-exec '%s': %s\n", exePath, std::strerror(errno));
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
    std::printf("Usage: %s [-i <interface>] [options]\n"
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
#ifdef _WIN32
                "                          config/gcm4dr.windows.ini; required)\n"
#else
                 "                          /etc/dexrobot/gcm4dr.ini; required)\n"
#endif
                "  --list-interfaces       list physical Ethernet NICs for System setup\n"
                "  --inspect              read SII identity and CoE maps on -i (PRE_OP)\n"
                "  With no -i, [global] interfaces supplies a comma-separated NIC list.\n"
                "  -h, --help              show this help\n",
                program);
}

const char *yesNo(bool value)
{
    return value ? "yes" : "no";
}

void printProbe(const std::string &ifname, const InterfaceProbe &probe, const std::string &error)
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

} // namespace DexRobot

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

int runGcm(int argc, char **argv)
{
    std::string interface_name;
    bool testOnly = false;
    bool inspect = false;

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
        else if (arg == "--inspect")
        {
            inspect = true;
        }
        else if (arg == "--list-interfaces")
        {
            return listInspectionInterfaces();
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

    if (inspect)
    {
        if (interface_name.empty())
        {
            std::fprintf(stderr, "--inspect requires -i\n");
            return 2;
        }

        return inspectInterface(interface_name);
    }

    std::vector<std::string> interfaceNames;
    bool configuredInterfaces = false;
    if (!interface_name.empty())
    {
        interfaceNames.push_back(interface_name);
    }
    else if (!testOnly)
    {
        DexRobot::IniConfig ini;
        std::string error, configured;
#ifdef _WIN32
        const std::string path =
            ipcConfigPath.empty() ? "config/gcm4dr.windows.ini" : ipcConfigPath;
#else
        const std::string path = ipcConfigPath.empty() ? "/etc/dexrobot/gcm4dr.ini" : ipcConfigPath;
#endif
        if (ini.load(path, error) && ini.has("global", "interfaces"))
        {
            configuredInterfaces = true;
            ini.getString("global", "interfaces", configured, error);
            std::istringstream values(configured);
            std::string value;
            while (std::getline(values, value, ','))
            {
                const auto begin = value.find_first_not_of(" \t");
                if (begin == std::string::npos)
                {
                    continue;
                }

                value = value.substr(begin, value.find_last_not_of(" \t") - begin + 1);
                if (std::find(interfaceNames.begin(), interfaceNames.end(), value) ==
                    interfaceNames.end())
                {
                    interfaceNames.push_back(value);
                }

            }

        }

        if (interfaceNames.empty() && !configuredInterfaces)
        {
            ConnInterfaceContainer available;
            if (!available.empty())
            {
                interfaceNames.push_back(available.begin()->first);
            }

        }

    }

    if (interfaceNames.empty())
    {
        std::fprintf(stderr, "No interface selected; use -i or [global] interfaces\n");
        return 2;
    }

    if (testOnly)
    {
        std::string error;
        auto probe = ConnInterfaceContainer::testInterface(interfaceNames.front(), error);
        printProbe(interfaceNames.front(), probe, error);
        return probe.usable() ? 0 : 1;
    }

    std::vector<IConnAdapter::PTR> adapters;
    for (const auto &name : interfaceNames)
    {
        std::printf("Selected interface '%s'\n", name.c_str());
        auto item = ConnInterfaceContainer::tryCreateMaster(name, EtherCAT);
        if (!item)
        {
            return 1;
        }

        adapters.push_back(item);
    }

    std::signal(SIGINT, onStopSignal);
    std::signal(SIGTERM, onStopSignal);

    for (auto &item : adapters)
    {
        auto *ec = dynamic_cast<DexRobot::EC::ECAdapter *>(item.get());
        if (ec)
        {
            ec->setIpcConfigFile(ipcConfigPath);
            ec->watchStopFlag(&g_stopRequested);
        }

        if (!item->start())
        {
            for (auto &active : adapters)
            {
                active->close();
            }

            return g_stopRequested ? 0 : 1;
        }

        item->listen(true);
    }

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
            nextStatus = now + std::chrono::seconds(1);
        }

    }

    for (auto &item : adapters)
    {
        item->close();
    }

    return 0;
}

#ifdef _WIN32
namespace
{
SERVICE_STATUS_HANDLE serviceHandle = nullptr;
SERVICE_STATUS serviceStatus{};
std::vector<std::string> serviceArguments;

void reportService(DWORD state, DWORD error = NO_ERROR)
{
    serviceStatus.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    serviceStatus.dwCurrentState = state;
    serviceStatus.dwControlsAccepted =
        state == SERVICE_RUNNING ? SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN : 0;
    serviceStatus.dwWin32ExitCode = error;
    serviceStatus.dwServiceSpecificExitCode = error == ERROR_SERVICE_SPECIFIC_ERROR ? 1 : 0;
    serviceStatus.dwWaitHint = state == SERVICE_STOP_PENDING ? 30000 : 0;
    SetServiceStatus(serviceHandle, &serviceStatus);
}

DWORD WINAPI serviceControl(DWORD control, DWORD, void *, void *)
{
    if (control == SERVICE_CONTROL_STOP || control == SERVICE_CONTROL_SHUTDOWN)
    {
        g_stopRequested = 1;
        reportService(SERVICE_STOP_PENDING);
    }

    return NO_ERROR;
}

void WINAPI serviceMain(DWORD, char **)
{
    serviceHandle = RegisterServiceCtrlHandlerExA("GCM4DexRobot", serviceControl, nullptr);
    if (!serviceHandle)
    {
        return;
    }

    reportService(SERVICE_START_PENDING);
    // A service's initial directory is System32. The installer supplies a
    // writable, explicit directory before any logger or adapter is created.
    const char *directory = std::getenv("GCM4DR_SERVICE_DIRECTORY");
    if (!directory || !SetCurrentDirectoryA(directory))
    {
        reportService(SERVICE_STOPPED, ERROR_PATH_NOT_FOUND);
        return;
    }

    FILE *stream = nullptr;
    freopen_s(&stream, "service-stdout.log", "a", stdout);
    freopen_s(&stream, "service-stderr.log", "a", stderr);
    setvbuf(stdout, nullptr, _IONBF, 0);
    setvbuf(stderr, nullptr, _IONBF, 0);
    std::vector<char *> arguments;
    for (auto &argument : serviceArguments)
    {
        arguments.push_back(argument.data());
    }

    reportService(SERVICE_RUNNING);
    int result = 1;
    try
    {
        result = runGcm(static_cast<int>(arguments.size()), arguments.data());
    }
    catch (const std::exception &error)
    {
        std::fprintf(stderr, "Service failed: %s\n", error.what());
    }

    reportService(SERVICE_STOPPED, result == 0 ? NO_ERROR : ERROR_SERVICE_SPECIFIC_ERROR);
}

} // namespace

#endif

int main(int argc, char **argv)
{
#ifdef _WIN32
    if (argc > 1 && std::strcmp(argv[1], "--service") == 0)
    {
        serviceArguments.emplace_back(argv[0]);
        for (int i = 2; i < argc; ++i)
        {
            serviceArguments.emplace_back(argv[i]);
        }

        SERVICE_TABLE_ENTRYA table[] = {{const_cast<char *>("GCM4DexRobot"), serviceMain},
                                        {nullptr, nullptr}};
        if (!StartServiceCtrlDispatcherA(table))
        {
            std::fprintf(stderr, "Cannot connect to Service Control Manager: %lu\n",
                         GetLastError());
            return 1;
        }

        return 0;
    }

#endif
    return runGcm(argc, argv);
}
