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
#include "SecureRulesStore.hxx"
#include "GCMServerRWMem.hxx"
#include "IniConfig.hxx"
#include "InterfaceIdentity.hxx"
#include "cpu_utils.hxx"
#include "gcm_ipc.pb.h"

#include <fcntl.h>
#ifndef _WIN32
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __linux__
#include <pthread.h>
#endif
#endif

#include <cerrno>
#include <fstream>
#include <filesystem>
#include <system_error>
#include <utility>

#include <cstdlib>

// SOEM internal, but exported by the vendored version. It recreates the
// per-group mailbox queues and their mutexes without touching the NIC.
extern "C" void ecx_init_context(ecx_contextt *context);

namespace DexRobot::EC
{

namespace
{

#ifdef _WIN32
constexpr const char *DEFAULT_IPC_CONFIG_PATH = "config/gcm4dr.windows.ini";
constexpr const char *DEFAULT_DEVICE_CONFIG_PATH = "config/devices.ini";
#else
constexpr const char *DEFAULT_IPC_CONFIG_PATH = "/etc/dexrobot/gcm4dr.ini";
constexpr const char *DEFAULT_DEVICE_CONFIG_PATH = "/etc/dexrobot/devices.ini";
#endif

// SOEM's FoE hook runs synchronously on the transfer worker and has no user
// pointer. A thread-local owner keeps concurrent interfaces independent.
thread_local ECAdapter *g_foeAdapter = nullptr;

// Per-mailbox response budget for FoE. A flash write can take longer than a
// normal SDO; the client's overall wait is separate.
constexpr int FOE_MAILBOX_TIMEOUT_US = 1000000;

size_t boundedStrLen(const char *text, const size_t capacity)
{
    size_t length = 0;
    while (length < capacity && text[length] != '\0')
    {
        ++length;
    }

    return length;
}

void unmapFoe(void *map, size_t length)
{
#ifdef _WIN32
    (void)length;
    UnmapViewOfFile(map);
#else
    ::munmap(map, length);
#endif
}

bool isAllowedFoeSource(const uint8_t kind, const char *path)
{
#ifdef _WIN32
    return kind == GRCM_FOE_SOURCE_FILE && path && std::strlen(path) > 3 &&
           std::isalpha(static_cast<unsigned char>(path[0])) && path[1] == ':' &&
           (path[2] == '\\' || path[2] == '/');
#else
    if (path == nullptr || path[0] != '/')
    {
        return false;
    }

    if (kind == GRCM_FOE_SOURCE_MEMFD)
    {
        return std::strncmp(path, "/proc/", 6) == 0 && std::strstr(path, "/fd/") != nullptr;
    }

    if (kind == GRCM_FOE_SOURCE_FILE)
    {
        return std::strncmp(path, "/dev/shm/", 9) == 0;
    }

    return false;
#endif
}

bool startDebugEnabled()
{
    static const bool enabled = std::getenv("GCM4DR_DEBUG_START") != nullptr;
    return enabled;
}

void startDebug(const std::string &message)
{
    if (startDebugEnabled())
    {
        std::fprintf(stderr, "[start] %s\n", message.c_str());
    }
}

void reportFailure(const ErrorInfo &info)
{
    std::fprintf(stderr, "[start] FAILED: %s (code=%s, stage=%d, domain=%d)\n",
                 info.message.c_str(), toString(info.code), static_cast<int>(info.stage),
                 static_cast<int>(info.domain));
    if (!info.detail.empty())
    {
        std::fprintf(stderr, "[start]   detail: %s\n", info.detail.c_str());
    }

    if (!info.remedy.empty())
    {
        std::fprintf(stderr, "[start]   remedy: %s\n", info.remedy.c_str());
    }
}

// Prominent reminder for the mandatory configuration file. Written to stderr
// so it appears on the console and in the service log (journald).
void remindMissingConfig(const std::string &path, const bool defaultPath)
{
    std::fprintf(stderr,
                 "\n"
                 "**********************************************************************\n"
                 "* GCM4DexRobot cannot start: configuration file is missing.\n"
                 "*   missing: %s\n"
                 "*   fix:     install the file, or run with\n"
                 "*            --ipc-config <path-to-existing-file>\n",
                 path.c_str());

    if (defaultPath)
    {
        std::fprintf(stderr, "*   default example: %s.example\n", path.c_str());
    }

    std::fprintf(stderr, "**********************************************************************\n"
                         "\n");
    std::fflush(stderr);
}

// Resolves the config path (empty = default) and loads the INI file. The file
// is mandatory: a missing default or explicitly supplied file is an error.
bool loadConfigIni(const std::string &explicitPath, IniConfig &ini, std::string &error)
{
    const std::string path =
        explicitPath.empty() ? std::string(DEFAULT_IPC_CONFIG_PATH) : explicitPath;

    // The configuration file is mandatory: built-in defaults are not a
    // substitute for an installed /etc/dexrobot/gcm4dr.ini.
    std::ifstream probe(path);
    if (!probe)
    {
        error = "cannot open configuration file '" + path + "'";
        return false;
    }

    if (!ini.load(path, error))
    {
        error = "configuration file '" + path + "': " + error;
        return false;
    }

    return true;
}

const DeviceSlaveSpec *findManifestSpec(const DeviceManifest &manifest, const EcSlaveInfo &info,
                                        const bool strict)
{
    // Enabled groups are authoritative; disabled groups remain usable as
    // declarations so a connected but not-expected device type does not
    // turn into an identity failure.
    const auto findInGroups = [&](const bool enabled) -> const DeviceSlaveSpec *
    {
        for (const DeviceGroup &group : manifest.groups())
        {
            if (group.enabled != enabled)
            {
                continue;
            }

            for (const DeviceSlaveSpec &spec : group.slaves)
            {
                if (spec.vendorId == info.vendorId && spec.productId == info.productId)
                {
                    return &spec;
                }
            }
        }

        if (!strict)
        {
            for (const DeviceGroup &group : manifest.groups())
            {
                if (group.enabled != enabled)
                {
                    continue;
                }

                for (const DeviceSlaveSpec &spec : group.slaves)
                {
                    if (!spec.name.empty() && spec.name == info.name)
                    {
                        return &spec;
                    }
                }
            }
        }

        return nullptr;
    };

    if (const DeviceSlaveSpec *spec = findInGroups(true))
    {
        return spec;
    }

    return findInGroups(false);
}

bool slaveMatchesSpec(const EcSlaveInfo &info, const DeviceSlaveSpec &spec, const bool strict)
{
    if (spec.vendorId == info.vendorId && spec.productId == info.productId)
    {
        return true;
    }

    return !strict && !spec.name.empty() && spec.name == info.name;
}

// Greedily assigns present slaves to a group's declared slots and returns the
// number matched per slot. Used by both validation and group building so the
// completeness decision and the published membership cannot diverge.
std::vector<size_t> matchGroupSlaves(const DeviceGroup &group,
                                     const std::vector<EcSlaveInfo> &slaves, const bool strict)
{
    std::vector<size_t> matched(group.slaves.size(), 0);

    for (const EcSlaveInfo &info : slaves)
    {
        for (size_t i = 0; i < group.slaves.size(); ++i)
        {
            if (matched[i] >= group.slaves[i].count)
            {
                continue;
            }

            if (slaveMatchesSpec(info, group.slaves[i], strict))
            {
                ++matched[i];
                break;
            }
        }
    }

    return matched;
}

} // namespace

const char *stateName(uint16 state)
{
    switch (state & 0x0F)
    {
    case EC_STATE_INIT:
        return "INIT";
    case EC_STATE_PRE_OP:
        return "PRE-OP";
    case EC_STATE_BOOT:
        return "BOOT";
    case EC_STATE_SAFE_OP:
        return "SAFE-OP";
    case EC_STATE_OPERATIONAL:
        return "OP";
    default:
        return "UNKNOWN";
    }
}

std::string toHexStr(const uint16_t v)
{
    char buf[16];
    std::snprintf(buf, sizeof(buf), "0x%04X", static_cast<unsigned>(v));
    return buf;
}

std::string toHex32(const uint32_t v)
{
    char buf[16];
    std::snprintf(buf, sizeof(buf), "0x%08X", static_cast<unsigned>(v));
    return buf;
}

int detectSlaveCount(ecx_contextt *context)
{
    uint16 type = 0;
    return ecx_BRD(&context->port, 0x0000, ECT_REG_TYPE, sizeof(type), &type, EC_TIMEOUTSAFE);
}

ECAdapter::ECAdapter(const std::string &interface) : IConnAdapter(interface)
{
    // The bus is opened by start(), never by the constructor: an earlier
    // ecx_init() here left a second bound socket behind and made start()
    // initialize the same port twice.
}

ECAdapter::~ECAdapter()
{
    // Also covers paths that exit without an explicit close(): stop the PDO
    // thread and release the bus instead of destroying a joinable thread.
    close();
}

void ECAdapter::watchStopFlag(const volatile std::sig_atomic_t *flag) noexcept
{
    externalStopFlag = flag;
}

void ECAdapter::setIpcConfigFile(std::string path)
{
    ipcConfigPath = std::move(path);
}

bool ECAdapter::stopRequestedNow() const noexcept
{
    return stopRequested.load(std::memory_order_relaxed) ||
           (externalStopFlag != nullptr && *externalStopFlag != 0);
}

void ECAdapter::teardownGroups()
{
    // The PDO and SDO threads use the group segments; stop them first.
    stopListen();

    for (auto &group : groups)
    {
        stopGroupSdo(*group);

        if (registry != nullptr)
        {
            registry->remove(interfaceGroupName(interface_name, group->name));
        }

        if (group->rwMem != nullptr)
        {
            group->rwMem->close();
            group->rwMem.reset();
        }
    }

    groups.clear();
    preferredPrimaryGroup.clear();
    sdoCyclicActive.store(false, std::memory_order_relaxed);
    runtime.pdoHealthy.store(false, std::memory_order_relaxed);
}

void ECAdapter::teardownBus()
{
    teardownGroups();

    if (runtime.opened.exchange(false, std::memory_order_relaxed))
    {
        if (bus.ctx.slavecount > 0)
        {
            for (const EcSlaveInfo &info : slaves)
            {
                ec_slavet &sl = bus.ctx.slavelist[info.slave];
                if (sl.outputs != nullptr && sl.Obytes > 0)
                {
                    std::memset(sl.outputs, 0, sl.Obytes);
                }
            }

            bus.ctx.slavelist[0].state = EC_STATE_SAFE_OP;
            ecx_writestate(&bus.ctx, 0);
            for (int i = 0; i < 5; ++i)
            {
                ecx_send_processdata(&bus.ctx);
                ecx_receive_processdata(&bus.ctx, EC_TIMEOUTRET);
            }

            bus.ctx.slavelist[0].state = EC_STATE_INIT;
            ecx_writestate(&bus.ctx, 0);
            ecx_statecheck(&bus.ctx, 0, EC_STATE_INIT, EC_TIMEOUTSTATE);
        }

        // ecx_close() destroys the mailbox-queue mutexes, but they only
        // exist after ecx_init_context() ran. If the bus was opened and then
        // stopped before any scan initialized the queues, create them here
        // so ecx_close() does not destroy stale pointers from a previous
        // open/close cycle.
        if (!busQueuesInitialized)
        {
            ecx_init_context(&bus.ctx);
            busQueuesInitialized = true;
        }

        bus.ctx.FOEhook = nullptr;
        g_foeAdapter = nullptr;
        ecx_close(&bus.ctx);
#ifdef __linux__
        // The vendored Linux ecx_closenic() closes sockets but leaves these
        // mutexes initialized. Release them before resetting the context;
        // ecx_setupnic() creates them again on the next open.
        pthread_mutex_destroy(&bus.ctx.port.getindex_mutex);
        pthread_mutex_destroy(&bus.ctx.port.tx_mutex);
        pthread_mutex_destroy(&bus.ctx.port.rx_mutex);
#endif
        // ecx_init() only opens the NIC and initializes the mailbox pool;
        // ecx_config_init() resets only part of ecx_contextt. A cable loss
        // must not carry error rings, process-data indices or cached mapping
        // state into the next session. Match a freshly constructed adapter.
        std::memset(&bus.ctx, 0, sizeof(bus.ctx));
        std::memset(bus.ioMap, 0, sizeof(bus.ioMap));
        busQueuesInitialized = false;
    }

    runtime.pdoHealthy.store(false, std::memory_order_relaxed);
    runtime.lastWkc.store(0, std::memory_order_relaxed);
    sdoCyclicActive.store(false, std::memory_order_relaxed);
    bus.expectedWkc = 0;
    slaves.clear();
    // A closed bus starts a new discovery epoch. Report the declared SII
    // identities again when the same slaves are found after a power cycle.
    lastValidationSignature.clear();
}

bool ECAdapter::loadIpcConfig(std::string &error)
{
    ipcConfig = GCMServerRWMemConfig{};

    IniConfig ini;
    if (!loadConfigIni(ipcConfigPath, ini, error))
    {
        return false;
    }

    const std::string configPath =
        ipcConfigPath.empty() ? std::string(DEFAULT_IPC_CONFIG_PATH) : ipcConfigPath;
    const std::string nicSection = "interface:" + interface_name;

    // The configuration file is mandatory; parse [ipc]/[sdo] unconditionally.
    {
        const auto read = [&](const char *key, uint32_t &target)
        {
            const std::string name(key);
            const std::string section = ini.has(nicSection, name) ? nicSection : "ipc";
            return !ini.has(section, name) || ini.getUInt(section, name, target, error);
        };

        const bool ok = read("pdo_queue_depth", ipcConfig.pdoQueueDepth) &&
                        read("pdo_output_queue_depth", ipcConfig.pdoOutputQueueDepth) &&
                        read("sdo_queue_depth", ipcConfig.sdoQueueDepth) &&
                        read("sdo_response_queue_depth", ipcConfig.sdoResponseQueueDepth) &&
                        read("max_slaves", ipcConfig.maxSlaves) &&
                        read("pdo_input_bytes", ipcConfig.pdoInputBytes) &&
                        read("pdo_output_bytes", ipcConfig.pdoOutputBytes) &&
                        read("sdo_data_bytes", ipcConfig.sdoDataBytes) &&
                        read("pdo_layout_version", ipcConfig.pdoLayoutVersion) &&
                        read("sdo_layout_version", ipcConfig.sdoLayoutVersion) &&
                        read("slave_group_edition", ipcConfig.slaveGroupEdition);

        if (!ok)
        {
            error = "IPC config '" + configPath + "': " + error;
            return false;
        }

        // [sdo] controls how the PDO thread paces the SDO mailbox.
        const auto readSdo = [&](const char *key, uint32_t &target)
        {
            const std::string section = ini.has(nicSection, key) ? nicSection : "sdo";
            return !ini.has(section, key) || ini.getUInt(section, key, target, error);
        };

        uint32_t busCheckInterval = cfg.busCheckIntervalMs;
        if (ini.has(nicSection, "bus_check_interval_ms"))
        {
            if (!ini.getUInt(nicSection, "bus_check_interval_ms", busCheckInterval, error))
            {
                return false;
            }
        }
        else if (ini.has("global", "bus_check_interval_ms") &&
                 !ini.getUInt("global", "bus_check_interval_ms", busCheckInterval, error))
        {
            return false;
        }

        if (busCheckInterval < 100 || busCheckInterval > 60000)
        {
            error = "bus_check_interval_ms must be between 100 and 60000";
            return false;
        }

        cfg.busCheckIntervalMs = busCheckInterval;

        uint32_t cyclic = cfg.sdoCyclicMailbox ? 1u : 0u;
        uint32_t opsPerCycle = cfg.sdoMailboxOpsPerCycle;
        uint32_t guardUs = cfg.sdoMailboxGuardUs;
        uint32_t cyclicUs = cfg.sdoCyclicTimeoutUs;
        uint32_t blockingUs = cfg.sdoBlockingTimeoutUs;

        const bool sdoOk =
            readSdo("cyclic_mailbox", cyclic) && readSdo("mailbox_ops_per_cycle", opsPerCycle) &&
            readSdo("mailbox_guard_us", guardUs) && readSdo("cyclic_timeout_us", cyclicUs) &&
            readSdo("blocking_timeout_us", blockingUs);

        if (!sdoOk)
        {
            error = "IPC config '" + configPath + "': " + error;
            return false;
        }

        if (cyclic > 1 || opsPerCycle < 1 || opsPerCycle > 8 || guardUs > 5000 || cyclicUs < 1000 ||
            cyclicUs > 1000000 || blockingUs < 100 || blockingUs > 100000)
        {
            error = "IPC config '" + configPath + "': invalid [sdo] section";
            return false;
        }

        cfg.sdoCyclicMailbox = cyclic != 0;
        cfg.sdoMailboxOpsPerCycle = static_cast<uint16_t>(opsPerCycle);
        cfg.sdoMailboxGuardUs = guardUs;
        cfg.sdoCyclicTimeoutUs = cyclicUs;
        cfg.sdoBlockingTimeoutUs = blockingUs;
    }

    std::string validateError;
    if (!ipcConfig.validate(validateError))
    {
        error = "invalid IPC config: " + validateError;
        return false;
    }

    startDebug("IPC config: pdo=" + std::to_string(ipcConfig.pdoQueueDepth) +
               " pdoOut=" + std::to_string(ipcConfig.pdoOutputQueueDepth) +
               " sdo=" + std::to_string(ipcConfig.sdoQueueDepth) +
               " sdoResp=" + std::to_string(ipcConfig.sdoResponseQueueDepth) +
               " maxSlaves=" + std::to_string(ipcConfig.maxSlaves) +
               " pdoIn=" + std::to_string(ipcConfig.pdoInputBytes) +
               " pdoOutBytes=" + std::to_string(ipcConfig.pdoOutputBytes) +
               " sdoData=" + std::to_string(ipcConfig.sdoDataBytes));
    return true;
}

bool ECAdapter::buildGroups(std::string &error)
{
    groups.clear();

    if (slaves.empty())
    {
        error = "no scanned slaves connected";
        return false;
    }

    struct Candidate
    {
        std::string name;
        const DeviceGroup *group = nullptr;
    };

    std::vector<Candidate> candidates;

    if (deviceManifestAvailable)
    {
        for (const DeviceGroup &group : deviceManifest.groups())
        {
            if (group.enabled)
            {
                candidates.push_back({group.name, &group});
            }
        }

        if (candidates.empty())
        {
            error = "no enabled device group in the inventory";
            return false;
        }
    }
    else
    {
        candidates.push_back({"default", nullptr});
    }

    std::vector<std::unique_ptr<GroupRuntime>> built;

    for (const Candidate &candidate : candidates)
    {
        if (candidate.name.empty() || candidate.name.size() >= GRCM_MAX_GROUP_NAME)
        {
            error = "invalid device group name (must be 1.." +
                    std::to_string(GRCM_MAX_GROUP_NAME - 1) + " bytes)";
            return false;
        }

        // A strict_complete group is published only when all of its declared
        // slaves are present. Non-strict groups may start with a subset.
        if (candidate.group != nullptr && candidate.group->strictComplete)
        {
            const auto matched = matchGroupSlaves(*candidate.group, slaves, cfg.strictSlaveMode);
            size_t present = 0;
            for (const size_t count : matched)
            {
                present += count;
            }

            if (present < candidate.group->totalSlaves())
            {
                if (startDebugEnabled())
                {
                    startDebug("skipping incomplete strict group '" + candidate.name + "'");
                }

                continue;
            }
        }

        auto group = std::make_unique<GroupRuntime>();
        group->name = candidate.name;

        uint32_t inputOffset = 0;
        uint32_t outputOffset = 0;
        std::string identity;

        for (const EcSlaveInfo &info : slaves)
        {
            const ec_slavet &sl = bus.ctx.slavelist[info.slave];

            bool belongs = candidate.group == nullptr;
            if (candidate.group != nullptr)
            {
                for (const DeviceSlaveSpec &spec : candidate.group->slaves)
                {
                    if (slaveMatchesSpec(info, spec, cfg.strictSlaveMode))
                    {
                        belongs = true;
                        break;
                    }
                }
            }

            if (!belongs)
            {
                continue;
            }

            if (inputOffset + sl.Ibytes >
                    static_cast<uint32_t>(GCMServerRWMem::MAX_PDO_INPUT_BYTES) ||
                outputOffset + sl.Obytes >
                    static_cast<uint32_t>(GCMServerRWMem::MAX_PDO_OUTPUT_BYTES) ||
                group->members.size() >= GCMServerRWMem::MAX_SLAVES)
            {
                error =
                    "device group '" + group->name + "' exceeds the IPC payload or slave limits";
                return false;
            }

            GroupSlave member;
            member.slave = info.slave;
            member.inputOffset = static_cast<uint16_t>(inputOffset);
            member.outputOffset = static_cast<uint16_t>(outputOffset);
            group->members.push_back(member);

            identity += std::to_string(info.slave) + "/" + std::to_string(info.vendorId) + "/" +
                        std::to_string(info.productId) + "/" + std::to_string(sl.eep_rev) + "/" +
                        info.deviceType + "/" + std::to_string(info.esiVendorId) + "/" +
                        std::to_string(info.esiProductId) + "/" + std::to_string(info.esiRevision) +
                        "/" + (info.identityMapped ? "1" : "0") + "/" + info.declarationSource +
                        ";";

            inputOffset += sl.Ibytes;
            outputOffset += sl.Obytes;
        }

        if (group->members.empty())
        {
            continue;
        }

        group->identitySignature = std::move(identity);
        group->inputBytes = static_cast<uint16_t>(inputOffset);
        group->outputBytes = static_cast<uint16_t>(outputOffset);

        // Keep at least one byte allocated so publishPdo() always receives a
        // valid pointer even when the group has no inputs or no outputs.
        group->inputImage.assign(group->inputBytes > 0 ? group->inputBytes : 1, uint8_t{0});
        group->outputImage.assign(group->outputBytes > 0 ? group->outputBytes : 1, uint8_t{0});
        group->proposedOutputImage.assign(group->outputBytes > 0 ? group->outputBytes : 1,
                                          uint8_t{0});
        built.push_back(std::move(group));
    }

    if (built.empty())
    {
        error = "no enabled device group has connected slaves";
        return false;
    }

    // Keep the legacy fixed key on the same group across live updates when it
    // is still present; otherwise the first present enabled group gets it.
    std::string primaryName = preferredPrimaryGroup;
    const bool preferredPresent =
        !primaryName.empty() && std::any_of(built.begin(), built.end(),
                                            [&](const std::unique_ptr<GroupRuntime> &group)
                                            {
                                                return group->name == primaryName;
                                            });

    if (!preferredPresent)
    {
        primaryName = built.front()->name;
    }

    std::vector<uint32_t> usedKeys;

    for (auto &group : built)
    {
        group->primary = group->name == primaryName;
        group->key = interfaceGroupKey(interface_name, group->name);

        if (std::find(usedKeys.begin(), usedKeys.end(), group->key) != usedKeys.end())
        {
            error = "duplicate IPC key for device group '" + group->name + "'";
            return false;
        }

        usedKeys.push_back(group->key);
    }

    preferredPrimaryGroup = primaryName;
    groups = std::move(built);
    return true;
}

bool ECAdapter::createGroupIpc(GroupRuntime &group, std::string &error)
{
    if (!prepareSecureRules(group, error))
    {
        return false;
    }

    GCMServerRWMemConfig config = ipcConfig;
    config.maxSlaves = static_cast<uint32_t>(group.members.size());
    config.pdoInputBytes = std::max<uint32_t>(1, group.inputBytes);
    config.pdoOutputBytes = std::max<uint32_t>(1, group.outputBytes);

    std::string configError;
    if (!config.validate(configError))
    {
        error = "device group '" + group.name + "': " + configError;
        return false;
    }

    group.rwMem = std::make_unique<GCMServerRWMem>(static_cast<key_t>(group.key), config);

    if (!group.rwMem->open(true))
    {
        group.rwMem.reset();
        error = "cannot create the IPC segment for device group '" + group.name + "' (key 0x" +
                toHex32(group.key) + ")";
        return false;
    }

    group.rwMem->setRulesVersion(group.rulesVersion);
    std::vector<GCMServerRWMem::SlaveLayout> layout;
    layout.reserve(group.members.size());

    for (const GroupSlave &member : group.members)
    {
        const ec_slavet &sl = bus.ctx.slavelist[member.slave];

        GCMServerRWMem::SlaveLayout entry;
        entry.slave = member.slave;
        entry.vendorId = sl.eep_man;
        entry.productId = sl.eep_id;
        entry.revision = sl.eep_rev;
        entry.inputOffset = member.inputOffset;
        entry.inputLength = static_cast<uint16_t>(sl.Ibytes);
        entry.outputOffset = member.outputOffset;
        entry.outputLength = static_cast<uint16_t>(sl.Obytes);
        layout.push_back(entry);
    }

    if (!group.rwMem->publishLayout(layout))
    {
        error = "cannot publish the slave layout for device group '" + group.name + "'";
        group.rwMem->close();
        group.rwMem.reset();
        return false;
    }

    const GCMServerRWMem::LayoutDescription description = group.rwMem->describe();

    dexrobot::ipc::SegmentDescriptor descriptor;
    descriptor.set_layout_version(description.layoutVersion);
    descriptor.set_abi_version(description.abiVersion);
    descriptor.set_data_layout_version(description.layoutVersion);
    descriptor.set_key(description.key);
    descriptor.set_segment_size(description.segmentSize);
    descriptor.set_group_name(group.name);
    descriptor.set_interface_name(interface_name);
    descriptor.set_device_inventory_path(deviceInventoryPath);
    descriptor.set_foe_supported(description.foeSupported);
    descriptor.set_foe_max_image_bytes(description.foeMaxImageBytes);

    auto *configOut = descriptor.mutable_config();
    configOut->set_pdo_queue_depth(description.config.pdoQueueDepth);
    configOut->set_pdo_output_queue_depth(description.config.pdoOutputQueueDepth);
    configOut->set_sdo_queue_depth(description.config.sdoQueueDepth);
    configOut->set_sdo_response_queue_depth(description.config.sdoResponseQueueDepth);
    configOut->set_max_slaves(description.config.maxSlaves);
    configOut->set_pdo_input_bytes(description.config.pdoInputBytes);
    configOut->set_pdo_output_bytes(description.config.pdoOutputBytes);
    configOut->set_sdo_data_bytes(description.config.sdoDataBytes);
    configOut->set_pdo_layout_version(description.config.pdoLayoutVersion);
    configOut->set_sdo_layout_version(description.config.sdoLayoutVersion);
    configOut->set_slave_group_edition(description.config.slaveGroupEdition);

    descriptor.set_pdo_slot_stride(description.pdoSlotStride);
    descriptor.set_pdo_output_slot_stride(description.pdoOutputSlotStride);
    descriptor.set_sdo_slot_stride(description.sdoSlotStride);
    descriptor.set_sdo_response_slot_stride(description.sdoResponseSlotStride);
    descriptor.set_pdo_frames_offset(description.pdoFramesOffset);
    descriptor.set_pdo_output_offset(description.pdoOutputOffset);
    descriptor.set_sdo_requests_offset(description.sdoRequestsOffset);
    descriptor.set_sdo_responses_offset(description.sdoResponsesOffset);
    descriptor.set_pdo_output_depth(description.config.pdoOutputQueueDepth);

    for (const GCMServerRWMem::SlaveLayout &slave : layout)
    {
        auto *entry = descriptor.add_slaves();
        entry->set_slave(slave.slave);
        entry->set_input_offset(slave.inputOffset);
        entry->set_input_length(slave.inputLength);
        entry->set_output_offset(slave.outputOffset);
        entry->set_output_length(slave.outputLength);
        entry->set_vendor_id(slave.vendorId);
        entry->set_product_id(slave.productId);
        entry->set_revision(slave.revision);

        const auto infoIt = std::find_if(slaves.begin(), slaves.end(),
                                         [&](const EcSlaveInfo &info)
                                         {
                                             return info.slave == slave.slave;
                                         });

        if (infoIt != slaves.end())
        {
            entry->set_device_type(infoIt->deviceType);
            entry->set_esi_vendor_id(infoIt->esiVendorId);
            entry->set_esi_product_id(infoIt->esiProductId);
            entry->set_esi_revision(infoIt->esiRevision);
            entry->set_identity_mapped(infoIt->identityMapped);
            entry->set_declared_source(infoIt->declarationSource);
        }
    }

    std::string payload;
    if (!descriptor.SerializeToString(&payload) ||
        !group.rwMem->publishDescriptor(payload.data(), payload.size()))
    {
        error = "cannot publish the descriptor for device group '" + group.name + "'";
        group.rwMem->close();
        group.rwMem.reset();
        return false;
    }

    group.publishWarned = false;
    startDebug("device group '" + group.name + "' segment key=" + toHex32(group.key) + " slaves=" +
               std::to_string(group.members.size()) + " I=" + std::to_string(group.inputBytes) +
               " O=" + std::to_string(group.outputBytes));
    return true;
}

void ECAdapter::collectScannedSlaves(const int slaveCount)
{
    slaves.clear();

    for (int s = 1; s <= slaveCount; ++s)
    {
        const ec_slavet &sl = bus.ctx.slavelist[s];

        EcSlaveInfo info;
        info.slave = static_cast<uint8_t>(s);
        info.name = sl.name;
        info.vendorId = sl.eep_man;
        info.productId = sl.eep_id;
        info.inBytes = static_cast<uint16_t>(sl.Ibytes);
        info.outBytes = static_cast<uint16_t>(sl.Obytes);
        info.op = false;

        bus.ctx.slavelist[s].group = 0;
        slaves.push_back(std::move(info));
    }
}

bool ECAdapter::configureBusToOp(std::string &error)
{
    int cyclicSlaves = 0;
    if (cfg.sdoCyclicMailbox)
    {
        for (int s = 1; s <= bus.ctx.slavecount; ++s)
        {
            const ec_slavet &sl = bus.ctx.slavelist[s];
            if (sl.mbx_l >= EC_MBX_MINSIZE &&
                ecx_slavembxcyclic(&bus.ctx, static_cast<uint16_t>(s)) > 0)
            {
                ++cyclicSlaves;
            }
        }
    }

    sdoCyclicActive.store(cyclicSlaves > 0, std::memory_order_relaxed);
    startDebug("cyclic mailbox slaves=" + std::to_string(cyclicSlaves) +
               " opsPerCycle=" + std::to_string(cfg.sdoMailboxOpsPerCycle) +
               " guardUs=" + std::to_string(cfg.sdoMailboxGuardUs) +
               " cyclicTimeoutUs=" + std::to_string(cfg.sdoCyclicTimeoutUs));

    if (cfg.dcSync)
    {
        ecx_configdc(&bus.ctx);

        const uint32_t cycleNs = static_cast<uint32_t>(cfg.cycleUs) * 1000u;

        for (const EcSlaveInfo &info : slaves)
        {
            constexpr int32_t SYNC_SHIFT_NS = 200000;
            const ec_slavet &sl = bus.ctx.slavelist[info.slave];
            if (!sl.hasdc)
            {
                continue;
            }

            ecx_dcsync0(&bus.ctx, info.slave, TRUE, cycleNs, SYNC_SHIFT_NS);
        }
    }

    ErrorInfo stateError;
    if (!requestState(EC_STATE_SAFE_OP, ConnectStage::SafeOp, &stateError))
    {
        error = stateError.message;
        if (!stateError.detail.empty())
        {
            error += ": " + stateError.detail;
        }

        return false;
    }

    startDebug("SAFE_OP reached");

    ecx_send_processdata(&bus.ctx);
    ecx_receive_processdata(&bus.ctx, EC_TIMEOUTRET);

    constexpr int OP_MAX_ATTEMPTS = 200;
    bool allOp = false;

    for (int i = 0; i < OP_MAX_ATTEMPTS; ++i)
    {
        bus.ctx.slavelist[0].state = EC_STATE_OPERATIONAL;
        ecx_writestate(&bus.ctx, 0);

        ecx_send_processdata(&bus.ctx);
        const int wkc = ecx_receive_processdata(&bus.ctx, EC_TIMEOUTRET);
        runtime.lastWkc.store(static_cast<uint16_t>(wkc < 0 ? 0 : wkc), std::memory_order_relaxed);

        ecx_readstate(&bus.ctx);

        allOp = true;
        for (int s = 1; s <= bus.ctx.slavecount; ++s)
        {
            allOp = allOp && ((bus.ctx.slavelist[s].state & 0x0F) == EC_STATE_OPERATIONAL);
        }

        for (EcSlaveInfo &info : slaves)
        {
            info.op = ((bus.ctx.slavelist[info.slave].state & 0x0F) == EC_STATE_OPERATIONAL);
        }

        if (allOp)
        {
            break;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    if (!allOp)
    {
        error = "not all slaves reached OPERATIONAL";
        return false;
    }

    return true;
}

bool ECAdapter::activateGroups(std::string &error)
{
    for (auto &group : groups)
    {
        const auto description = group->rwMem->describe();
        if (registry == nullptr ||
            !registry->publish(interfaceGroupName(interface_name, group->name), group->key,
                               group->rwMem->segmentSize(), description.layoutVersion))
        {
            error = "cannot publish device group '" + group->name + "' to the registry";
            return false;
        }
    }

    for (auto &group : groups)
    {
        try
        {
            startGroupSdo(*group);
        }
        catch (const std::system_error &e)
        {
            error =
                "cannot start the SDO worker for device group '" + group->name + "': " + e.what();
            return false;
        }
    }

    return true;
}

bool ECAdapter::initializeGroups(std::string &error)
{
    // ecx_config_map_group() populates each slave's Ibytes/Obytes and the
    // process-image pointers; group membership must be built afterwards.
    const int mapSize = ecx_config_map_group(&bus.ctx, bus.ioMap, 0);
    if (mapSize <= 0 || mapSize > static_cast<int>(sizeof(bus.ioMap)))
    {
        error = "ecx_config_map_group failed (size=" + std::to_string(mapSize) + ")";
        return false;
    }

    bus.expectedWkc =
        static_cast<uint16_t>(bus.ctx.grouplist[0].outputsWKC * 2 + bus.ctx.grouplist[0].inputsWKC);
    startDebug("config_map ok, expectedWkc=" + std::to_string(bus.expectedWkc));

    if (!buildGroups(error))
    {
        return false;
    }

    startDebug("device groups: " + std::to_string(groups.size()));

    for (auto &group : groups)
    {
        if (!createGroupIpc(*group, error))
        {
            return false;
        }
    }

    if (!configureBusToOp(error))
    {
        return false;
    }

    if (!activateGroups(error))
    {
        return false;
    }

    startDebug("device groups active: " + std::to_string(groups.size()));
    return true;
}

bool ECAdapter::liveUpdateGroups(std::string &error)
{
    // Pause process data; the existing segments and SDO workers stay around
    // until we know which groups can be reused.
    stopListen();

    std::vector<std::unique_ptr<GroupRuntime>> oldGroups = std::move(groups);
    for (auto &group : oldGroups)
    {
        stopGroupSdo(*group);
    }

    slaves.clear();

    if (detectSlaveCount(&bus.ctx) <= 0)
    {
        error = "no slaves after topology change";
        return false;
    }

    const int slaveCount = ecx_config_init(&bus.ctx);
    busQueuesInitialized = true; // ecx_init_context() ran inside it
    if (slaveCount <= 0)
    {
        error = "ecx_config_init failed after topology change";
        return false;
    }

    collectScannedSlaves(slaveCount);
    if (slaves.empty())
    {
        error = "no scanned slaves after topology change";
        return false;
    }

    if (!deviceValidation(bus))
    {
        error = deviceValidationError.empty() ? "device validation failed after topology change"
                                              : deviceValidationError;
        return false;
    }

    // ScanResult::Incomplete is acceptable here: build the present groups.

    const int mapSize = ecx_config_map_group(&bus.ctx, bus.ioMap, 0);
    if (mapSize <= 0 || mapSize > static_cast<int>(sizeof(bus.ioMap)))
    {
        error =
            "ecx_config_map_group failed after topology change (size=" + std::to_string(mapSize) +
            ")";
        return false;
    }

    bus.expectedWkc =
        static_cast<uint16_t>(bus.ctx.grouplist[0].outputsWKC * 2 + bus.ctx.grouplist[0].inputsWKC);

    if (!buildGroups(error))
    {
        return false;
    }

    std::vector<bool> reused(groups.size(), false);

    // Phase 1: reuse identical segments and close every old segment that
    // cannot be reused. Closing happens before any new segment is created so
    // a group whose key moves (for example a new primary taking the legacy
    // fixed key) does not collide with the old owner.
    for (size_t i = 0; i < groups.size(); ++i)
    {
        GroupRuntime &fresh = *groups[i];

        auto oldIt = std::find_if(oldGroups.begin(), oldGroups.end(),
                                  [&](const std::unique_ptr<GroupRuntime> &old)
                                  {
                                      return old != nullptr && old->name == fresh.name;
                                  });

        if (oldIt == oldGroups.end())
        {
            continue;
        }

        GroupRuntime &old = **oldIt;

        const bool identical =
            old.key == fresh.key && old.inputBytes == fresh.inputBytes &&
            old.outputBytes == fresh.outputBytes &&
            old.identitySignature == fresh.identitySignature &&
            old.members.size() == fresh.members.size() &&
            std::equal(old.members.begin(), old.members.end(), fresh.members.begin(),
                       [](const GroupSlave &a, const GroupSlave &b)
                       {
                           return a.slave == b.slave && a.inputOffset == b.inputOffset &&
                                  a.outputOffset == b.outputOffset;
                       });

        if (identical && old.rwMem != nullptr)
        {
            // The segment, descriptor and client cursors stay valid.
            if (!prepareSecureRules(fresh, error))
            {
                return false;
            }

            fresh.rulesVersion = old.rulesVersion + 1;
            fresh.rwMem = std::move(old.rwMem);
            fresh.rwMem->setRulesVersion(fresh.rulesVersion);
            fresh.inputImage = std::move(old.inputImage);
            fresh.outputImage = std::move(old.outputImage);
            fresh.publishWarned = old.publishWarned;
            reused[i] = true;
        }
        else
        {
            if (registry != nullptr)
            {
                registry->remove(interfaceGroupName(interface_name, old.name));
            }

            if (old.rwMem != nullptr)
            {
                old.rwMem->close();
                old.rwMem.reset();
            }
        }

        oldGroups.erase(oldIt);
    }

    // Groups whose names disappeared in the new topology.
    for (auto &old : oldGroups)
    {
        if (registry != nullptr)
        {
            registry->remove(interfaceGroupName(interface_name, old->name));
        }

        if (old->rwMem != nullptr)
        {
            old->rwMem->close();
            old->rwMem.reset();
        }
    }

    oldGroups.clear();

    // Phase 2: create the segments that could not be reused.
    for (size_t i = 0; i < groups.size(); ++i)
    {
        if (!reused[i] && !createGroupIpc(*groups[i], error))
        {
            return false;
        }
    }

    if (!configureBusToOp(error))
    {
        return false;
    }

    for (size_t i = 0; i < groups.size(); ++i)
    {
        GroupRuntime &group = *groups[i];

        if (!reused[i])
        {
            const auto description = group.rwMem->describe();
            if (registry == nullptr ||
                !registry->publish(interfaceGroupName(interface_name, group.name), group.key,
                                   group.rwMem->segmentSize(), description.layoutVersion))
            {
                error = "cannot publish device group '" + group.name + "' to the registry";
                return false;
            }
        }

        try
        {
            startGroupSdo(group);
        }
        catch (const std::system_error &e)
        {
            error =
                "cannot start the SDO worker for device group '" + group.name + "': " + e.what();
            return false;
        }
    }

    if (listenEnabled.load(std::memory_order_relaxed))
    {
        startListen();
    }

    startDebug("live topology update: " + std::to_string(groups.size()) + " group(s) active");
    return true;
}

bool ECAdapter::loadDeviceValidationConfig(std::string &error)
{
    // Safe default: without an explicit strict_slave_mode=0, identity
    // validation is required. A missing gcm4dr.ini therefore still demands a
    // loadable devices.ini.
    cfg.strictSlaveMode = true;
    deviceManifest = DeviceManifest{};
    deviceManifestAvailable = false;

    IniConfig ini;
    if (!loadConfigIni(ipcConfigPath, ini, error))
    {
        return false;
    }

    const std::string nicSection = "interface:" + interface_name;
    uint32_t strictSlave = 1;
    const std::string strictSection =
        ini.has(nicSection, "strict_slave_mode") ? nicSection : "global";
    if (ini.has(strictSection, "strict_slave_mode") &&
        !ini.getUInt(strictSection, "strict_slave_mode", strictSlave, error))
    {
        return false;
    }

    if (strictSlave > 1)
    {
        error = "strict_slave_mode in [" + strictSection + "] must be 0 or 1";
        return false;
    }

    cfg.strictSlaveMode = strictSlave != 0;

    startDebug(std::string("device validation: strict_slave_mode=") +
               (cfg.strictSlaveMode ? "1" : "0"));

    const bool manifestConfigured = ini.has("global", "device_config");

    std::string manifestPath = DEFAULT_DEVICE_CONFIG_PATH;
    if (manifestConfigured && !ini.getString("global", "device_config", manifestPath, error))
    {
        return false;
    }

    deviceInventoryPath = std::filesystem::absolute(manifestPath).string();
    if (manifestPath.empty())
    {
        // ESI XML loading is disabled: without the manifest, strict identity
        // validation cannot work at all.
        if (cfg.strictSlaveMode)
        {
            error = "[global] strict_slave_mode=1 requires device_config";
            return false;
        }

        return true;
    }

#ifdef _WIN32
    // Retain existing working-directory paths, but support launching from
    // elsewhere when the inventory is beside the explicitly selected INI.
    const std::filesystem::path inventory(manifestPath);
    if (inventory.is_relative() && !std::filesystem::exists(inventory))
    {
        const std::filesystem::path configFile(ipcConfigPath.empty() ? DEFAULT_IPC_CONFIG_PATH
                                                                     : ipcConfigPath);
        auto candidate = configFile.parent_path() / inventory;
        if (!std::filesystem::exists(candidate) && inventory.parent_path() == "config")
        {
            candidate = configFile.parent_path() / inventory.filename();
        }

        if (std::filesystem::exists(candidate))
        {
            manifestPath = std::filesystem::absolute(candidate).string();
        }
    }

#endif
    std::string loadError;
    if (!deviceManifest.load(manifestPath, loadError))
    {
        if (cfg.strictSlaveMode)
        {
            error = loadError;
            return false;
        }

        if (manifestConfigured)
        {
            std::fprintf(stderr,
                         "warning: device manifest '%s': %s; declarations "
                         "and completeness are not checked\n",
                         manifestPath.c_str(), loadError.c_str());
        }
        else
        {
            startDebug("device manifest '" + manifestPath + "' not loaded: " + loadError);
        }

        return true;
    }

    deviceInventoryPath = std::filesystem::absolute(manifestPath).string();
    deviceManifestAvailable = true;

    size_t enabledGroups = 0;
    for (const DeviceGroup &group : deviceManifest.groups())
    {
        if (group.enabled)
        {
            ++enabledGroups;
        }

        startDebug("device manifest '" + group.name +
                   "': " + (group.enabled ? "enabled" : "disabled") +
                   ", strict_complete=" + (group.strictComplete ? "true" : "false") + ", expects " +
                   std::to_string(group.totalSlaves()) + " slave(s)");
    }

    if (cfg.strictSlaveMode && enabledGroups == 0)
    {
        error = "[global] strict_slave_mode=1 but no device group is enabled "
                "in '" +
                manifestPath + "'";
        return false;
    }

    startDebug("device manifest: " + std::to_string(deviceManifest.groups().size()) +
               " group(s), " + std::to_string(enabledGroups) + " enabled from '" + manifestPath +
               "'");
    return true;
}

bool ECAdapter::cyclicMailboxActive() const noexcept
{
    return sdoCyclicActive.load(std::memory_order_relaxed);
}

void ECAdapter::serviceSdoMailbox(const std::chrono::steady_clock::time_point cycleEnd)
{
    // Called by the PDO thread with the bus locked, immediately after
    // ecx_receive_processdata(), so the mailbox-status bytes in the process
    // image are current. This is SOEM's cyclic mailbox transport: it moves
    // the SDO request/response (and any unsolicited CoE traffic) in bounded
    // steps instead of letting SDO threads issue datagrams of their own.
    if (!cyclicMailboxActive())
    {
        return;
    }

    const auto guard = std::chrono::microseconds(cfg.sdoMailboxGuardUs);

    for (uint16_t op = 0; op < cfg.sdoMailboxOpsPerCycle; ++op)
    {
        // A late PDO exchange must not starve an already waiting SDO.
        // Guarantee one bounded handler call, then respect the normal guard.
        if (std::chrono::steady_clock::now() + guard >= cycleEnd &&
            (op != 0 || mailboxRequests.load(std::memory_order_relaxed) == 0))
        {
            mailboxServiceSkipped.fetch_add(1, std::memory_order_relaxed);
            break;
        }

        mailboxServiceCalls.fetch_add(1, std::memory_order_relaxed);
        ecx_mbxhandler(&bus.ctx, 0, 1);
    }
}

bool ECAdapter::prepareSecureRules(GroupRuntime &group, std::string &error)
{
    std::lock_guard<std::mutex> keysLock(securedKeysMutex_);
    group.groupRules.clear();
    std::vector<std::pair<std::string, bool>> identities;
    for (auto &member : group.members)
    {
        auto &sl = bus.ctx.slavelist[member.slave];
        member.outputMap.clear();
        auto read = [&](uint16_t index, uint8_t sub, void *out, int bytes)
        {
            int size = bytes;
            return ecx_SDOread(&bus.ctx, member.slave, index, sub, FALSE, &size, out,
                               EC_TIMEOUTRXM) > 0 &&
                   size == bytes;
        };

        uint8_t assigned = 0;
        bool mapOk = read(0x1c12, 0, &assigned, 1);
        size_t bits = 0;
        for (unsigned i = 1; mapOk && i <= assigned; ++i)
        {
            uint16_t pdo = 0;
            uint8_t count = 0;
            mapOk = read(0x1c12, static_cast<uint8_t>(i), &pdo, 2);
            pdo = etohs(pdo);
            if (mapOk)
            {
                mapOk = read(pdo, 0, &count, 1);
            }

            for (unsigned j = 1; mapOk && j <= count; ++j)
            {
                uint32_t entry = 0;
                mapOk = read(pdo, static_cast<uint8_t>(j), &entry, 4);
                entry = etohl(entry);
                const unsigned width = entry & 255;
                const unsigned index = entry >> 16;
                if (!mapOk || bits % 8 || width % 8 || !width || !index)
                {
                    mapOk = false;
                    break;
                }

                char address[7];
                std::snprintf(address, sizeof(address), "0x%04x", index);
                member.outputMap.push_back(
                    {address, static_cast<uint8_t>((entry >> 8) & 255), bits / 8, width, false});
                bits += width;
                if (bits > static_cast<size_t>(sl.Obytes) * 8)
                {
                    mapOk = false;
                    break;
                }
            }
        }

        if (!mapOk || bits != static_cast<size_t>(sl.Obytes) * 8)
        {
            member.outputMap.clear();
        }

        const auto key = PdoOutputLimits::deviceKey(sl.eep_man, sl.eep_id, sl.eep_rev);
        bool declared = false;
        for (const auto &g : deviceManifest.groups())
        {
            if (g.enabled && g.name == group.name)
            {
                for (const auto &spec : g.slaves)
                {
                    declared |= spec.vendorId == sl.eep_man && spec.productId == sl.eep_id &&
                                spec.revision == sl.eep_rev;
                }
            }
        }
        identities.emplace_back(key, declared);
    }

    std::vector<PdoOutputLimits::Field> groupWire;
    for (const auto &member : group.members)
    {
        const auto &sl = bus.ctx.slavelist[member.slave];
        const auto key = PdoOutputLimits::deviceKey(sl.eep_man, sl.eep_id, sl.eep_rev);
        for (auto field : member.outputMap)
        {
            field.slave = member.slave;
            field.deviceKey = key;
            field.offset += member.outputOffset;
            groupWire.push_back(std::move(field));
        }
    }

    std::set<std::string> loaded;
    for (size_t n = 0; n < group.members.size(); ++n)
    {
        auto &member = group.members[n];
        const auto &sl = bus.ctx.slavelist[member.slave];
        const auto &key = identities[n].first;
        if (!loaded.insert(key).second)
        {
            continue;
        }

        PdoOutputLimits compiled;
        bool found = false;
        google::protobuf::Struct snapshot;
        if (!loadSecureRules(std::filesystem::path(deviceInventoryPath).parent_path() /
                                 "secure-rules",
                             key, member.outputMap, sl.Obytes, identities[n].second, compiled,
                             found, error, &snapshot, &groupWire, member.slave))
        {
            return false;
        }

        if (!found)
        {
            if (securedDeviceKeys_.count(key))
            {
                error = "Previously secured identity has no rule file on reconnect: " + key;
                return false;
            }
            continue;
        }

        securedDeviceKeys_.insert(key);
        const bool groupWide = snapshot.fields().count("group_outputs") != 0;
        if (!groupWide)
        {
            const auto sameIdentityCount =
                std::count_if(group.members.begin(), group.members.end(),
                              [&](const GroupSlave &same)
                              {
                                  const auto &other = bus.ctx.slavelist[same.slave];
                                  return PdoOutputLimits::deviceKey(other.eep_man, other.eep_id,
                                                                    other.eep_rev) == key;
                              });
            if (sameIdentityCount > 1)
            {
                error = "group_outputs is required when one device identity occupies multiple "
                        "slave positions";
                return false;
            }
        }
        if (groupWide)
        {
            group.groupRules.push_back(std::move(compiled));
        }
        else
        {
            member.limits = std::move(compiled);
            member.hasRules = true;
        }
        for (auto &same : group.members)
        {
            const auto &other = bus.ctx.slavelist[same.slave];
            if (PdoOutputLimits::deviceKey(other.eep_man, other.eep_id, other.eep_rev) == key)
            {
                same.hasRules = true;
            }
        }
    }

    std::vector<uint8_t> current(group.outputBytes, 0);
    for (const auto &member : group.members)
    {
        const auto &sl = bus.ctx.slavelist[member.slave];
        if (sl.Obytes && (!sl.outputs || member.outputOffset + sl.Obytes > current.size()))
        {
            error = "Current group output image is incomplete";
            return false;
        }
        if (sl.Obytes)
        {
            std::memcpy(current.data() + member.outputOffset, sl.outputs, sl.Obytes);
        }
        if (member.hasRules && !member.limits.ruleNames().empty() &&
            !member.limits.accepts(current.data() + member.outputOffset, sl.Obytes))
        {
            error =
                "Current outputs violate secure rules for slave " + std::to_string(member.slave);
            return false;
        }
    }
    for (const auto &rules : group.groupRules)
    {
        if (!rules.accepts(current.data(), current.size()))
        {
            error = "Current group outputs violate a group-wide secure rule";
            return false;
        }
    }
    return true;
}

void ECAdapter::reloadSecureRules(GroupRuntime &group, uint16_t slave, uint64_t sequence)
{
    const auto requested = std::find_if(group.members.begin(), group.members.end(),
                                        [slave](const GroupSlave &m)
                                        {
                                            return m.slave == slave;
                                        });
    std::string error;
    bool ok = requested != group.members.end();
    if (!ok)
    {
        error = "Slave does not belong to this group";
    }

    struct Replacement
    {
        GroupSlave *member;
        PdoOutputLimits limits;
        bool hasRules;
    };

    std::vector<Replacement> replacements;
    std::vector<PdoOutputLimits> groupRules;
    std::set<std::string> newSecured;
    std::vector<PdoOutputLimits::Field> groupWire;
    for (const auto &member : group.members)
    {
        const auto &sl = bus.ctx.slavelist[member.slave];
        const auto key = PdoOutputLimits::deviceKey(sl.eep_man, sl.eep_id, sl.eep_rev);
        for (auto field : member.outputMap)
        {
            field.slave = member.slave;
            field.deviceKey = key;
            field.offset += member.outputOffset;
            groupWire.push_back(std::move(field));
        }
    }

    const auto &requestedSlave = bus.ctx.slavelist[slave];
    const auto requestedKey = PdoOutputLimits::deviceKey(
        requestedSlave.eep_man, requestedSlave.eep_id, requestedSlave.eep_rev);
    bool requestedFound = false;
    std::set<std::string> loaded;
    for (auto &member : group.members)
    {
        if (!ok)
        {
            break;
        }
        const auto &sl = bus.ctx.slavelist[member.slave];
        const auto key = PdoOutputLimits::deviceKey(sl.eep_man, sl.eep_id, sl.eep_rev);
        if (!loaded.insert(key).second)
        {
            continue;
        }

        bool declared = false;
        for (const auto &g : deviceManifest.groups())
        {
            if (g.enabled && g.name == group.name)
            {
                for (const auto &spec : g.slaves)
                {
                    declared |= spec.vendorId == sl.eep_man && spec.productId == sl.eep_id &&
                                spec.revision == sl.eep_rev;
                }
            }
        }
        PdoOutputLimits compiled;
        bool found = false;
        google::protobuf::Struct snapshot;
        ok = loadSecureRules(std::filesystem::path(deviceInventoryPath).parent_path() /
                                 "secure-rules",
                             key, member.outputMap, sl.Obytes, declared, compiled, found, error,
                             &snapshot, &groupWire, member.slave);
        if (!ok)
        {
            break;
        }
        if (key == requestedKey)
        {
            requestedFound = found;
        }
        if (!found)
        {
            std::lock_guard<std::mutex> keysLock(securedKeysMutex_);
            if (securedDeviceKeys_.count(key))
            {
                ok = false;
                error = "No matching rule file; use an explicit empty output_limits array to "
                        "disable rules";
                break;
            }
            for (auto &same : group.members)
            {
                const auto &other = bus.ctx.slavelist[same.slave];
                if (PdoOutputLimits::deviceKey(other.eep_man, other.eep_id, other.eep_rev) == key)
                {
                    replacements.push_back({&same, {}, false});
                }
            }
            continue;
        }

        const bool groupWide = snapshot.fields().count("group_outputs") != 0;
        if (!groupWide)
        {
            const auto sameIdentityCount =
                std::count_if(group.members.begin(), group.members.end(),
                              [&](const GroupSlave &same)
                              {
                                  const auto &other = bus.ctx.slavelist[same.slave];
                                  return PdoOutputLimits::deviceKey(other.eep_man, other.eep_id,
                                                                    other.eep_rev) == key;
                              });
            if (sameIdentityCount > 1)
            {
                ok = false;
                error = "group_outputs is required when one device identity occupies multiple "
                        "slave positions";
                break;
            }
        }
        newSecured.insert(key);
        if (groupWide)
        {
            groupRules.push_back(std::move(compiled));
        }
        for (auto &same : group.members)
        {
            const auto &other = bus.ctx.slavelist[same.slave];
            if (PdoOutputLimits::deviceKey(other.eep_man, other.eep_id, other.eep_rev) == key)
            {
                replacements.push_back({&same, groupWide ? PdoOutputLimits{} : compiled, true});
            }
        }
    }

    if (ok && !requestedFound)
    {
        ok = false;
        error = "No matching rule file; use an explicit empty output_limits array to disable rules";
    }
    if (ok)
    {
        std::lock_guard<BusMutex> lock(bus.mtx);
        std::vector<uint8_t> current(group.outputBytes, 0);
        for (const auto &member : group.members)
        {
            const auto &sl = bus.ctx.slavelist[member.slave];
            if (sl.Obytes && (!sl.outputs || member.outputOffset + sl.Obytes > current.size()))
            {
                ok = false;
                break;
            }
            if (sl.Obytes)
            {
                std::memcpy(current.data() + member.outputOffset, sl.outputs, sl.Obytes);
            }
        }
        for (const auto &replacement : replacements)
        {
            const auto &sl = bus.ctx.slavelist[replacement.member->slave];
            if (replacement.hasRules && !replacement.limits.ruleNames().empty() &&
                !replacement.limits.accepts(current.data() + replacement.member->outputOffset,
                                            sl.Obytes))
            {
                ok = false;
                break;
            }
        }
        for (const auto &rules : groupRules)
        {
            if (!rules.accepts(current.data(), current.size()))
            {
                ok = false;
                break;
            }
        }
        if (ok)
        {
            for (auto &replacement : replacements)
            {
                std::swap(replacement.member->limits, replacement.limits);
                replacement.member->hasRules = replacement.hasRules;
            }
            group.groupRules.swap(groupRules);
            ++group.rulesVersion;
        }
    }
    if (!ok && error.empty())
    {
        error = "Current group outputs violate replacement rules; all active rules retained";
    }
    if (ok)
    {
        std::lock_guard<std::mutex> keysLock(securedKeysMutex_);
        securedDeviceKeys_.insert(newSecured.begin(), newSecured.end());
    }

    const std::string detail = ok ? "Group rules activated at cycle boundary for " +
                                        std::to_string(replacements.size()) + " slave(s)"
                                  : error;
    group.rwMem->completeRulesReload(sequence, ok, detail, group.rulesVersion);
    startDebug(std::string("Secure rules ") + (ok ? "applied: " : "reload rejected: ") + detail);
}

void ECAdapter::applyPdoOutputs(GroupRuntime &group)
{
    auto *rw = group.rwMem.get();
    if (!rw || !rw->isOpen())
    {
        return;
    }

    GCMServerRWMem::PdoOutputFrame frame;
    for (int applied = 0; applied < 64 && rw->readPdoOutput(frame); ++applied)
    {
        grcm_pdo_write_result result{1, 0, UINT32_MAX, 0, group.rulesVersion};
        bool selected = false;
        bool valid = true;
        uint64_t knownMask = 0;
        if (group.outputBytes)
        {
            std::memset(group.proposedOutputImage.data(), 0, group.outputBytes);
        }

        for (const auto &member : group.members)
        {
            if (member.slave <= 64)
            {
                knownMask |= uint64_t{1} << (member.slave - 1);
            }
            const auto &sl = bus.ctx.slavelist[member.slave];
            if (sl.Obytes && sl.outputs &&
                static_cast<size_t>(member.outputOffset) + sl.Obytes <= group.outputBytes)
            {
                std::memcpy(group.proposedOutputImage.data() + member.outputOffset, sl.outputs,
                            sl.Obytes);
            }
            else if (sl.Obytes)
            {
                valid = false;
            }

            const bool included =
                !frame.slaveMask ||
                (member.slave <= 64 && (frame.slaveMask & (uint64_t{1} << (member.slave - 1))));
            if (!included)
            {
                continue;
            }
            if (sl.Obytes)
            {
                selected = true;
                if (member.outputOffset + sl.Obytes > frame.outputLength || !frame.outputs)
                {
                    valid = false;
                    result.slave = member.slave;
                }
                else
                {
                    std::memcpy(group.proposedOutputImage.data() + member.outputOffset,
                                frame.outputs + member.outputOffset, sl.Obytes);
                }
            }
        }

        if (!selected || (frame.slaveMask & ~knownMask))
        {
            valid = false;
        }

        if (valid)
        {
            for (const auto &member : group.members)
            {
                const auto &sl = bus.ctx.slavelist[member.slave];
                if (member.hasRules && !member.limits.ruleNames().empty() &&
                    !member.limits.accepts(group.proposedOutputImage.data() + member.outputOffset,
                                           sl.Obytes, &result.rule))
                {
                    result.status = 2;
                    result.slave = member.slave;
                    valid = false;
                    break;
                }
            }
        }
        if (valid)
        {
            for (const auto &rules : group.groupRules)
            {
                uint16_t failedSlave = 0;
                if (!rules.accepts(group.proposedOutputImage.data(), group.outputBytes,
                                   &result.rule, &failedSlave))
                {
                    result.status = 2;
                    result.slave = failedSlave;
                    valid = false;
                    break;
                }
            }
        }

        if (valid)
        {
            for (const auto &member : group.members)
            {
                const bool included =
                    !frame.slaveMask ||
                    (member.slave <= 64 && (frame.slaveMask & (uint64_t{1} << (member.slave - 1))));
                if (!included)
                {
                    continue;
                }
                const auto &sl = bus.ctx.slavelist[member.slave];
                if (sl.outputs && sl.Obytes)
                {
                    std::memcpy(sl.outputs, group.proposedOutputImage.data() + member.outputOffset,
                                sl.Obytes);
                }
            }
            result.status = 1;
        }
        else
        {
            result.status = 2;
        }

        if (result.status == 2)
        {
            result.output_length = std::min<uint16_t>(group.outputBytes, GRCM_MAX_PDO_OUTPUT_BYTES);
            std::memcpy(result.outputs, group.proposedOutputImage.data(), result.output_length);
        }
        rw->completePdoOutput(frame.sequence + 1, result);
    }
}

void ECAdapter::publishGroupPdo(GroupRuntime &group, const int wkc, const int64_t timestampUs)
{
    GCMServerRWMem *rw = group.rwMem.get();
    if (rw == nullptr || !rw->isOpen())
    {
        return;
    }

    for (const GroupSlave &member : group.members)
    {
        const ec_slavet &sl = bus.ctx.slavelist[member.slave];

        if (sl.inputs != nullptr && sl.Ibytes > 0 &&
            static_cast<size_t>(member.inputOffset) + sl.Ibytes <= group.inputImage.size())
        {
            std::memcpy(group.inputImage.data() + member.inputOffset, sl.inputs, sl.Ibytes);
        }

        if (sl.outputs != nullptr && sl.Obytes > 0 &&
            static_cast<size_t>(member.outputOffset) + sl.Obytes <= group.outputImage.size())
        {
            std::memcpy(group.outputImage.data() + member.outputOffset, sl.outputs, sl.Obytes);
        }
    }

    if (!rw->publishPdo(timestampUs, wkc < 0 ? 0u : static_cast<uint32_t>(wkc),
                        group.inputImage.data(), group.inputBytes, group.outputImage.data(),
                        group.outputBytes) &&
        !group.publishWarned)
    {
        group.publishWarned = true;
        std::fprintf(stderr,
                     "PDO frame not published for device group '%s': "
                     "I=%u O=%u\n",
                     group.name.c_str(), static_cast<unsigned>(group.inputBytes),
                     static_cast<unsigned>(group.outputBytes));
    }
}

void ECAdapter::startGroupSdo(GroupRuntime &group)
{
    if (group.sdoRunning.exchange(true, std::memory_order_relaxed))
    {
        return;
    }

    if (group.sdoThread.joinable())
    {
        group.sdoThread.join();
    }

    try
    {
        group.sdoThread = std::thread(
            [this, &group]
            {
                sdoProc(group);
            });
    }
    catch (...)
    {
        group.sdoRunning.store(false, std::memory_order_relaxed);
        throw;
    }
}

void ECAdapter::stopGroupSdo(GroupRuntime &group)
{
    group.sdoRunning.store(false, std::memory_order_relaxed);

    if (group.sdoThread.joinable())
    {
        group.sdoThread.join();
    }
}

void ECAdapter::sdoProc(GroupRuntime &group)
{
    while (group.sdoRunning.load(std::memory_order_relaxed))
    {
        bool handled = false;

        GCMServerRWMem *rw = group.rwMem.get();
        if (rw != nullptr && rw->isOpen())
        {
            uint16_t rulesSlave = 0;
            uint64_t rulesSequence = 0;
            if (rw->takeRulesReload(rulesSlave, rulesSequence))
            {
                reloadSecureRules(group, rulesSlave, rulesSequence);
                continue;
            }

            // FoE first: it can run for seconds and is serialized globally.
            GCMServerRWMem::FoeRequest foeRequest;
            uint64_t foeSequence = 0;
            if (rw->peekFoe(foeRequest, foeSequence))
            {
                (void)processFoeRequest(group, foeRequest, foeSequence);
                continue;
            }

            GCMServerRWMem::SdoRequest request;
            uint64_t sequence = 0;

            if (rw->peekSdo(request, sequence))
            {
                GCMServerRWMem::SdoResponse response;
                response.requestSequence = sequence;
                response.slave = request.slave;
                response.index = request.index;
                response.subindex = request.subindex;
                response.read = request.read;

                int32_t status = -1;
                int32_t native = 0;

                const bool member = std::any_of(group.members.begin(), group.members.end(),
                                                [&](const GroupSlave &entry)
                                                {
                                                    return entry.slave == request.slave;
                                                });

                const ec_slavet *slave = nullptr;
                if (member && request.slave >= 1 && request.slave <= bus.ctx.slavecount)
                {
                    slave = &bus.ctx.slavelist[request.slave];
                }

                if (slave == nullptr ||
                    (!request.read && ((request.index >= 0x1600 && request.index <= 0x17ff) ||
                                       request.index == 0x1c12)) ||
                    request.dataLength > GCMServerRWMem::MAX_SDO_DATA_BYTES ||
                    slave->mbx_l < EC_MBX_MINSIZE)
                {
                    native = -EINVAL;
                }
                else
                {
                    // With the cyclic mailbox transport the PDO thread owns
                    // the bus and feeds this call through ecx_mbxhandler();
                    // the SDO thread only waits on the mailbox queue.
                    const bool cyclic = cyclicMailboxActive() &&
                                        slave->mbxhandlerstate == ECT_MBXH_CYCLIC &&
                                        runtime.running.load(std::memory_order_relaxed);

                    const auto timeoutUs = static_cast<int>(cyclic ? cfg.sdoCyclicTimeoutUs
                                                                   : cfg.sdoBlockingTimeoutUs);

                    const auto serviceBefore = mailboxServiceCalls.load();
                    const auto skippedBefore = mailboxServiceSkipped.load();
                    const auto t0 = std::chrono::steady_clock::now();

                    const auto transfer = [&]() -> int32_t
                    {
                        if (request.read != 0)
                        {
                            int size = static_cast<int>(GCMServerRWMem::MAX_SDO_DATA_BYTES);
                            const int32_t rc = ecx_SDOread(
                                &bus.ctx, request.slave, request.index, request.subindex,
                                request.completeAccess != 0, &size, response.data, timeoutUs);
                            if (rc > 0)
                            {
                                status = 1;
                                response.dataLength = static_cast<uint16_t>(std::min(
                                    size, static_cast<int>(GCMServerRWMem::MAX_SDO_DATA_BYTES)));
                            }

                            return rc;
                        }

                        const int32_t rc =
                            ecx_SDOwrite(&bus.ctx, request.slave, request.index, request.subindex,
                                         request.completeAccess != 0, request.dataLength,
                                         request.data, timeoutUs);
                        status = rc > 0 ? 1 : -1;
                        return rc;
                    };

                    if (cyclic)
                    {
                        mailboxRequests.fetch_add(1, std::memory_order_relaxed);
                        native = transfer();
                        mailboxRequests.fetch_sub(1, std::memory_order_relaxed);
                    }
                    else
                    {
                        std::lock_guard<BusMutex> lock(bus.mtx);
                        native = transfer();
                    }

                    startDebug(std::string("SDO ") + (request.read ? "read" : "write") +
                               " group='" + group.name + "'" + " seq=" + std::to_string(sequence) +
                               (cyclic ? " cyclic" : " blocking") +
                               " object=" + std::to_string(request.index) + ":" +
                               std::to_string(request.subindex) + " mailboxCalls=" +
                               std::to_string(mailboxServiceCalls.load() - serviceBefore) +
                               " mailboxSkipped=" +
                               std::to_string(mailboxServiceSkipped.load() - skippedBefore) +
                               " native=" + std::to_string(native) + " elapsedUs=" +
                               std::to_string(std::chrono::duration_cast<std::chrono::microseconds>(
                                                  std::chrono::steady_clock::now() - t0)
                                                  .count()));
                }

                response.status = status;
                response.nativeCode = native;
                response.timestampUs = std::chrono::duration_cast<std::chrono::microseconds>(
                                           std::chrono::steady_clock::now().time_since_epoch())
                                           .count();

                rw->publishSdoResponse(response);
                rw->completeSdo(sequence, status, native);
                handled = true;
            }
        }

        if (!handled)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
}

int ECAdapter::foeHookTrampoline(const uint16_t slave, const int packetnumber, const int datasize)
{
    ECAdapter *self = g_foeAdapter;
    return self != nullptr ? self->onFoeProgress(slave, packetnumber, datasize) : 0;
}

int ECAdapter::onFoeProgress(const uint16_t slave, const int packetnumber, const int datasize)
{
    (void)packetnumber;

    GCMServerRWMem *rw = activeFoe.rw;
    if (rw == nullptr || activeFoe.totalBytes == 0 || slave != activeFoe.slave)
    {
        return 0;
    }

    // SOEM passes the remaining byte count for a write ACK.
    const uint64_t remaining = datasize > 0 ? static_cast<uint64_t>(datasize) : 0;
    uint64_t sent =
        activeFoe.totalBytes > remaining ? activeFoe.totalBytes - remaining : activeFoe.totalBytes;
    if (sent > activeFoe.totalBytes)
    {
        sent = activeFoe.totalBytes;
    }

    const uint32_t percent = static_cast<uint32_t>((sent * 100) / activeFoe.totalBytes);
    if (percent <= activeFoe.percent)
    {
        return 0;
    }

    activeFoe.percent = percent;
    (void)rw->publishFoeProgress(activeFoe.sequence, percent, sent);
    return 0;
}

bool ECAdapter::processFoeRequest(GroupRuntime &group, const grcm_foe_request &request,
                                  const uint64_t sequence)
{
    GCMServerRWMem *rw = group.rwMem.get();
    if (rw == nullptr)
    {
        return false;
    }

    const auto fail = [&](const int32_t native, const std::string &detail)
    {
        (void)rw->completeFoe(sequence, GRCM_FOE_STATE_FAILED, -1, native, detail);
        std::fprintf(stderr, "FoE failed for group '%s' slave %u: %s (native=%d)\n",
                     group.name.c_str(), static_cast<unsigned>(request.slave), detail.c_str(),
                     native);
        return false;
    };

    const bool member = std::any_of(group.members.begin(), group.members.end(),
                                    [&](const GroupSlave &entry)
                                    {
                                        return entry.slave == request.slave;
                                    });

    if (!member)
    {
        return fail(-EINVAL, "slave " + std::to_string(request.slave) +
                                 " is not a member of group '" + group.name + "'");
    }

    if (request.slave == 0 || request.slave > bus.ctx.slavecount)
    {
        return fail(-EINVAL, "invalid slave index");
    }

    ec_slavet &sl = bus.ctx.slavelist[request.slave];
    if (sl.mbx_l < EC_MBX_MINSIZE)
    {
        return fail(-ENOTSUP, "slave has no usable mailbox");
    }

    const size_t pathLength = boundedStrLen(request.source_path, sizeof(request.source_path));
    if (pathLength == sizeof(request.source_path))
    {
        return fail(-EINVAL, "FoE source path is not NUL-terminated");
    }

    const std::string sourcePath(request.source_path, pathLength);
    if (!isAllowedFoeSource(request.source_kind, sourcePath.c_str()))
    {
        return fail(-EACCES, "FoE source path is not allowed");
    }

    if (!runtime.running.load(std::memory_order_relaxed))
    {
        return fail(-ENOTCONN, "process data is not running");
    }

    // A blocking FoE would hold the bus mutex across many mailbox exchanges
    // and stall PDO. Require the cyclic mailbox transport, which keeps the
    // PDO thread in control of the bus.
    if (!cyclicMailboxActive() || sl.mbxhandlerstate != ECT_MBXH_CYCLIC)
    {
        return fail(-ENOTSUP, "FoE requires the cyclic mailbox transport "
                              "(check [sdo] cyclic_mailbox)");
    }

#ifdef _WIN32
    HANDLE file = CreateFileA(sourcePath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                              OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE)
    {
        return fail(-EACCES, "cannot open FoE source");
    }

    BY_HANDLE_FILE_INFORMATION info{};
    LARGE_INTEGER size{};
    if (!GetFileInformationByHandle(file, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) ||
        !GetFileSizeEx(file, &size) ||
        request.data_offset + request.data_length < request.data_offset ||
        request.data_offset + request.data_length > static_cast<uint64_t>(size.QuadPart))
    {
        CloseHandle(file);
        return fail(-EINVAL, "invalid FoE source or range");
    }

    SYSTEM_INFO systemInfo{};
    GetSystemInfo(&systemInfo);
    const uint64_t aligned = request.data_offset / systemInfo.dwAllocationGranularity *
                             systemInfo.dwAllocationGranularity;
    const size_t delta = static_cast<size_t>(request.data_offset - aligned);
    const size_t mapLength = static_cast<size_t>(request.data_length) + delta;
    HANDLE mapping = CreateFileMappingA(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
    void *map = mapping ? MapViewOfFile(mapping, FILE_MAP_READ, DWORD(aligned >> 32),
                                        DWORD(aligned), mapLength)
                        : nullptr;
    if (mapping)
    {
        CloseHandle(mapping);
    }

    CloseHandle(file);
    if (!map)
    {
        return fail(-ENOMEM, "cannot map FoE source");
    }

    const void *data = static_cast<const uint8_t *>(map) + delta;
#else
    int flags = O_RDONLY | O_CLOEXEC;
    if (request.source_kind == GRCM_FOE_SOURCE_FILE)
    {
        flags |= O_NOFOLLOW;
    }

    const int fd = ::open(sourcePath.c_str(), flags);
    if (fd < 0)
    {
        const int err = errno;
        return fail(-err, "cannot open FoE source '" + sourcePath + "': " + std::strerror(err));
    }

    struct stat status
    {
    };

    if (::fstat(fd, &status) != 0)
    {
        const int err = errno;
        ::close(fd);
        return fail(-err, "cannot stat FoE source");
    }

    if (!S_ISREG(status.st_mode))
    {
        ::close(fd);
        return fail(-EINVAL, "FoE source is not a regular file");
    }

    const uint64_t end = request.data_offset + request.data_length;
    if (end < request.data_offset || end > static_cast<uint64_t>(status.st_size))
    {
        ::close(fd);
        return fail(-EINVAL, "FoE source is smaller than the requested range");
    }

    const long pageSize = ::sysconf(_SC_PAGESIZE);
    if (pageSize <= 0)
    {
        ::close(fd);
        return fail(-EINVAL, "cannot determine the system page size");
    }

    const uint64_t page = static_cast<uint64_t>(pageSize);
    const uint64_t aligned = (request.data_offset / page) * page;
    const size_t delta = static_cast<size_t>(request.data_offset - aligned);
    const size_t mapLength = static_cast<size_t>(request.data_length) + delta;

    void *map = ::mmap(nullptr, mapLength, PROT_READ, MAP_PRIVATE, fd, static_cast<off_t>(aligned));
    ::close(fd);
    if (map == MAP_FAILED)
    {
        const int err = errno;
        return fail(-err, "cannot map FoE source");
    }

    const void *data = static_cast<const uint8_t *>(map) + delta;

#endif
    const size_t nameLength = boundedStrLen(request.filename, sizeof(request.filename));
    if (nameLength == sizeof(request.filename))
    {
        unmapFoe(map, mapLength);
        return fail(-EINVAL, "FoE filename is not NUL-terminated");
    }

    std::string filename(request.filename, nameLength);
    if (filename.empty())
    {
        filename = GRCM_FOE_DEFAULT_FILENAME;
    }

    std::unique_lock<std::mutex> foeLock(foeMtx);

    if (!group.sdoRunning.load(std::memory_order_relaxed) || stopRequestedNow())
    {
        unmapFoe(map, mapLength);
        return fail(-ECANCELED, "FoE cancelled before it started");
    }

    activeFoe.rw = rw;
    activeFoe.sequence = sequence;
    activeFoe.totalBytes = request.data_length;
    activeFoe.slave = request.slave;
    activeFoe.percent = 0;

    (void)rw->publishFoeProgress(sequence, 0, 0);

    g_foeAdapter = this;
    const int rc = ecx_FOEwrite(&bus.ctx, request.slave, const_cast<char *>(filename.c_str()),
                                request.password, static_cast<int>(request.data_length),
                                const_cast<void *>(data), FOE_MAILBOX_TIMEOUT_US);

    activeFoe = FoeTransfer{};
    unmapFoe(map, mapLength);

    if (rc > 0)
    {
        (void)rw->completeFoe(sequence, GRCM_FOE_STATE_DONE, 1, rc, "ok");
        startDebug("FoE group='" + group.name + "' slave=" + std::to_string(request.slave) +
                   " bytes=" + std::to_string(request.data_length) + " ok");
        return true;
    }

    return fail(rc, "ecx_FOEwrite failed (result " + std::to_string(rc) + ")");
}

AdapterType ECAdapter::type()
{
    return EtherCAT;
}

bool ECAdapter::deviceValidation(const Bus &bus)
{
    deviceValidationWaiting = false;
    deviceValidationIncomplete = false;
    deviceValidationCode = ErrorCode::ERR_DEV_TYPE_MISMATCH;
    deviceValidationDomain = FaultDomain::Device;
    deviceValidationError.clear();
    deviceValidationRemedy.clear();

    // The scan loop retries every ~100 ms while waiting for a complete
    // device. Only report identity results when the connected set changes.
    std::string signature;
    for (const EcSlaveInfo &info : slaves)
    {
        const ec_slavet &sl = bus.ctx.slavelist[info.slave];
        signature += std::to_string(info.slave) + ":" + std::to_string(info.vendorId) + ":" +
                     std::to_string(info.productId) + ":" + std::to_string(sl.eep_rev) + ":" +
                     info.name + ";";
    }

    const bool report = signature != lastValidationSignature;
    lastValidationSignature = signature;

    const auto setFailure = [&](const ErrorCode code, const FaultDomain domain, std::string detail,
                                std::string remedy) -> bool
    {
        deviceValidationCode = code;
        deviceValidationDomain = domain;
        deviceValidationError = std::move(detail);
        deviceValidationRemedy = std::move(remedy);
        return false;
    };

    // ---- per-slave identity (devices.ini only) ----------------------------
    for (EcSlaveInfo &info : slaves)
    {
        const uint32_t actualRevision = bus.ctx.slavelist[info.slave].eep_rev;

        const DeviceSlaveSpec *spec =
            deviceManifestAvailable ? findManifestSpec(deviceManifest, info, cfg.strictSlaveMode)
                                    : nullptr;

        if (spec != nullptr)
        {
            const bool exactIdentity =
                spec->vendorId == info.vendorId && spec->productId == info.productId;

            info.deviceType = spec->name;
            info.esiVendorId = spec->vendorId;
            info.esiProductId = spec->productId;
            info.esiRevision = spec->revision;
            info.identityMapped = !exactIdentity;
            info.declarationSource = "manifest";

            if (report)
            {
                if (exactIdentity)
                {
                    std::printf("EtherCAT slave %d: identity %s/%s/%s declared by "
                                "devices.ini '%s' (%s/%s/%s)\n",
                                info.slave, toHex32(info.vendorId).c_str(),
                                toHex32(info.productId).c_str(), toHex32(actualRevision).c_str(),
                                info.deviceType.c_str(), toHex32(spec->vendorId).c_str(),
                                toHex32(spec->productId).c_str(), toHex32(spec->revision).c_str());
                }
                else
                {
                    std::printf("EtherCAT slave %d: EEPROM %s/%s/%s mapped to "
                                "devices.ini '%s' (%s/%s/%s) by device name '%s'\n",
                                info.slave, toHex32(info.vendorId).c_str(),
                                toHex32(info.productId).c_str(), toHex32(actualRevision).c_str(),
                                info.deviceType.c_str(), toHex32(spec->vendorId).c_str(),
                                toHex32(spec->productId).c_str(), toHex32(spec->revision).c_str(),
                                info.name.c_str());
                }
            }

            if (report && spec->revision != actualRevision)
            {
                std::fprintf(stderr,
                             "warning: slave %d: devices.ini revision=%s but EEPROM "
                             "revision=%s\n",
                             info.slave, toHex32(spec->revision).c_str(),
                             toHex32(actualRevision).c_str());
            }
        }
        else if (cfg.strictSlaveMode)
        {
            return setFailure(ErrorCode::ERR_DEV_TYPE_MISMATCH, FaultDomain::Device,
                              "slave " + std::to_string(info.slave) + " SII name='" + info.name +
                                  "'" + " EEPROM=" + toHex32(info.vendorId) + "/" +
                                  toHex32(info.productId) + "/" + toHex32(actualRevision) +
                                  " has no devices.ini declaration",
                              "add the slave to device_config or set strict_slave_mode=0");
        }
        else if (report &&
                 std::find(declarationWarnedVendors.begin(), declarationWarnedVendors.end(),
                           info.vendorId) == declarationWarnedVendors.end())
        {
            declarationWarnedVendors.push_back(info.vendorId);
            std::fprintf(stderr,
                         "warning: slave is not declared in devices.ini "
                         "(VID=%s, SII name '%s'); identity will not be validated\n",
                         toHex32(info.vendorId).c_str(), info.name.c_str());
        }
    }

    // ---- device completeness (per enabled group) --------------------------
    if (deviceManifestAvailable && !deviceManifest.empty())
    {
        // Slaves that no group declares at all. Disabled groups still count
        // as declarations; they simply do not require completeness.
        if (report)
        {
            for (const EcSlaveInfo &info : slaves)
            {
                if (findManifestSpec(deviceManifest, info, cfg.strictSlaveMode) == nullptr)
                {
                    std::fprintf(stderr,
                                 "warning: slave %d ('%s') is not part of any device "
                                 "group\n",
                                 info.slave, info.name.c_str());
                }
            }
        }

        size_t enabledGroups = 0;
        size_t readyGroups = 0;
        bool anyMissing = false;
        std::string waitingDetail;

        for (const DeviceGroup &group : deviceManifest.groups())
        {
            if (!group.enabled)
            {
                continue;
            }

            ++enabledGroups;

            const auto matched = matchGroupSlaves(group, slaves, cfg.strictSlaveMode);
            size_t present = 0;
            size_t missing = 0;
            std::string missingDetail;

            for (size_t di = 0; di < group.slaves.size(); ++di)
            {
                present += matched[di];

                const DeviceSlaveSpec &spec = group.slaves[di];
                if (matched[di] >= spec.count)
                {
                    continue;
                }

                missing += spec.count - matched[di];

                char entry[192];
                std::snprintf(entry, sizeof(entry), "%s (%s product %s) x%zu",
                              spec.name.empty() ? "unlisted" : spec.name.c_str(),
                              toHex32(spec.vendorId).c_str(), toHex32(spec.productId).c_str(),
                              spec.count - matched[di]);

                if (!missingDetail.empty())
                {
                    missingDetail += ", ";
                }

                missingDetail += entry;
            }

            const size_t expected = group.totalSlaves();

            if (missing == 0)
            {
                ++readyGroups;

                if (report)
                {
                    std::printf("EtherCAT device group '%s': inventory complete "
                                "(%zu/%zu slaves)\n",
                                group.name.c_str(), present, expected);
                }

                continue;
            }

            anyMissing = true;

            if (!waitingDetail.empty())
            {
                waitingDetail += "; ";
            }

            waitingDetail += "group '" + group.name + "': " + std::to_string(present) + "/" +
                             std::to_string(expected) + " present, missing " + missingDetail;

            // A partial group may start only when it is not marked
            // strict_complete and at least one of its slaves is present.
            if (!group.strictComplete)
            {
                if (present > 0)
                {
                    ++readyGroups;

                    if (report)
                    {
                        std::fprintf(stderr,
                                     "warning: device group '%s': %zu/%zu slaves "
                                     "present; continuing because strict_complete=false "
                                     "(missing %s)\n",
                                     group.name.c_str(), present, expected, missingDetail.c_str());
                    }
                }
                else if (report)
                {
                    std::fprintf(stderr,
                                 "warning: device group '%s': no slaves present; "
                                 "waiting for %s (strict_complete=false)\n",
                                 group.name.c_str(), missingDetail.c_str());
                }
            }
            else if (report)
            {
                std::printf("EtherCAT device group '%s': %zu/%zu slaves present; "
                            "waiting for %s (strict_complete=true)\n",
                            group.name.c_str(), present, expected, missingDetail.c_str());
            }
        }

        if (enabledGroups == 0)
        {
            deviceValidationWaiting = true;
            deviceValidationError = "no enabled device group";
            deviceValidationRemedy = "enable a [device-<name>] group in devices.ini";
            return false;
        }

        if (readyGroups == 0)
        {
            deviceValidationWaiting = true;
            deviceValidationError = "device inventory incomplete: " + waitingDetail;
            deviceValidationRemedy = "connect the missing slaves, enable/disable the right device "
                                     "groups, or set strict_complete=false";
            return false;
        }

        // At least one group can start. A missing group (strict or not) makes
        // this ScanResult::Incomplete rather than Ready.
        deviceValidationIncomplete = anyMissing;
    }

    return true;
}

bool ECAdapter::ensureBusOpen(std::string &error)
{
    if (runtime.opened.load(std::memory_order_relaxed))
    {
        return true;
    }

    if (ecx_init(&bus.ctx, interface_name.c_str()) <= 0)
    {
        const int openError = errno;
        // SOEM allocates the mailbox pool and port mutexes before opening
        // and binding the socket. A failed open still owns these resources
        // (and may own a socket when bind/ioctl failed). Release them on
        // every retry, including while a USB NIC is absent or coming back.
        busQueuesInitialized = false;
        runtime.opened.store(true, std::memory_order_relaxed);
        teardownBus();
        error = "failed to open the EtherCAT interface '" + interface_name + "'";
        if (openError != 0)
        {
            error += ": " + std::string(std::strerror(openError));
        }
        return false;
    }

    g_foeAdapter = this;
    bus.ctx.FOEhook = &ECAdapter::foeHookTrampoline;
    busQueuesInitialized = false;

    runtime.opened.store(true, std::memory_order_relaxed);
    startDebug("ecx_init ok");
    return true;
}

bool ECAdapter::start()
{
    close();
    errors.clear();

    stopRequested.store(false, std::memory_order_relaxed);
    lastSupervisorError.clear();
    lastValidationSignature.clear();
    declarationWarnedVendors.clear();
    unhealthyChecks = 0;
    listenEnabled.store(false, std::memory_order_relaxed);

    if (interface_name.empty())
    {
        ErrorInfo info;
        info.code = ErrorCode::ERR_INTERFACE_NOT_FOUND;
        info.domain = FaultDomain::Configuration;
        info.stage = ConnectStage::Init;
        info.message = "empty interface name";
        info.remedy = "provide a valid EtherCAT interface name";
        errors.emplace(info);
        current_state = NOT_AVAILABLE;
        return false;
    }

    auto fail = [&](const ErrorCode code, const FaultDomain domain, const ConnectStage stage,
                    std::string message, std::string detail = {}, std::string remedy = {}) -> bool
    {
        ErrorInfo info;
        info.code = code;
        info.domain = domain;
        info.stage = stage;
        info.message = std::move(message);
        info.detail = std::move(detail);
        info.remedy = std::move(remedy);

        errors.emplace(info);
        reportFailure(info);

        teardownGroups();
        teardownBus();
        if (registry != nullptr)
        {
            registry.reset();
        }

        current_state = NOT_AVAILABLE;
        return false;
    };

    // The main configuration file is mandatory. Built-in defaults are not a
    // substitute for an installed /etc/dexrobot/gcm4dr.ini.
    {
        const std::string configPath =
            ipcConfigPath.empty() ? std::string(DEFAULT_IPC_CONFIG_PATH) : ipcConfigPath;

        std::ifstream probe(configPath);
        if (!probe)
        {
            remindMissingConfig(configPath, ipcConfigPath.empty());
            return fail(ErrorCode::ERR_INTERNAL, FaultDomain::Configuration, ConnectStage::Init,
                        "configuration file is required", "cannot open '" + configPath + "'",
                        ipcConfigPath.empty()
                            ? "install /etc/dexrobot/gcm4dr.ini or pass --ipc-config"
                            : "pass --ipc-config with an existing configuration file");
        }
    }

    std::string error;

    if (!loadDeviceValidationConfig(error))
    {
        return fail(ErrorCode::ERR_INTERNAL, FaultDomain::Configuration, ConnectStage::Init,
                    "invalid device validation configuration", std::move(error),
                    "fix the [global] section or the device inventory file");
    }

    if (!loadIpcConfig(error))
    {
        return fail(ErrorCode::ERR_INTERNAL, FaultDomain::Configuration, ConnectStage::Init,
                    "invalid IPC configuration", std::move(error),
                    "fix the [ipc]/[sdo] sections in the IPC config file");
    }

    if (!ensureBusOpen(error))
    {
        return fail(ErrorCode::ERR_INTERFACE_NOT_FOUND, FaultDomain::Environment,
                    ConnectStage::Init, "failed to open the EtherCAT interface", std::move(error),
                    "check the interface name and permissions");
    }

    const size_t reclaimed = GCMServerRWMem::reclaimStaleSegments();
    if (reclaimed > 0)
    {
        startDebug("reclaimed " + std::to_string(reclaimed) + " stale IPC segment(s)");
    }

    // All interfaces hosted by this process share discovery, never ownership
    // of an interface's data segment. Only the final adapter releases registry.
    static std::mutex registryMutex;
    static std::weak_ptr<GrcmRegistry> processRegistry;
    std::lock_guard registryGuard(registryMutex);
    registry = processRegistry.lock();
    if (!registry)
    {
        auto created =
            std::make_shared<GrcmRegistry>(static_cast<key_t>(GRCM_REGISTRY_KEY), sharedLogger());
        if (created->open(true))
        {
            registry = created;
            processRegistry = created;
        }
    }

    if (!registry)
    {
        return fail(ErrorCode::ERR_INTERNAL, FaultDomain::Environment, ConnectStage::Init,
                    "failed to create the device-group registry", "GrcmRegistry::open failed",
                    "check System V shared memory limits (ipcs -m) and "
                    "stale segments");
    }

    supervisorRunning.store(true, std::memory_order_relaxed);

    try
    {
        supervisorThread = std::thread(
            [this]
            {
                supervisorProc();
            });
    }
    catch (const std::system_error &e)
    {
        supervisorRunning.store(false, std::memory_order_relaxed);
        return fail(ErrorCode::ERR_INTERNAL, FaultDomain::Environment, ConnectStage::Init,
                    "failed to start the supervisor thread", e.what(),
                    "check process/thread limits");
    }

    current_state = NOT_READY;
    return true;
}

void ECAdapter::waitSupervisor()
{
    std::unique_lock lock(supervisorMtx);
    supervisorCv.wait_for(lock, std::chrono::milliseconds(100),
                          [&]
                          {
                              return !supervisorRunning.load(std::memory_order_relaxed) ||
                                     stopRequestedNow();
                          });
}

void ECAdapter::supervisorFailure(const ErrorCode code, const FaultDomain domain,
                                  std::string detail, std::string remedy)
{
    if (detail.empty())
    {
        detail = "device is not ready";
    }

    if (detail == lastSupervisorError)
    {
        return;
    }

    lastSupervisorError = detail;

    ErrorInfo info;
    info.code = code;
    info.domain = domain;
    info.stage = ConnectStage::Identify;
    info.message = "EtherCAT device is not ready";
    info.detail = std::move(detail);
    info.remedy = std::move(remedy);

    errors.emplace(info);
    reportFailure(info);
    current_state = NOT_READY;
}

ECAdapter::ScanResult ECAdapter::scanAndValidate(std::string &error)
{
    slaves.clear();

    if (detectSlaveCount(&bus.ctx) <= 0)
    {
        // No slave answered. ecx_close() still destroys the per-group
        // mailbox-queue mutexes, but ecx_config_init() has not created them
        // in this bus session yet. Create them here exactly once so a later
        // close cannot destroy stale pointers from the previous session.
        if (!busQueuesInitialized)
        {
            ecx_init_context(&bus.ctx);
            busQueuesInitialized = true;
        }

        return ScanResult::NoSlaves;
    }

    const int slaveCount = ecx_config_init(&bus.ctx);
    busQueuesInitialized = true; // ecx_init_context() ran inside it
    if (slaveCount <= 0)
    {
        return ScanResult::NoSlaves;
    }

    if (startDebugEnabled())
    {
        for (int s = 1; s <= slaveCount; ++s)
        {
            const ec_slavet &sl = bus.ctx.slavelist[s];
            startDebug("  slave " + std::to_string(s) + ": vid=" + std::to_string(sl.eep_man) +
                       " pid=" + std::to_string(sl.eep_id) + " name=" + std::string(sl.name) +
                       " I=" + std::to_string(sl.Ibytes) + " O=" + std::to_string(sl.Obytes) +
                       " group=" + std::to_string(sl.group) + " hasdc=" + std::to_string(sl.hasdc));
        }
    }

    collectScannedSlaves(slaveCount);

    if (slaves.empty())
    {
        return ScanResult::NoSlaves;
    }

    for (const auto &slave : slaves)
    {
        if (slave.vendorId == 0 && slave.productId == 0)
        {
            // A discovery WKC proves presence, not a successful EEPROM read.
            // Do not pass an unread identity to inventory/group matching.
            error = "slave " + std::to_string(slave.slave) +
                    " returned zero vendor/product IDs during EEPROM discovery";
            supervisorFailure(ErrorCode::ERR_STATE_TRANSITION_FAILED, FaultDomain::Device,
                              error, "reopening the SOEM session and retrying discovery");
            return ScanResult::Waiting;
        }
    }

    if (!deviceValidation(bus))
    {
        error = deviceValidationError;
        if (deviceValidationWaiting)
        {
            return ScanResult::Waiting;
        }

        if (error.empty())
        {
            error = "device validation failed";
        }

        return ScanResult::Fatal;
    }

    if (deviceValidationIncomplete)
    {
        return ScanResult::Incomplete;
    }

    return ScanResult::Ready;
}

bool ECAdapter::groupsHealthy()
{
    if (groups.empty())
    {
        return false;
    }

    // While process data is running, the working counter is the cheap health
    // signal. Only read the slave states when it drops, and keep that bus
    // access under the bus mutex so it cannot overlap a PDO exchange.
    if (runtime.running.load(std::memory_order_relaxed) &&
        runtime.lastWkc.load(std::memory_order_relaxed) >= bus.expectedWkc)
    {
        return true;
    }

    std::lock_guard<BusMutex> lock(bus.mtx);
    ecx_readstate(&bus.ctx);

    for (const auto &group : groups)
    {
        for (const GroupSlave &member : group->members)
        {
            if ((bus.ctx.slavelist[member.slave].state & 0x0F) != EC_STATE_OPERATIONAL)
            {
                return false;
            }
        }
    }

    if (runtime.running.load(std::memory_order_relaxed) &&
        runtime.lastWkc.load(std::memory_order_relaxed) < bus.expectedWkc)
    {
        return false;
    }

    return true;
}

bool ECAdapter::topologyMatchesConfiguredSlaves()
{
    std::lock_guard<BusMutex> lock(bus.mtx);
    const int detected = detectSlaveCount(&bus.ctx);
    return detected > 0 && detected == bus.ctx.slavecount;
}

void ECAdapter::supervisorProc()
{
    bool active = false;
    constexpr int TOPOLOGY_MISMATCH_LIMIT = 10;
    const auto busCheckInterval = std::chrono::milliseconds(cfg.busCheckIntervalMs);
    auto nextTopologyCheck = std::chrono::steady_clock::now() + busCheckInterval;

    while (supervisorRunning.load(std::memory_order_relaxed))
    {
        if (stopRequestedNow())
        {
            break;
        }

        std::string error;

        if (!runtime.opened.load(std::memory_order_relaxed) && !ensureBusOpen(error))
        {
            supervisorFailure(ErrorCode::ERR_INTERFACE_NOT_FOUND, FaultDomain::Environment, error,
                              "check the interface and permissions");
            waitSupervisor();
            continue;
        }

        if (!active)
        {
            const ScanResult result = scanAndValidate(error);

            if (result == ScanResult::NoSlaves || result == ScanResult::Waiting)
            {
                // A removed NIC may return with a new interface index. Never
                // retain the raw socket across an unsuccessful discovery:
                // it can remain bound to the vanished interface forever.
                teardownBus();
                waitSupervisor();
                continue;
            }

            if (result == ScanResult::Fatal)
            {
                supervisorFailure(deviceValidationCode, deviceValidationDomain,
                                  deviceValidationError.empty() ? error : deviceValidationError,
                                  deviceValidationRemedy);
                // A strict identity failure can be a transient EEPROM/SII
                // read during slave power-up. Reusing the same SOEM session
                // for every retry may preserve the bad discovery state, so
                // start the next scan with a freshly opened bus context.
                startDebug("supervisor: strict device validation failed; reopening bus before "
                           "retrying discovery");
                teardownBus();
                waitSupervisor();
                continue;
            }

            if (result == ScanResult::Incomplete)
            {
                startDebug("supervisor: partial device accepted "
                           "(strict_complete=false or group still waiting)");
            }

            if (!initializeGroups(error))
            {
                supervisorFailure(ErrorCode::ERR_DEV_TYPE_MISMATCH, FaultDomain::Device, error,
                                  "check the connected slaves and "
                                  "configuration");
                teardownGroups();
                teardownBus();
                waitSupervisor();
                continue;
            }

            active = true;
            unhealthyChecks = 0;
            errors.clear();
            lastSupervisorError.clear();
            current_state = READY;
            nextTopologyCheck = std::chrono::steady_clock::now() + busCheckInterval;
            for (const EcSlaveInfo &info : slaves)
            {
                const ec_slavet &slave = bus.ctx.slavelist[info.slave];
                std::fprintf(stderr,
                             "EtherCAT slave %u: identity %s/%s/%s declared by %s '%s' "
                             "(%s/%s/%s)\n",
                             static_cast<unsigned>(info.slave), toHex32(info.vendorId).c_str(),
                             toHex32(info.productId).c_str(), toHex32(slave.eep_rev).c_str(),
                             info.declarationSource.empty() ? "devices.ini"
                                                            : info.declarationSource.c_str(),
                             info.deviceType.c_str(), toHex32(info.esiVendorId).c_str(),
                             toHex32(info.esiProductId).c_str(), toHex32(info.esiRevision).c_str());
            }

            startDebug("supervisor: device groups active");
            for (const auto &group : groups)
            {
                const size_t present = group->members.size();
                size_t expected = present;
                for (const auto &declared : deviceManifest.groups())
                {
                    if (declared.name == group->name)
                    {
                        expected = declared.totalSlaves();
                        break;
                    }
                }

                std::fprintf(stderr, "EtherCAT device group '%s': inventory %s (%zu/%zu slaves)\n",
                             group->name.c_str(), present == expected ? "complete" : "partial",
                             present, expected);
            }

            std::fflush(stderr);

            if (listenEnabled.load(std::memory_order_relaxed))
            {
                startListen();
            }
        }
        else
        {
            if (!listenEnabled.load(std::memory_order_relaxed))
            {
                stopListen();
            }
            else if (!runtime.running.load(std::memory_order_relaxed))
            {
                startListen();
            }

            const auto now = std::chrono::steady_clock::now();
            bool topologyChanged = false;

            if (now >= nextTopologyCheck)
            {
                nextTopologyCheck = now + busCheckInterval;

                int detected = 0;
                {
                    std::lock_guard<BusMutex> lock(bus.mtx);
                    uint16_t type = 0;
                    detected = ecx_BRD(&bus.ctx.port, 0x0000, ECT_REG_TYPE, sizeof(type), &type,
                                       EC_TIMEOUTRET);
                }

                // ecx_BRD() returns this datagram's working counter, not the
                // slave count and not the process-data WKC. Any positive WKC
                // means the broadcast reached at least one slave; only a
                // sustained no-response condition should force a full reopen.
                if (detected <= 0)
                {
                    if (++topologyMismatchChecks >= TOPOLOGY_MISMATCH_LIMIT)
                    {
                        startDebug("supervisor: no slaves responded to broadcast for " +
                                   std::to_string(topologyMismatchChecks) +
                                   " checks; reopening bus for a clean scan");
                        topologyChanged = true;
                    }
                    else
                    {
                        startDebug("supervisor: no response to broadcast (WKC=" +
                                   std::to_string(detected) + ", check " +
                                   std::to_string(topologyMismatchChecks) + "/" +
                                   std::to_string(TOPOLOGY_MISMATCH_LIMIT) + ")");
                    }
                }
                else
                {
                    topologyMismatchChecks = 0;
                }
            }

            // A powered-off EtherCAT segment returns zero here. Treat that as
            // a temporary topology mismatch and allow a short power-up grace
            // period before dismantling the configured SOEM context. A full
            // rescan on the same context is unreliable after a bus-wide reset.
            if (topologyChanged)
            {
                std::string liveError;
                // Drop the old socket/context and return to the normal scan
                // path. This also handles a zero-slave interval during a
                // power cycle; liveUpdateGroups() assumes a valid old context.
                supervisorFailure(ErrorCode::ERR_STATE_TRANSITION_FAILED, FaultDomain::Device,
                                  "EtherCAT topology changed while active",
                                  "waiting for slaves to return, then rescanning");
                teardownGroups();
                teardownBus();
                active = false;
                unhealthyChecks = 0;
                topologyMismatchChecks = 0;
                current_state = NOT_READY;
            }
            else if (!groupsHealthy())
            {
                if (++unhealthyChecks >= 3)
                {
                    std::string stateDetail;
                    {
                        std::lock_guard<BusMutex> lock(bus.mtx);
                        ecx_readstate(&bus.ctx);
                        for (const auto &group : groups)
                        {
                            for (const GroupSlave &member : group->members)
                            {
                                const ec_slavet &sl = bus.ctx.slavelist[member.slave];
                                if ((sl.state & 0x0F) != EC_STATE_OPERATIONAL)
                                {
                                    stateDetail += " slave " + std::to_string(member.slave) + "=" +
                                                   stateName(sl.state) +
                                                   "/AL=" + toHexStr(sl.ALstatuscode);
                                }
                            }
                        }
                    }

                    std::fprintf(
                        stderr,
                        "EtherCAT device down: process data unhealthy "
                        "(WKC %u/%u)%s. Tearing down device groups and "
                        "rescanning.\n",
                        static_cast<unsigned>(runtime.lastWkc.load(std::memory_order_relaxed)),
                        static_cast<unsigned>(bus.expectedWkc), stateDetail.c_str());
                    std::fflush(stderr);

                    teardownGroups();
                    teardownBus();
                    active = false;
                    unhealthyChecks = 0;
                    current_state = NOT_READY;
                }
            }
            else
            {
                unhealthyChecks = 0;
            }
        }

        waitSupervisor();
    }

    stopListen();
    teardownGroups();
    teardownBus();
}

bool ECAdapter::close()
{
    stopRequested.store(true, std::memory_order_relaxed);
    supervisorRunning.store(false, std::memory_order_relaxed);
    supervisorCv.notify_all();

    if (supervisorThread.joinable())
    {
        supervisorThread.join();
    }

    teardownGroups();
    teardownBus();

    if (registry != nullptr)
    {
        registry.reset();
    }

    current_state = CLOSED;
    return true;
}

void ECAdapter::listen(const bool enable)
{
    listenEnabled.store(enable, std::memory_order_relaxed);
    supervisorCv.notify_all();
}

bool ECAdapter::isListening() const
{
    return listenEnabled.load(std::memory_order_relaxed);
}

void ECAdapter::startListen()
{
    if (!runtime.opened.load(std::memory_order_relaxed))
    {
        return;
    }

    if (runtime.running.exchange(true, std::memory_order_relaxed))
    {
        return;
    }

    if (runtime.thread.joinable())
    {
        runtime.thread.join();
    }

    try
    {
        runtime.thread = std::thread(
            [this]
            {
                pdoSyncProc();
            });
    }
    catch (const std::system_error &e)
    {
        runtime.running.store(false, std::memory_order_relaxed);
        std::fprintf(stderr, "cannot start the PDO thread: %s\n", e.what());
    }
}

void ECAdapter::stopListen()
{
    if (!runtime.running.exchange(false, std::memory_order_relaxed))
    {
        return;
    }

    if (runtime.thread.joinable())
    {
        runtime.thread.join();
    }
}

bool ECAdapter::requestState(const uint16_t state, const ConnectStage stage, ErrorInfo *err)
{
    bus.ctx.slavelist[0].state = state;
    ecx_writestate(&bus.ctx, 0);

    const uint16_t actual = ecx_statecheck(&bus.ctx, 0, state, EC_TIMEOUTSTATE * 4);
    if ((actual & 0x0F) == state)
    {
        return true;
    }

    std::string detail = "target=" + toHexStr(state) + " slave0=" + toHexStr(actual);
    ecx_readstate(&bus.ctx);
    for (int s = 1; s <= bus.ctx.slavecount; ++s)
    {
        const ec_slavet &sl = bus.ctx.slavelist[s];
        if ((sl.state & 0x0F) != state)
        {
            detail += " slave" + std::to_string(s) + "=" + toHexStr(sl.state) +
                      "/AL=" + toHexStr(sl.ALstatuscode);
        }
    }

    ErrorInfo info;
    info.code = ErrorCode::ERR_STATE_TRANSITION_FAILED;
    info.domain = FaultDomain::Device;
    info.stage = stage;
    info.message = "state transition failed";
    info.detail = std::move(detail);
    info.remedy = "check AL status codes, slave power, and ESI/PDO configuration";

    errors.emplace(info);
    reportFailure(info);
    if (err)
    {
        *err = info;
    }

    return false;
}

void ECAdapter::pdoSyncProc()
{
    const uint16_t cycleUs = cfg.cycleUs > 0 ? cfg.cycleUs : 1000;
    const auto cycle = std::chrono::microseconds(cycleUs);
    const int64_t cycleNs = static_cast<int64_t>(cycleUs) * 1000;

    auto nextPdoTime = std::chrono::steady_clock::now() + cycle;
    int64_t dcTrimNs = 0;

    while (runtime.running.load(std::memory_order_relaxed))
    {
        // Busy-wait instead of sleep_until: otherwise the platform timer
        // granularity drops the loop far below the configured rate.
        while (std::chrono::steady_clock::now() < nextPdoTime)
        {
            if (!runtime.running.load(std::memory_order_relaxed))
            {
                break;
            }

            cpuRelax();
        }

        if (!runtime.running.load(std::memory_order_relaxed))
        {
            break;
        }

        // Drop missed cycles instead of catching up.
        if (std::chrono::steady_clock::now() > nextPdoTime + cycle)
        {
            nextPdoTime = std::chrono::steady_clock::now();
        }

        int wkc = 0;
        int64_t timestampUs = 0;

        {
            std::lock_guard<BusMutex> lock(bus.mtx);

            // Apply client output commands for every active group before
            // sending. Each group segment is a multi-producer/single-consumer
            // ring; this thread is the only consumer.
            for (auto &group : groups)
            {
                applyPdoOutputs(*group);
            }

            // The mutex guards the SOEM context against the blocking SDO
            // fallback. In the cyclic-mailbox path the SDO threads never
            // touch the port, and serviceSdoMailbox() runs here.
            ecx_send_processdata(&bus.ctx);
            wkc = ecx_receive_processdata(&bus.ctx, EC_TIMEOUTRET);

            timestampUs = std::chrono::duration_cast<std::chrono::microseconds>(
                              std::chrono::steady_clock::now().time_since_epoch())
                              .count();

            // Move the SDO mailbox with whatever time is left in this cycle.
            serviceSdoMailbox(nextPdoTime + cycle);

            // DC phase trim: slow proportional correction of the average send
            // phase. A residual offset remains when the host clock and the DC
            // reference clock have a frequency difference.
            if (cfg.dcSync)
            {
                int64_t phase = bus.ctx.DCtime % cycleNs;
                if (phase < 0)
                {
                    phase += cycleNs;
                }

                int64_t err = phase;
                if (err > cycleNs / 2)
                {
                    err -= cycleNs;
                }
                else if (err < -cycleNs / 2)
                {
                    err += cycleNs;
                }

                dcTrimNs = -err / 1000;
                if (dcTrimNs > 1000)
                {
                    dcTrimNs = 1000;
                }
                else if (dcTrimNs < -1000)
                {
                    dcTrimNs = -1000;
                }
            }
            else
            {
                dcTrimNs = 0;
            }
        }

        // The process image is stable until the next send, which only this
        // thread performs. Publish one compact frame per active group.
        for (auto &group : groups)
        {
            publishGroupPdo(*group, wkc, timestampUs);
        }

        runtime.lastWkc.store(static_cast<uint16_t>(wkc < 0 ? 0 : wkc), std::memory_order_relaxed);
        runtime.pdoHealthy.store(wkc >= static_cast<int>(bus.expectedWkc),
                                 std::memory_order_relaxed);

        nextPdoTime += cycle + std::chrono::nanoseconds(dcTrimNs);
    }
}

} // namespace DexRobot::EC
