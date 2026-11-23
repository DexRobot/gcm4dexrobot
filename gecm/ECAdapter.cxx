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
#include "GCMServerRWMem.hxx"
#include "IniConfig.hxx"
#include "cpu_utils.hxx"
#include "gcm_ipc.pb.h"

#include <fstream>
#include <system_error>
#include <utility>

#include <cstdlib>

namespace DexRobot::EC
{

namespace
{

constexpr const char *DEFAULT_IPC_CONFIG_PATH = "/etc/dexrobot/gcm4dr.ini";
constexpr const char *DEFAULT_DEVICE_CONFIG_PATH = "/etc/dexrobot/devices.ini";

bool startDebugEnabled()
{
    static const bool enabled = std::getenv("GCM4DR_DEBUG_START") != nullptr;
    return enabled;
}

void startDebug(const std::string &message)
{
    if (startDebugEnabled())
        std::fprintf(stderr, "[start] %s\n", message.c_str());
}

void reportFailure(const ErrorInfo &info)
{
    std::fprintf(stderr, "[start] FAILED: %s (code=%s, stage=%d, domain=%d)\n",
                 info.message.c_str(), toString(info.code),
                 static_cast<int>(info.stage), static_cast<int>(info.domain));
    if (!info.detail.empty())
        std::fprintf(stderr, "[start]   detail: %s\n", info.detail.c_str());
    if (!info.remedy.empty())
        std::fprintf(stderr, "[start]   remedy: %s\n", info.remedy.c_str());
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
        std::fprintf(stderr,
                     "*   default example: %s.example\n",
                     path.c_str());
    }

    std::fprintf(stderr,
                 "**********************************************************************\n"
                 "\n");
    std::fflush(stderr);
}

// Resolves the config path (empty = default) and loads the INI file. The file
// is mandatory: a missing default or explicitly supplied file is an error.
bool loadConfigIni(const std::string &explicitPath, IniConfig &ini,
                   std::string &error)
{
    const std::string path = explicitPath.empty()
                                 ? std::string(DEFAULT_IPC_CONFIG_PATH)
                                 : explicitPath;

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

bool isDexRobotVendor(const uint32_t vendorId)
{
    return vendorId == static_cast<uint32_t>(TRUSTED_EC_VID::DEX_ROBOT)
           || vendorId == static_cast<uint32_t>(TRUSTED_EC_VID::DEX_ROBOT_LEGACY);
}

// The two DexRobot vendor ids are aliases of the same device family.
bool sameVendorFamily(const uint32_t lhs, const uint32_t rhs)
{
    if (lhs == rhs)
        return true;

    return isDexRobotVendor(lhs) && isDexRobotVendor(rhs);
}

// Deterministic System V key for a non-primary device-group segment.
uint32_t grcmGroupKey(const std::string &name)
{
    uint32_t hash = 2166136261u;
    const std::string text = "GRCM:group:" + name;

    for (const unsigned char c : text)
    {
        hash ^= c;
        hash *= 16777619u;
    }

    hash &= 0x7fffffffu;

    if (hash == 0
        || hash == static_cast<uint32_t>(GRCM_IPC_KEY)
        || hash == static_cast<uint32_t>(GRCM_REGISTRY_KEY))
    {
        hash ^= 0x5A5A5A5Au;
    }

    return hash;
}

const EsiDevice *findEsiByProduct(const EsiCatalog &catalog,
                                  const uint32_t vendorId,
                                  const uint32_t productId)
{
    // Exact vendor id first, then the other DexRobot vendor alias.
    for (const EsiDevice &device : catalog.devices())
    {
        if (device.vendorId == vendorId && device.productCode == productId)
            return &device;
    }

    if (!isDexRobotVendor(vendorId))
        return nullptr;

    for (const EsiDevice &device : catalog.devices())
    {
        if (isDexRobotVendor(device.vendorId)
            && device.productCode == productId)
        {
            return &device;
        }
    }

    return nullptr;
}

bool esiHasVendorFamily(const EsiCatalog &catalog, const uint32_t vendorId)
{
    if (catalog.hasVendor(vendorId))
        return true;

    return isDexRobotVendor(vendorId)
           && (catalog.hasVendor(
                   static_cast<uint32_t>(TRUSTED_EC_VID::DEX_ROBOT))
               || catalog.hasVendor(
                   static_cast<uint32_t>(TRUSTED_EC_VID::DEX_ROBOT_LEGACY)));
}

const DeviceSlaveSpec *findManifestSpec(const DeviceManifest &manifest,
                                        const EcSlaveInfo &info,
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
                continue;

            for (const DeviceSlaveSpec &spec : group.slaves)
            {
                if (sameVendorFamily(spec.vendorId, info.vendorId)
                    && spec.productId == info.productId)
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
                    continue;

                for (const DeviceSlaveSpec &spec : group.slaves)
                {
                    if (!spec.name.empty() && spec.name == info.name)
                        return &spec;
                }
            }
        }

        return nullptr;
    };

    if (const DeviceSlaveSpec *spec = findInGroups(true))
        return spec;

    return findInGroups(false);
}

bool slaveMatchesSpec(const EcSlaveInfo &info, const DeviceSlaveSpec &spec,
                      const bool strict)
{
    if (sameVendorFamily(spec.vendorId, info.vendorId)
        && spec.productId == info.productId)
    {
        return true;
    }

    return !strict && !spec.name.empty() && spec.name == info.name;
}

// Greedily assigns present slaves to a group's declared slots and returns the
// number matched per slot. Used by both validation and group building so the
// completeness decision and the published membership cannot diverge.
std::vector<size_t> matchGroupSlaves(const DeviceGroup &group,
                                     const std::vector<EcSlaveInfo> &slaves,
                                     const bool strict)
{
    std::vector<size_t> matched(group.slaves.size(), 0);

    for (const EcSlaveInfo &info : slaves)
    {
        for (size_t i = 0; i < group.slaves.size(); ++i)
        {
            if (matched[i] >= group.slaves[i].count)
                continue;

            if (slaveMatchesSpec(info, group.slaves[i], strict))
            {
                ++matched[i];
                break;
            }
        }
    }

    return matched;
}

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
    return ecx_BRD(&context->port, 0x0000, ECT_REG_TYPE, sizeof(type), &type,
                   EC_TIMEOUTSAFE);
}

ECAdapter::ECAdapter(const std::string & interface)
: IConnAdapter(interface)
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
    return stopRequested.load(std::memory_order_relaxed)
           || (externalStopFlag != nullptr && *externalStopFlag != 0);
}

void ECAdapter::teardownGroups()
{
    // The PDO and SDO threads use the group segments; stop them first.
    stopListen();

    for (auto &group : groups)
    {
        stopGroupSdo(*group);

        if (registry != nullptr)
            registry->remove(group->name);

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
            for (const EcSlaveInfo & info : slaves)
            {
                ec_slavet& sl = bus.ctx.slavelist[info.slave];
                if (sl.outputs != nullptr && sl.Obytes > 0)
                    std::memset(sl.outputs, 0, sl.Obytes);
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

        ecx_close(&bus.ctx);
    }

    runtime.pdoHealthy.store(false, std::memory_order_relaxed);
    runtime.lastWkc.store(0, std::memory_order_relaxed);
    sdoCyclicActive.store(false, std::memory_order_relaxed);
    bus.expectedWkc = 0;
    slaves.clear();
    untrusted_slaves.clear();
}

bool ECAdapter::loadIpcConfig(std::string &error)
{
    ipcConfig = GCMServerRWMemConfig{};

    IniConfig ini;
    if (!loadConfigIni(ipcConfigPath, ini, error))
        return false;

    const std::string configPath = ipcConfigPath.empty()
                                       ? std::string(DEFAULT_IPC_CONFIG_PATH)
                                       : ipcConfigPath;

    // The configuration file is mandatory; parse [ipc]/[sdo] unconditionally.
    {
        const auto read = [&](const char *key, uint32_t &target)
        {
            return !ini.has("ipc", key)
                   || ini.getUInt("ipc", key, target, error);
        };

        const bool ok =
            read("pdo_queue_depth", ipcConfig.pdoQueueDepth)
            && read("pdo_output_queue_depth", ipcConfig.pdoOutputQueueDepth)
            && read("sdo_queue_depth", ipcConfig.sdoQueueDepth)
            && read("sdo_response_queue_depth", ipcConfig.sdoResponseQueueDepth)
            && read("max_slaves", ipcConfig.maxSlaves)
            && read("pdo_input_bytes", ipcConfig.pdoInputBytes)
            && read("pdo_output_bytes", ipcConfig.pdoOutputBytes)
            && read("sdo_data_bytes", ipcConfig.sdoDataBytes)
            && read("pdo_layout_version", ipcConfig.pdoLayoutVersion)
            && read("sdo_layout_version", ipcConfig.sdoLayoutVersion)
            && read("slave_group_edition", ipcConfig.slaveGroupEdition);

        if (!ok)
        {
            error = "IPC config '" + configPath + "': " + error;
            return false;
        }

        // [sdo] controls how the PDO thread paces the SDO mailbox.
        const auto readSdo = [&](const char *key, uint32_t &target)
        {
            return !ini.has("sdo", key)
                   || ini.getUInt("sdo", key, target, error);
        };

        uint32_t cyclic      = cfg.sdoCyclicMailbox ? 1u : 0u;
        uint32_t opsPerCycle = cfg.sdoMailboxOpsPerCycle;
        uint32_t guardUs     = cfg.sdoMailboxGuardUs;
        uint32_t cyclicUs    = cfg.sdoCyclicTimeoutUs;
        uint32_t blockingUs  = cfg.sdoBlockingTimeoutUs;

        const bool sdoOk =
            readSdo("cyclic_mailbox", cyclic)
            && readSdo("mailbox_ops_per_cycle", opsPerCycle)
            && readSdo("mailbox_guard_us", guardUs)
            && readSdo("cyclic_timeout_us", cyclicUs)
            && readSdo("blocking_timeout_us", blockingUs);

        if (!sdoOk)
        {
            error = "IPC config '" + configPath + "': " + error;
            return false;
        }

        if (cyclic > 1
            || opsPerCycle < 1 || opsPerCycle > 8
            || guardUs > 5000
            || cyclicUs < 1000 || cyclicUs > 1000000
            || blockingUs < 100 || blockingUs > 100000)
        {
            error = "IPC config '" + configPath
                    + "': invalid [sdo] section";
            return false;
        }

        cfg.sdoCyclicMailbox      = cyclic != 0;
        cfg.sdoMailboxOpsPerCycle = static_cast<uint16_t>(opsPerCycle);
        cfg.sdoMailboxGuardUs     = guardUs;
        cfg.sdoCyclicTimeoutUs    = cyclicUs;
        cfg.sdoBlockingTimeoutUs  = blockingUs;
    }

    std::string validateError;
    if (!ipcConfig.validate(validateError))
    {
        error = "invalid IPC config: " + validateError;
        return false;
    }

    startDebug("IPC config: pdo=" + std::to_string(ipcConfig.pdoQueueDepth)
               + " pdoOut=" + std::to_string(ipcConfig.pdoOutputQueueDepth)
               + " sdo=" + std::to_string(ipcConfig.sdoQueueDepth)
               + " sdoResp=" + std::to_string(ipcConfig.sdoResponseQueueDepth)
               + " maxSlaves=" + std::to_string(ipcConfig.maxSlaves)
               + " pdoIn=" + std::to_string(ipcConfig.pdoInputBytes)
               + " pdoOutBytes=" + std::to_string(ipcConfig.pdoOutputBytes)
               + " sdoData=" + std::to_string(ipcConfig.sdoDataBytes));
    return true;
}

bool ECAdapter::buildGroups(std::string &error)
{
    groups.clear();

    if (slaves.empty())
    {
        error = "no trusted slaves connected";
        return false;
    }

    struct Candidate
    {
        std::string        name;
        const DeviceGroup *group = nullptr;
    };

    std::vector<Candidate> candidates;

    if (deviceManifestAvailable)
    {
        for (const DeviceGroup &group : deviceManifest.groups())
        {
            if (group.enabled)
                candidates.push_back({group.name, &group});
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
        if (candidate.name.empty()
            || candidate.name.size() >= GRCM_MAX_GROUP_NAME)
        {
            error = "invalid device group name (must be 1.."
                    + std::to_string(GRCM_MAX_GROUP_NAME - 1) + " bytes)";
            return false;
        }

        // A strict_complete group is published only when all of its declared
        // slaves are present. Non-strict groups may start with a subset.
        if (candidate.group != nullptr && candidate.group->strictComplete)
        {
            const auto matched = matchGroupSlaves(*candidate.group, slaves,
                                                  cfg.strictSlaveMode);
            size_t present = 0;
            for (const size_t count : matched)
                present += count;

            if (present < candidate.group->totalSlaves())
            {
                if (startDebugEnabled())
                {
                    startDebug("skipping incomplete strict group '"
                               + candidate.name + "'");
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
                continue;

            if (inputOffset + sl.Ibytes
                    > static_cast<uint32_t>(GCMServerRWMem::MAX_PDO_INPUT_BYTES)
                || outputOffset + sl.Obytes
                    > static_cast<uint32_t>(GCMServerRWMem::MAX_PDO_OUTPUT_BYTES)
                || group->members.size() >= GCMServerRWMem::MAX_SLAVES)
            {
                error = "device group '" + group->name
                        + "' exceeds the IPC payload or slave limits";
                return false;
            }

            GroupSlave member;
            member.slave = info.slave;
            member.inputOffset = static_cast<uint16_t>(inputOffset);
            member.outputOffset = static_cast<uint16_t>(outputOffset);
            group->members.push_back(member);

            identity += std::to_string(info.slave) + "/"
                        + std::to_string(info.vendorId) + "/"
                        + std::to_string(info.productId) + "/"
                        + std::to_string(sl.eep_rev) + "/"
                        + info.deviceType + "/"
                        + std::to_string(info.esiVendorId) + "/"
                        + std::to_string(info.esiProductId) + "/"
                        + std::to_string(info.esiRevision) + "/"
                        + (info.identityMapped ? "1" : "0") + "/"
                        + info.declarationSource + ";";

            inputOffset += sl.Ibytes;
            outputOffset += sl.Obytes;
        }

        if (group->members.empty())
            continue;

        group->identitySignature = std::move(identity);
        group->inputBytes = static_cast<uint16_t>(inputOffset);
        group->outputBytes = static_cast<uint16_t>(outputOffset);

        // Keep at least one byte allocated so publishPdo() always receives a
        // valid pointer even when the group has no inputs or no outputs.
        group->inputImage.assign(group->inputBytes > 0 ? group->inputBytes : 1,
                                 uint8_t{0});
        group->outputImage.assign(
            group->outputBytes > 0 ? group->outputBytes : 1, uint8_t{0});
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
        !primaryName.empty()
        && std::any_of(built.begin(), built.end(),
                       [&](const std::unique_ptr<GroupRuntime> &group)
                       {
                           return group->name == primaryName;
                       });

    if (!preferredPresent)
        primaryName = built.front()->name;

    std::vector<uint32_t> usedKeys;

    for (auto &group : built)
    {
        group->primary = group->name == primaryName;
        group->key = group->primary
                         ? static_cast<uint32_t>(GRCM_IPC_KEY)
                         : grcmGroupKey(group->name);

        if (std::find(usedKeys.begin(), usedKeys.end(), group->key)
            != usedKeys.end())
        {
            error = "duplicate IPC key for device group '" + group->name
                    + "'";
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

    group.rwMem = std::make_unique<GCMServerRWMem>(
        static_cast<key_t>(group.key), config);

    if (!group.rwMem->open(true))
    {
        group.rwMem.reset();
        error = "cannot create the IPC segment for device group '"
                + group.name + "' (key 0x" + toHex32(group.key) + ")";
        return false;
    }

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
        error = "cannot publish the slave layout for device group '"
                + group.name + "'";
        group.rwMem->close();
        group.rwMem.reset();
        return false;
    }

    const GCMServerRWMem::LayoutDescription description =
        group.rwMem->describe();

    dexrobot::ipc::SegmentDescriptor descriptor;
    descriptor.set_layout_version(description.layoutVersion);
    descriptor.set_abi_version(description.abiVersion);
    descriptor.set_data_layout_version(description.layoutVersion);
    descriptor.set_key(description.key);
    descriptor.set_segment_size(description.segmentSize);
    descriptor.set_group_name(group.name);

    auto *configOut = descriptor.mutable_config();
    configOut->set_pdo_queue_depth(description.config.pdoQueueDepth);
    configOut->set_pdo_output_queue_depth(
        description.config.pdoOutputQueueDepth);
    configOut->set_sdo_queue_depth(description.config.sdoQueueDepth);
    configOut->set_sdo_response_queue_depth(
        description.config.sdoResponseQueueDepth);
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

        const auto infoIt = std::find_if(
            slaves.begin(), slaves.end(),
            [&](const EcSlaveInfo &info) { return info.slave == slave.slave; });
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
    if (!descriptor.SerializeToString(&payload)
        || !group.rwMem->publishDescriptor(payload.data(), payload.size()))
    {
        error = "cannot publish the descriptor for device group '"
                + group.name + "'";
        group.rwMem->close();
        group.rwMem.reset();
        return false;
    }

    group.publishWarned = false;
    startDebug("device group '" + group.name + "' segment key="
               + toHex32(group.key) + " slaves="
               + std::to_string(group.members.size()) + " I="
               + std::to_string(group.inputBytes) + " O="
               + std::to_string(group.outputBytes));
    return true;
}

void ECAdapter::collectTrustedSlaves(const int slaveCount)
{
    slaves.clear();

    for (int s = 1; s <= slaveCount; ++s)
    {
        const ec_slavet &sl = bus.ctx.slavelist[s];

        if (!isDexRobotVendor(sl.eep_man)
            && sl.eep_man != static_cast<uint32_t>(TRUSTED_EC_VID::SEEN_PIN))
        {
            const auto it = std::find_if(
                untrusted_slaves.begin(), untrusted_slaves.end(),
                [&](const uint32_t &vid) { return vid == sl.eep_man; });

            if (it == untrusted_slaves.end())
            {
                untrusted_slaves.push_back(sl.eep_man);
                std::printf("EtherCAT slave node of untrusted supplier"
                            "(VID=0x%08x) is detected.\n", sl.eep_man);
            }

            continue;
        }

        EcSlaveInfo info;
        info.slave     = static_cast<uint8_t>(s);
        info.name      = sl.name;
        info.vendorId  = sl.eep_man;
        info.productId = sl.eep_id;
        info.inBytes   = static_cast<uint16_t>(sl.Ibytes);
        info.outBytes  = static_cast<uint16_t>(sl.Obytes);
        info.op        = false;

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
            if (sl.mbx_l >= EC_MBX_MINSIZE
                && ecx_slavembxcyclic(&bus.ctx, static_cast<uint16_t>(s)) > 0)
            {
                ++cyclicSlaves;
            }
        }
    }

    sdoCyclicActive.store(cyclicSlaves > 0, std::memory_order_relaxed);
    startDebug("cyclic mailbox slaves=" + std::to_string(cyclicSlaves)
               + " opsPerCycle=" + std::to_string(cfg.sdoMailboxOpsPerCycle)
               + " guardUs=" + std::to_string(cfg.sdoMailboxGuardUs)
               + " cyclicTimeoutUs=" + std::to_string(cfg.sdoCyclicTimeoutUs));

    if (cfg.dcSync)
    {
        ecx_configdc(&bus.ctx);

        const uint32_t cycleNs = static_cast<uint32_t>(cfg.cycleUs) * 1000u;

        for (const EcSlaveInfo &info : slaves)
        {
            constexpr int32_t SYNC_SHIFT_NS = 200000;
            const ec_slavet &sl = bus.ctx.slavelist[info.slave];
            if (!sl.hasdc)
                continue;

            ecx_dcsync0(&bus.ctx, info.slave, TRUE, cycleNs, SYNC_SHIFT_NS);
        }
    }

    ErrorInfo stateError;
    if (!requestState(EC_STATE_SAFE_OP, ConnectStage::SafeOp, &stateError))
    {
        error = stateError.message;
        if (!stateError.detail.empty())
            error += ": " + stateError.detail;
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
        runtime.lastWkc.store(static_cast<uint16_t>(wkc < 0 ? 0 : wkc),
                              std::memory_order_relaxed);

        ecx_readstate(&bus.ctx);

        allOp = true;
        for (int s = 1; s <= bus.ctx.slavecount; ++s)
        {
            allOp = allOp
                    && ((bus.ctx.slavelist[s].state & 0x0F)
                        == EC_STATE_OPERATIONAL);
        }

        for (EcSlaveInfo &info : slaves)
        {
            info.op = ((bus.ctx.slavelist[info.slave].state & 0x0F)
                       == EC_STATE_OPERATIONAL);
        }

        if (allOp)
            break;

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
        if (registry == nullptr
            || !registry->publish(group->name, group->key,
                                  group->rwMem->segmentSize(),
                                  description.layoutVersion))
        {
            error = "cannot publish device group '" + group->name
                    + "' to the registry";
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
            error = "cannot start the SDO worker for device group '"
                    + group->name + "': " + e.what();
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
        error = "ecx_config_map_group failed (size="
                + std::to_string(mapSize) + ")";
        return false;
    }

    bus.expectedWkc = static_cast<uint16_t>(
        bus.ctx.grouplist[0].outputsWKC * 2 + bus.ctx.grouplist[0].inputsWKC);
    startDebug("config_map ok, expectedWkc="
               + std::to_string(bus.expectedWkc));

    if (!buildGroups(error))
        return false;

    startDebug("device groups: " + std::to_string(groups.size()));

    for (auto &group : groups)
    {
        if (!createGroupIpc(*group, error))
            return false;
    }

    if (!configureBusToOp(error))
        return false;

    if (!activateGroups(error))
        return false;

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
        stopGroupSdo(*group);

    slaves.clear();

    if (detectSlaveCount(&bus.ctx) <= 0)
    {
        error = "no slaves after topology change";
        return false;
    }

    const int slaveCount = ecx_config_init(&bus.ctx);
    if (slaveCount <= 0)
    {
        error = "ecx_config_init failed after topology change";
        return false;
    }

    collectTrustedSlaves(slaveCount);
    if (slaves.empty())
    {
        error = "no trusted slaves after topology change";
        return false;
    }

    if (!deviceValidation(bus))
    {
        error = deviceValidationError.empty()
                    ? "device validation failed after topology change"
                    : deviceValidationError;
        return false;
    }
    // ScanResult::Incomplete is acceptable here: build the present groups.

    const int mapSize = ecx_config_map_group(&bus.ctx, bus.ioMap, 0);
    if (mapSize <= 0 || mapSize > static_cast<int>(sizeof(bus.ioMap)))
    {
        error = "ecx_config_map_group failed after topology change (size="
                + std::to_string(mapSize) + ")";
        return false;
    }

    bus.expectedWkc = static_cast<uint16_t>(
        bus.ctx.grouplist[0].outputsWKC * 2 + bus.ctx.grouplist[0].inputsWKC);

    if (!buildGroups(error))
        return false;

    std::vector<bool> reused(groups.size(), false);

    // Phase 1: reuse identical segments and close every old segment that
    // cannot be reused. Closing happens before any new segment is created so
    // a group whose key moves (for example a new primary taking the legacy
    // fixed key) does not collide with the old owner.
    for (size_t i = 0; i < groups.size(); ++i)
    {
        GroupRuntime &fresh = *groups[i];

        auto oldIt = std::find_if(
            oldGroups.begin(), oldGroups.end(),
            [&](const std::unique_ptr<GroupRuntime> &old)
            {
                return old != nullptr && old->name == fresh.name;
            });

        if (oldIt == oldGroups.end())
            continue;

        GroupRuntime &old = **oldIt;

        const bool identical =
            old.key == fresh.key
            && old.inputBytes == fresh.inputBytes
            && old.outputBytes == fresh.outputBytes
            && old.identitySignature == fresh.identitySignature
            && old.members.size() == fresh.members.size()
            && std::equal(
                   old.members.begin(), old.members.end(),
                   fresh.members.begin(),
                   [](const GroupSlave &a, const GroupSlave &b)
                   {
                       return a.slave == b.slave
                              && a.inputOffset == b.inputOffset
                              && a.outputOffset == b.outputOffset;
                   });

        if (identical && old.rwMem != nullptr)
        {
            // The segment, descriptor and client cursors stay valid.
            fresh.rwMem = std::move(old.rwMem);
            fresh.inputImage = std::move(old.inputImage);
            fresh.outputImage = std::move(old.outputImage);
            fresh.publishWarned = old.publishWarned;
            reused[i] = true;
        }
        else
        {
            if (registry != nullptr)
                registry->remove(old.name);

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
            registry->remove(old->name);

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
            return false;
    }

    if (!configureBusToOp(error))
        return false;

    for (size_t i = 0; i < groups.size(); ++i)
    {
        GroupRuntime &group = *groups[i];

        if (!reused[i])
        {
            const auto description = group.rwMem->describe();
            if (registry == nullptr
                || !registry->publish(group.name, group.key,
                                      group.rwMem->segmentSize(),
                                      description.layoutVersion))
            {
                error = "cannot publish device group '" + group.name
                        + "' to the registry";
                return false;
            }
        }

        try
        {
            startGroupSdo(group);
        }
        catch (const std::system_error &e)
        {
            error = "cannot start the SDO worker for device group '"
                    + group.name + "': " + e.what();
            return false;
        }
    }

    if (listenEnabled.load(std::memory_order_relaxed))
        startListen();

    startDebug("live topology update: " + std::to_string(groups.size())
               + " group(s) active");
    return true;
}

bool ECAdapter::loadEsiCatalog(std::string &error)
{
    esiCatalog = EsiCatalog{};
    esiAvailable = false;
    esiRequired = false;

    IniConfig ini;
    if (!loadConfigIni(ipcConfigPath, ini, error))
        return false;

    uint32_t required = 0;
    if (ini.has("esi", "required")
        && !ini.getUInt("esi", "required", required, error))
    {
        return false;
    }

    if (required > 1)
    {
        error = "[esi] required must be 0 or 1";
        return false;
    }
    esiRequired = required != 0;

    std::string path;
    if (ini.has("esi", "path")
        && !ini.getString("esi", "path", path, error))
    {
        return false;
    }

    if (path.empty())
    {
        if (esiRequired)
        {
            error = "[esi] required=1 but path is empty";
            return false;
        }
        return true;
    }

    std::string loadError;
    if (!esiCatalog.load(path, loadError))
    {
        // A missing/unreadable catalog is only fatal when the operator
        // declared it required; otherwise the old behavior is preserved.
        if (esiRequired)
        {
            error = loadError;
            return false;
        }

        std::fprintf(stderr,
                     "warning: ESI catalog '%s': %s; slave product codes "
                     "will not be validated\n",
                     path.c_str(), loadError.c_str());
        return true;
    }

    esiAvailable = true;
    startDebug("ESI catalog: " + std::to_string(esiCatalog.size())
               + " device(s) from '" + path + "'");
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
        return false;

    uint32_t strictSlave = 1;
    if (ini.has("global", "strict_slave_mode")
        && !ini.getUInt("global", "strict_slave_mode", strictSlave, error))
    {
        return false;
    }

    if (strictSlave > 1)
    {
        error = "[global] strict_slave_mode must be 0 or 1";
        return false;
    }

    cfg.strictSlaveMode = strictSlave != 0;

    startDebug(std::string("device validation: strict_slave_mode=")
               + (cfg.strictSlaveMode ? "1" : "0"));

    const bool manifestConfigured = ini.has("global", "device_config");

    std::string manifestPath = DEFAULT_DEVICE_CONFIG_PATH;
    if (manifestConfigured
        && !ini.getString("global", "device_config", manifestPath, error))
    {
        return false;
    }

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
            startDebug("device manifest '" + manifestPath
                       + "' not loaded: " + loadError);
        }
        return true;
    }

    deviceManifestAvailable = true;

    size_t enabledGroups = 0;
    for (const DeviceGroup &group : deviceManifest.groups())
    {
        if (group.enabled)
            ++enabledGroups;

        startDebug("device manifest '" + group.name + "': "
                   + (group.enabled ? "enabled" : "disabled")
                   + ", strict_complete="
                   + (group.strictComplete ? "true" : "false")
                   + ", expects " + std::to_string(group.totalSlaves())
                   + " slave(s)");
    }

    if (cfg.strictSlaveMode && enabledGroups == 0)
    {
        error = "[global] strict_slave_mode=1 but no device group is enabled "
                "in '" + manifestPath + "'";
        return false;
    }

    startDebug("device manifest: "
               + std::to_string(deviceManifest.groups().size())
               + " group(s), " + std::to_string(enabledGroups)
               + " enabled from '" + manifestPath + "'");
    return true;
}

bool ECAdapter::cyclicMailboxActive() const noexcept
{
    return sdoCyclicActive.load(std::memory_order_relaxed);
}

void ECAdapter::serviceSdoMailbox(
    const std::chrono::steady_clock::time_point cycleEnd)
{
    // Called by the PDO thread with the bus locked, immediately after
    // ecx_receive_processdata(), so the mailbox-status bytes in the process
    // image are current. This is SOEM's cyclic mailbox transport: it moves
    // the SDO request/response (and any unsolicited CoE traffic) in bounded
    // steps instead of letting SDO threads issue datagrams of their own.
    if (!cyclicMailboxActive())
        return;

    const auto guard = std::chrono::microseconds(cfg.sdoMailboxGuardUs);

    for (uint16_t op = 0; op < cfg.sdoMailboxOpsPerCycle; ++op)
    {
        if (std::chrono::steady_clock::now() + guard >= cycleEnd)
            break;

        ecx_mbxhandler(&bus.ctx, 0, 1);
    }
}

void ECAdapter::applyPdoOutputs(GroupRuntime &group)
{
    GCMServerRWMem *rw = group.rwMem.get();
    if (rw == nullptr || !rw->isOpen())
        return;

    GCMServerRWMem::PdoOutputFrame frame;

    // Bound the work per group and cycle so a burst of client commands cannot
    // starve the PDO exchange.
    for (int applied = 0; applied < 64 && rw->readPdoOutput(frame); ++applied)
    {
        if (frame.outputLength == 0)
            continue;

        for (const GroupSlave &member : group.members)
        {
            if (frame.slaveMask != 0 && member.slave <= 64
                && (frame.slaveMask
                    & (uint64_t{1} << (member.slave - 1))) == 0)
            {
                continue;
            }

            ec_slavet &sl = bus.ctx.slavelist[member.slave];
            if (sl.outputs == nullptr || sl.Obytes == 0)
                continue;

            if (static_cast<uint32_t>(member.outputOffset) + sl.Obytes
                > frame.outputLength)
            {
                continue;
            }

            std::memcpy(sl.outputs, frame.outputs + member.outputOffset,
                        sl.Obytes);
        }
    }
}

void ECAdapter::publishGroupPdo(GroupRuntime &group, const int wkc,
                                const int64_t timestampUs)
{
    GCMServerRWMem *rw = group.rwMem.get();
    if (rw == nullptr || !rw->isOpen())
        return;

    for (const GroupSlave &member : group.members)
    {
        const ec_slavet &sl = bus.ctx.slavelist[member.slave];

        if (sl.inputs != nullptr && sl.Ibytes > 0
            && static_cast<size_t>(member.inputOffset) + sl.Ibytes
                   <= group.inputImage.size())
        {
            std::memcpy(group.inputImage.data() + member.inputOffset,
                        sl.inputs, sl.Ibytes);
        }

        if (sl.outputs != nullptr && sl.Obytes > 0
            && static_cast<size_t>(member.outputOffset) + sl.Obytes
                   <= group.outputImage.size())
        {
            std::memcpy(group.outputImage.data() + member.outputOffset,
                        sl.outputs, sl.Obytes);
        }
    }

    if (!rw->publishPdo(timestampUs,
                        wkc < 0 ? 0u : static_cast<uint32_t>(wkc),
                        group.inputImage.data(), group.inputBytes,
                        group.outputImage.data(), group.outputBytes)
        && !group.publishWarned)
    {
        group.publishWarned = true;
        std::fprintf(stderr,
                     "PDO frame not published for device group '%s': "
                     "I=%u O=%u\n",
                     group.name.c_str(),
                     static_cast<unsigned>(group.inputBytes),
                     static_cast<unsigned>(group.outputBytes));
    }
}

void ECAdapter::startGroupSdo(GroupRuntime &group)
{
    if (group.sdoRunning.exchange(true, std::memory_order_relaxed))
        return;

    if (group.sdoThread.joinable())
        group.sdoThread.join();

    try
    {
        group.sdoThread = std::thread([this, &group] { sdoProc(group); });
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
        group.sdoThread.join();
}

void ECAdapter::sdoProc(GroupRuntime &group)
{
    while (group.sdoRunning.load(std::memory_order_relaxed))
    {
        bool handled = false;

        GCMServerRWMem *rw = group.rwMem.get();
        if (rw != nullptr && rw->isOpen())
        {
            GCMServerRWMem::SdoRequest request;
            uint64_t sequence = 0;

            if (rw->peekSdo(request, sequence))
            {
                GCMServerRWMem::SdoResponse response;
                response.requestSequence = sequence;
                response.slave           = request.slave;
                response.index           = request.index;
                response.subindex        = request.subindex;
                response.read            = request.read;

                int32_t status = -1;
                int32_t native = 0;

                const bool member = std::any_of(
                    group.members.begin(), group.members.end(),
                    [&](const GroupSlave &entry)
                    {
                        return entry.slave == request.slave;
                    });

                const ec_slavet *slave = nullptr;
                if (member && request.slave >= 1
                    && request.slave <= bus.ctx.slavecount)
                {
                    slave = &bus.ctx.slavelist[request.slave];
                }

                if (slave == nullptr
                    || request.dataLength
                           > GCMServerRWMem::MAX_SDO_DATA_BYTES
                    || slave->mbx_l < EC_MBX_MINSIZE)
                {
                    native = -EINVAL;
                }
                else
                {
                    // With the cyclic mailbox transport the PDO thread owns
                    // the bus and feeds this call through ecx_mbxhandler();
                    // the SDO thread only waits on the mailbox queue.
                    const bool cyclic =
                        cyclicMailboxActive()
                        && slave->mbxhandlerstate == ECT_MBXH_CYCLIC
                        && runtime.running.load(std::memory_order_relaxed);

                    const auto timeoutUs = static_cast<int>(
                        cyclic ? cfg.sdoCyclicTimeoutUs
                               : cfg.sdoBlockingTimeoutUs);

                    const auto t0 = std::chrono::steady_clock::now();

                    const auto transfer = [&]() -> int32_t
                    {
                        if (request.read != 0)
                        {
                            int size = static_cast<int>(
                                GCMServerRWMem::MAX_SDO_DATA_BYTES);
                            const int32_t rc = ecx_SDOread(
                                &bus.ctx, request.slave, request.index,
                                request.subindex,
                                request.completeAccess != 0, &size,
                                response.data, timeoutUs);
                            if (rc > 0)
                            {
                                status = 1;
                                response.dataLength =
                                    static_cast<uint16_t>(std::min(
                                        size, static_cast<int>(
                                            GCMServerRWMem::MAX_SDO_DATA_BYTES)));
                            }
                            return rc;
                        }

                        const int32_t rc = ecx_SDOwrite(
                            &bus.ctx, request.slave, request.index,
                            request.subindex,
                            request.completeAccess != 0,
                            request.dataLength, request.data, timeoutUs);
                        status = rc > 0 ? 1 : -1;
                        return rc;
                    };

                    if (cyclic)
                    {
                        native = transfer();
                    }
                    else
                    {
                        std::lock_guard<BusMutex> lock(bus.mtx);
                        native = transfer();
                    }

                    startDebug(
                        std::string("SDO ")
                        + (request.read ? "read" : "write")
                        + " group='" + group.name + "'"
                        + " seq=" + std::to_string(sequence)
                        + (cyclic ? " cyclic" : " blocking")
                        + " native=" + std::to_string(native)
                        + " elapsedUs=" + std::to_string(
                              std::chrono::duration_cast<std::chrono::microseconds>(
                                  std::chrono::steady_clock::now() - t0).count()));
                }

                response.status      = status;
                response.nativeCode  = native;
                response.timestampUs =
                    std::chrono::duration_cast<std::chrono::microseconds>(
                        std::chrono::steady_clock::now().time_since_epoch())
                        .count();

                rw->publishSdoResponse(response);
                rw->completeSdo(sequence, status, native);
                handled = true;
            }
        }

        if (!handled)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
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
        signature += std::to_string(info.slave) + ":"
                     + std::to_string(info.vendorId) + ":"
                     + std::to_string(info.productId) + ":"
                     + std::to_string(sl.eep_rev) + ":"
                     + info.name + ";";
    }

    const bool report = signature != lastValidationSignature;
    lastValidationSignature = signature;

    const auto setFailure = [&](const ErrorCode code,
                                const FaultDomain domain,
                                std::string detail,
                                std::string remedy) -> bool
    {
        deviceValidationCode = code;
        deviceValidationDomain = domain;
        deviceValidationError = std::move(detail);
        deviceValidationRemedy = std::move(remedy);
        return false;
    };

    // ---- per-slave identity ------------------------------------------------
    for (EcSlaveInfo &info : slaves)
    {
        const uint32_t actualRevision =
            bus.ctx.slavelist[info.slave].eep_rev;

        bool declared = false;

        if (isDexRobotVendor(info.vendorId) && esiAvailable)
        {
            const bool esiFamily = esiHasVendorFamily(esiCatalog,
                                                      info.vendorId);

            if (cfg.strictSlaveMode)
            {
                // Vendor family + ProductCode must agree; RevisionNo is
                // recorded but does not decide the match.
                const EsiDevice *device =
                    findEsiByProduct(esiCatalog, info.vendorId,
                                     info.productId);

                if (device != nullptr)
                {
                    info.deviceType     = device->typeName;
                    info.esiVendorId    = device->vendorId;
                    info.esiProductId   = device->productCode;
                    info.esiRevision    = device->revisionNo;
                    info.identityMapped = false;
                    info.declarationSource = "esi";
                    declared = true;

                    if (report)
                    {
                        const bool vendorAlias = device->vendorId != info.vendorId;
                        std::printf(
                            "EtherCAT slave %d: identity %s/%s/%s matched "
                            "ESI type '%s' (%s/%s/%s)%s\n",
                            info.slave,
                            toHex32(info.vendorId).c_str(),
                            toHex32(info.productId).c_str(),
                            toHex32(actualRevision).c_str(),
                            info.deviceType.c_str(),
                            toHex32(device->vendorId).c_str(),
                            toHex32(device->productCode).c_str(),
                            toHex32(device->revisionNo).c_str(),
                            vendorAlias ? " via vendor alias" : "");
                    }

                    if (report && device->revisionNo != actualRevision)
                    {
                        std::fprintf(
                            stderr,
                            "warning: slave %d: ESI RevisionNo=%s but "
                            "EEPROM revision=%s\n",
                            info.slave, toHex32(device->revisionNo).c_str(),
                            toHex32(actualRevision).c_str());
                    }
                }
                else if (esiFamily)
                {
                    std::string expected;
                    for (const EsiDevice &candidate : esiCatalog.devices())
                    {
                        if (!sameVendorFamily(candidate.vendorId,
                                              info.vendorId))
                        {
                            continue;
                        }

                        if (!expected.empty())
                            expected += ", ";
                        expected += toHex32(candidate.vendorId) + "/"
                                    + toHex32(candidate.productCode) + "/"
                                    + toHex32(candidate.revisionNo);
                        if (!candidate.typeName.empty())
                            expected += " (" + candidate.typeName + ")";
                    }

                    return setFailure(
                        ErrorCode::ERR_DEV_TYPE_MISMATCH,
                        FaultDomain::Device,
                        "slave " + std::to_string(info.slave)
                            + " SII name='" + info.name + "'"
                            + " EEPROM=" + toHex32(info.vendorId) + "/"
                            + toHex32(info.productId) + "/"
                            + toHex32(actualRevision)
                            + "; ESI expects " + expected,
                        "load the ESI XML that matches the connected device, "
                        "or set strict_slave_mode=0");
                }
                // No ESI description for this vendor: fall back to the
                // device manifest below.
            }
            else
            {
                const EsiMatch match = esiCatalog.match(
                    info.vendorId, info.productId, actualRevision, info.name);

                if (match.device != nullptr)
                {
                    info.deviceType     = match.device->typeName;
                    info.esiVendorId    = match.device->vendorId;
                    info.esiProductId   = match.device->productCode;
                    info.esiRevision    = match.device->revisionNo;
                    info.identityMapped = !match.exact;
                    info.declarationSource = "esi";
                    declared = true;

                    if (report)
                    {
                        if (match.exact)
                        {
                            std::printf(
                                "EtherCAT slave %d: identity %s/%s/%s "
                                "matches ESI type '%s'\n",
                                info.slave,
                                toHex32(info.vendorId).c_str(),
                                toHex32(info.productId).c_str(),
                                toHex32(actualRevision).c_str(),
                                info.deviceType.c_str());
                        }
                        else
                        {
                            std::printf(
                                "EtherCAT slave %d: EEPROM %s/%s/%s mapped "
                                "to ESI type '%s' (%s/%s/%s) by device name "
                                "'%s'\n",
                                info.slave,
                                toHex32(info.vendorId).c_str(),
                                toHex32(info.productId).c_str(),
                                toHex32(actualRevision).c_str(),
                                info.deviceType.c_str(),
                                toHex32(match.device->vendorId).c_str(),
                                toHex32(match.device->productCode).c_str(),
                                toHex32(match.device->revisionNo).c_str(),
                                info.name.c_str());
                        }
                    }

                    if (report && match.device->revisionNo != actualRevision)
                    {
                        std::fprintf(
                            stderr,
                            "warning: slave %d: ESI RevisionNo=%s but "
                            "EEPROM revision=%s\n",
                            info.slave, toHex32(match.device->revisionNo).c_str(),
                            toHex32(actualRevision).c_str());
                    }
                }
                else if (esiFamily)
                {
                    std::string expected;
                    for (const EsiDevice &candidate : esiCatalog.devices())
                    {
                        if (!sameVendorFamily(candidate.vendorId,
                                              info.vendorId))
                        {
                            continue;
                        }

                        if (!expected.empty())
                            expected += ", ";
                        expected += toHex32(candidate.vendorId) + "/"
                                    + toHex32(candidate.productCode) + "/"
                                    + toHex32(candidate.revisionNo);
                        if (!candidate.typeName.empty())
                            expected += " (" + candidate.typeName + ")";
                    }

                    return setFailure(
                        ErrorCode::ERR_DEV_TYPE_MISMATCH,
                        FaultDomain::Device,
                        "slave " + std::to_string(info.slave)
                            + " SII name='" + info.name + "'"
                            + " EEPROM=" + toHex32(info.vendorId) + "/"
                            + toHex32(info.productId) + "/"
                            + toHex32(actualRevision)
                            + "; ESI entries: " + expected,
                        "load the ESI XML that matches the connected device, "
                        "or set strict_slave_mode=0");
                }
            }
        }

        if (!declared)
        {
            // Vendors without an ESI (for example SEENPIN) are declared by
            // the device manifest, which also carries the expected counts.
            const DeviceSlaveSpec *spec =
                deviceManifestAvailable
                    ? findManifestSpec(deviceManifest, info,
                                       cfg.strictSlaveMode)
                    : nullptr;

            if (spec != nullptr)
            {
                const bool exactIdentity =
                    sameVendorFamily(spec->vendorId, info.vendorId)
                    && spec->productId == info.productId;

                info.deviceType     = spec->name;
                info.esiVendorId    = spec->vendorId;
                info.esiProductId   = spec->productId;
                info.esiRevision    = spec->revision;
                info.identityMapped = !exactIdentity;
                info.declarationSource = "manifest";
                declared = true;

                if (report)
                {
                    if (exactIdentity)
                    {
                        std::printf(
                            "EtherCAT slave %d: identity %s/%s/%s declared "
                            "by device manifest '%s' (%s/%s/%s)\n",
                            info.slave,
                            toHex32(info.vendorId).c_str(),
                            toHex32(info.productId).c_str(),
                            toHex32(actualRevision).c_str(),
                            info.deviceType.c_str(),
                            toHex32(spec->vendorId).c_str(),
                            toHex32(spec->productId).c_str(),
                            toHex32(spec->revision).c_str());
                    }
                    else
                    {
                        std::printf(
                            "EtherCAT slave %d: EEPROM %s/%s/%s mapped to "
                            "device manifest '%s' (%s/%s/%s) by device name "
                            "'%s'\n",
                            info.slave,
                            toHex32(info.vendorId).c_str(),
                            toHex32(info.productId).c_str(),
                            toHex32(actualRevision).c_str(),
                            info.deviceType.c_str(),
                            toHex32(spec->vendorId).c_str(),
                            toHex32(spec->productId).c_str(),
                            toHex32(spec->revision).c_str(),
                            info.name.c_str());
                    }
                }

                if (report && spec->revision != actualRevision)
                {
                    std::fprintf(
                        stderr,
                        "warning: slave %d: manifest revision=%s but EEPROM "
                        "revision=%s\n",
                        info.slave, toHex32(spec->revision).c_str(),
                        toHex32(actualRevision).c_str());
                }
            }
            else if (cfg.strictSlaveMode)
            {
                return setFailure(
                    ErrorCode::ERR_DEV_TYPE_MISMATCH,
                    FaultDomain::Configuration,
                    "slave " + std::to_string(info.slave)
                        + " SII name='" + info.name + "'"
                        + " EEPROM=" + toHex32(info.vendorId) + "/"
                        + toHex32(info.productId) + "/"
                        + toHex32(actualRevision)
                        + " has no devices.ini declaration",
                    "add the slave to device_config or set "
                    "strict_slave_mode=0");
            }
            else if (report
                     && std::find(declarationWarnedVendors.begin(),
                                  declarationWarnedVendors.end(),
                                  info.vendorId)
                            == declarationWarnedVendors.end())
            {
                declarationWarnedVendors.push_back(info.vendorId);
                std::fprintf(
                    stderr,
                    "warning: slave is not declared in devices.ini "
                    "(VID=%s, SII name '%s'); identity will not be validated\n",
                    toHex32(info.vendorId).c_str(), info.name.c_str());
            }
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
                if (findManifestSpec(deviceManifest, info,
                                     cfg.strictSlaveMode) == nullptr)
                {
                    std::fprintf(
                        stderr,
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
                continue;

            ++enabledGroups;

            const auto matched = matchGroupSlaves(group, slaves,
                                                  cfg.strictSlaveMode);
            size_t present = 0;
            size_t missing = 0;
            std::string missingDetail;

            for (size_t di = 0; di < group.slaves.size(); ++di)
            {
                present += matched[di];

                const DeviceSlaveSpec &spec = group.slaves[di];
                if (matched[di] >= spec.count)
                    continue;

                missing += spec.count - matched[di];

                char entry[192];
                std::snprintf(
                    entry, sizeof(entry), "%s (%s product %s) x%zu",
                    spec.name.empty() ? "unlisted" : spec.name.c_str(),
                    toHex32(spec.vendorId).c_str(),
                    toHex32(spec.productId).c_str(),
                    spec.count - matched[di]);

                if (!missingDetail.empty())
                    missingDetail += ", ";
                missingDetail += entry;
            }

            const size_t expected = group.totalSlaves();

            if (missing == 0)
            {
                ++readyGroups;

                if (report)
                {
                    std::printf(
                        "EtherCAT device group '%s': inventory complete "
                        "(%zu/%zu slaves)\n",
                        group.name.c_str(), present, expected);
                }
                continue;
            }

            anyMissing = true;

            if (!waitingDetail.empty())
                waitingDetail += "; ";
            waitingDetail += "group '" + group.name + "': "
                             + std::to_string(present) + "/"
                             + std::to_string(expected)
                             + " present, missing " + missingDetail;

            // A partial group may start only when it is not marked
            // strict_complete and at least one of its slaves is present.
            if (!group.strictComplete)
            {
                if (present > 0)
                {
                    ++readyGroups;

                    if (report)
                    {
                        std::fprintf(
                            stderr,
                            "warning: device group '%s': %zu/%zu slaves "
                            "present; continuing because strict_complete=false "
                            "(missing %s)\n",
                            group.name.c_str(), present, expected,
                            missingDetail.c_str());
                    }
                }
                else if (report)
                {
                    std::fprintf(
                        stderr,
                        "warning: device group '%s': no slaves present; "
                        "waiting for %s (strict_complete=false)\n",
                        group.name.c_str(), missingDetail.c_str());
                }
            }
            else if (report)
            {
                std::printf(
                    "EtherCAT device group '%s': %zu/%zu slaves present; "
                    "waiting for %s (strict_complete=true)\n",
                    group.name.c_str(), present, expected,
                    missingDetail.c_str());
            }
        }

        if (enabledGroups == 0)
        {
            deviceValidationWaiting = true;
            deviceValidationError = "no enabled device group";
            deviceValidationRemedy =
                "enable a [device-<name>] group in devices.ini";
            return false;
        }

        if (readyGroups == 0)
        {
            deviceValidationWaiting = true;
            deviceValidationError =
                "device inventory incomplete: " + waitingDetail;
            deviceValidationRemedy =
                "connect the missing slaves, enable/disable the right device "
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
        return true;

    if (ecx_init(&bus.ctx, interface_name.c_str()) <= 0)
    {
        error = "failed to open the EtherCAT interface '"
                + interface_name + "'";
        return false;
    }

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

    // ESI XML loading is intentionally disabled: devices.ini is the
    // declaration source. Keep the catalog empty so the ESI path stays
    // available for a future revision without influencing validation now.
    esiCatalog = EsiCatalog{};
    esiAvailable = false;
    esiRequired = false;

    if (interface_name.empty())
    {
        ErrorInfo info;
        info.code    = ErrorCode::ERR_INTERFACE_NOT_FOUND;
        info.domain  = FaultDomain::Configuration;
        info.stage   = ConnectStage::Init;
        info.message = "empty interface name";
        info.remedy  = "provide a valid EtherCAT interface name";
        errors.emplace(info);
        current_state = NOT_AVAILABLE;
        return false;
    }

    auto fail = [&](const ErrorCode code, const FaultDomain domain,
                    const ConnectStage stage, std::string message,
                    std::string detail = {}, std::string remedy = {}) -> bool
    {
        ErrorInfo info;
        info.code    = code;
        info.domain  = domain;
        info.stage   = stage;
        info.message = std::move(message);
        info.detail  = std::move(detail);
        info.remedy  = std::move(remedy);

        errors.emplace(info);
        reportFailure(info);

        teardownGroups();
        teardownBus();
        if (registry != nullptr)
        {
            registry->close();
            registry.reset();
        }

        current_state = NOT_AVAILABLE;
        return false;
    };

    // The main configuration file is mandatory. Built-in defaults are not a
    // substitute for an installed /etc/dexrobot/gcm4dr.ini.
    {
        const std::string configPath = ipcConfigPath.empty()
                                           ? std::string(DEFAULT_IPC_CONFIG_PATH)
                                           : ipcConfigPath;

        std::ifstream probe(configPath);
        if (!probe)
        {
            remindMissingConfig(configPath, ipcConfigPath.empty());
            return fail(
                ErrorCode::ERR_INTERNAL, FaultDomain::Configuration,
                ConnectStage::Init, "configuration file is required",
                "cannot open '" + configPath + "'",
                ipcConfigPath.empty()
                    ? "install /etc/dexrobot/gcm4dr.ini or pass --ipc-config"
                    : "pass --ipc-config with an existing configuration file");
        }
    }

    std::string error;

    if (!loadDeviceValidationConfig(error))
    {
        return fail(ErrorCode::ERR_INTERNAL, FaultDomain::Configuration,
                    ConnectStage::Init,
                    "invalid device validation configuration",
                    std::move(error),
                    "fix the [global] section or the device inventory file");
    }

    if (!loadIpcConfig(error))
    {
        return fail(ErrorCode::ERR_INTERNAL, FaultDomain::Configuration,
                    ConnectStage::Init, "invalid IPC configuration",
                    std::move(error),
                    "fix the [ipc]/[sdo] sections in the IPC config file");
    }

    if (!ensureBusOpen(error))
    {
        return fail(ErrorCode::ERR_INTERFACE_NOT_FOUND,
                    FaultDomain::Environment, ConnectStage::Init,
                    "failed to open the EtherCAT interface",
                    std::move(error),
                    "check the interface name and permissions");
    }

    const size_t reclaimed = GCMServerRWMem::reclaimStaleSegments();
    if (reclaimed > 0)
    {
        startDebug("reclaimed " + std::to_string(reclaimed)
                   + " stale IPC segment(s)");
    }

    registry = std::make_unique<GrcmRegistry>();
    if (!registry->open(true))
    {
        return fail(ErrorCode::ERR_INTERNAL, FaultDomain::Environment,
                    ConnectStage::Init,
                    "failed to create the device-group registry",
                    "GrcmRegistry::open failed",
                    "check System V shared memory limits (ipcs -m) and "
                    "stale segments");
    }

    supervisorRunning.store(true, std::memory_order_relaxed);

    try
    {
        supervisorThread = std::thread([this] { supervisorProc(); });
    }
    catch (const std::system_error &e)
    {
        supervisorRunning.store(false, std::memory_order_relaxed);
        return fail(ErrorCode::ERR_INTERNAL, FaultDomain::Environment,
                    ConnectStage::Init,
                    "failed to start the supervisor thread", e.what(),
                    "check process/thread limits");
    }

    current_state = NOT_READY;
    return true;
}

void ECAdapter::waitSupervisor()
{
    std::unique_lock lock(supervisorMtx);
    supervisorCv.wait_for(
        lock, std::chrono::milliseconds(100),
        [&]
        {
            return !supervisorRunning.load(std::memory_order_relaxed)
                   || stopRequestedNow();
        });
}

void ECAdapter::supervisorFailure(const ErrorCode code,
                                  const FaultDomain domain,
                                  std::string detail, std::string remedy)
{
    if (detail.empty())
        detail = "device is not ready";

    if (detail == lastSupervisorError)
        return;

    lastSupervisorError = detail;

    ErrorInfo info;
    info.code    = code;
    info.domain  = domain;
    info.stage   = ConnectStage::Identify;
    info.message = "EtherCAT device is not ready";
    info.detail  = std::move(detail);
    info.remedy  = std::move(remedy);

    errors.emplace(info);
    reportFailure(info);
    current_state = NOT_READY;
}

ECAdapter::ScanResult ECAdapter::scanAndValidate(std::string &error)
{
    slaves.clear();

    if (detectSlaveCount(&bus.ctx) <= 0)
        return ScanResult::NoSlaves;

    const int slaveCount = ecx_config_init(&bus.ctx);
    if (slaveCount <= 0)
        return ScanResult::NoSlaves;

    if (startDebugEnabled())
    {
        for (int s = 1; s <= slaveCount; ++s)
        {
            const ec_slavet &sl = bus.ctx.slavelist[s];
            startDebug("  slave " + std::to_string(s)
                       + ": vid=" + std::to_string(sl.eep_man)
                       + " pid=" + std::to_string(sl.eep_id)
                       + " name=" + std::string(sl.name)
                       + " I=" + std::to_string(sl.Ibytes)
                       + " O=" + std::to_string(sl.Obytes)
                       + " group=" + std::to_string(sl.group)
                       + " hasdc=" + std::to_string(sl.hasdc));
        }
    }

    collectTrustedSlaves(slaveCount);

    if (slaves.empty())
        return ScanResult::NoSlaves;

    if (!deviceValidation(bus))
    {
        error = deviceValidationError;
        if (deviceValidationWaiting)
            return ScanResult::Waiting;

        if (error.empty())
            error = "device validation failed";

        return ScanResult::Fatal;
    }

    if (deviceValidationIncomplete)
        return ScanResult::Incomplete;

    return ScanResult::Ready;
}

bool ECAdapter::groupsHealthy()
{
    if (groups.empty())
        return false;

    // While process data is running, the working counter is the cheap health
    // signal. Only read the slave states when it drops, and keep that bus
    // access under the bus mutex so it cannot overlap a PDO exchange.
    if (runtime.running.load(std::memory_order_relaxed)
        && runtime.lastWkc.load(std::memory_order_relaxed)
               >= bus.expectedWkc)
    {
        return true;
    }

    std::lock_guard<BusMutex> lock(bus.mtx);
    ecx_readstate(&bus.ctx);

    for (const auto &group : groups)
    {
        for (const GroupSlave &member : group->members)
        {
            if ((bus.ctx.slavelist[member.slave].state & 0x0F)
                != EC_STATE_OPERATIONAL)
            {
                return false;
            }
        }
    }

    if (runtime.running.load(std::memory_order_relaxed)
        && runtime.lastWkc.load(std::memory_order_relaxed)
               < bus.expectedWkc)
    {
        return false;
    }

    return true;
}

void ECAdapter::supervisorProc()
{
    bool active = false;
    auto nextTopologyCheck =
        std::chrono::steady_clock::now() + std::chrono::seconds(1);

    while (supervisorRunning.load(std::memory_order_relaxed))
    {
        if (stopRequestedNow())
            break;

        std::string error;

        if (!runtime.opened.load(std::memory_order_relaxed)
            && !ensureBusOpen(error))
        {
            supervisorFailure(ErrorCode::ERR_INTERFACE_NOT_FOUND,
                              FaultDomain::Environment, error,
                              "check the interface and permissions");
            waitSupervisor();
            continue;
        }

        if (!active)
        {
            const ScanResult result = scanAndValidate(error);

            if (result == ScanResult::NoSlaves
                || result == ScanResult::Waiting)
            {
                waitSupervisor();
                continue;
            }

            if (result == ScanResult::Fatal)
            {
                supervisorFailure(
                    deviceValidationCode, deviceValidationDomain,
                    deviceValidationError.empty() ? error
                                                  : deviceValidationError,
                    deviceValidationRemedy);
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
                supervisorFailure(ErrorCode::ERR_DEV_TYPE_MISMATCH,
                                  FaultDomain::Device, error,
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
            nextTopologyCheck =
                std::chrono::steady_clock::now() + std::chrono::seconds(1);
            startDebug("supervisor: device groups active");

            if (listenEnabled.load(std::memory_order_relaxed))
                startListen();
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
                nextTopologyCheck = now + std::chrono::seconds(1);

                int detected = 0;
                {
                    std::lock_guard<BusMutex> lock(bus.mtx);
                    uint16_t type = 0;
                    detected = ecx_BRD(&bus.ctx.port, 0x0000, ECT_REG_TYPE,
                                       sizeof(type), &type, EC_TIMEOUTRET);
                }

                if (detected > 0
                    && detected != bus.ctx.slavecount)
                {
                    startDebug(
                        "supervisor: slave count changed ("
                        + std::to_string(bus.ctx.slavecount) + " -> "
                        + std::to_string(detected) + "); rescanning");
                    topologyChanged = true;
                }
            }

            if (topologyChanged)
            {
                std::string liveError;
                if (!liveUpdateGroups(liveError))
                {
                    supervisorFailure(ErrorCode::ERR_DEV_TYPE_MISMATCH,
                                      FaultDomain::Device, liveError,
                                      "check the connected slaves and "
                                      "configuration");
                    teardownGroups();
                    teardownBus();
                    active = false;
                    unhealthyChecks = 0;
                    current_state = NOT_READY;
                }
                else
                {
                    unhealthyChecks = 0;
                    nextTopologyCheck =
                        std::chrono::steady_clock::now()
                        + std::chrono::seconds(1);
                }
            }
            else if (!groupsHealthy())
            {
                if (++unhealthyChecks >= 3)
                {
                    startDebug("supervisor: device groups unhealthy; "
                               "tearing down and rescanning");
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
        supervisorThread.join();

    teardownGroups();
    teardownBus();

    if (registry != nullptr)
    {
        registry->close();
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
        return;

    if (runtime.running.exchange(true, std::memory_order_relaxed))
        return;

    if (runtime.thread.joinable())
        runtime.thread.join();

    try
    {
        runtime.thread = std::thread([this] { pdoSyncProc(); });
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
        return;

    if (runtime.thread.joinable())
        runtime.thread.join();
}

bool ECAdapter::requestState(const uint16_t state, const ConnectStage stage, ErrorInfo* err)
{
    bus.ctx.slavelist[0].state = state;
    ecx_writestate(&bus.ctx, 0);

    const uint16_t actual = ecx_statecheck(&bus.ctx, 0, state, EC_TIMEOUTSTATE * 4);
    if ((actual & 0x0F) == state)
        return true;

    std::string detail = "target=" + toHexStr(state) + " slave0=" + toHexStr(actual);
    ecx_readstate(&bus.ctx);
    for (int s = 1; s <= bus.ctx.slavecount; ++s)
    {
        const ec_slavet& sl = bus.ctx.slavelist[s];
        if ((sl.state & 0x0F) != state)
        {
            detail += " slave" + std::to_string(s)
                    + "=" + toHexStr(sl.state)
                    + "/AL=" + toHexStr(sl.ALstatuscode);
        }
    }

    ErrorInfo info;
    info.code    = ErrorCode::ERR_STATE_TRANSITION_FAILED;
    info.domain  = FaultDomain::Device;
    info.stage   = stage;
    info.message = "state transition failed";
    info.detail  = std::move(detail);
    info.remedy  = "check AL status codes, slave power, and ESI/PDO configuration";

    errors.emplace(info);
    reportFailure(info);
    if (err) *err = info;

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
                break;

            cpuRelax();
        }

        if (!runtime.running.load(std::memory_order_relaxed))
            break;

        // Drop missed cycles instead of catching up.
        if (std::chrono::steady_clock::now() > nextPdoTime + cycle)
            nextPdoTime = std::chrono::steady_clock::now();

        int wkc = 0;
        int64_t timestampUs = 0;

        {
            std::lock_guard<BusMutex> lock(bus.mtx);

            // Apply client output commands for every active group before
            // sending. Each group segment is a multi-producer/single-consumer
            // ring; this thread is the only consumer.
            for (auto &group : groups)
                applyPdoOutputs(*group);

            // The mutex guards the SOEM context against the blocking SDO
            // fallback. In the cyclic-mailbox path the SDO threads never
            // touch the port, and serviceSdoMailbox() runs here.
            ecx_send_processdata(&bus.ctx);
            wkc = ecx_receive_processdata(&bus.ctx, EC_TIMEOUTRET);

            timestampUs = std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count();

            // Move the SDO mailbox with whatever time is left in this cycle.
            serviceSdoMailbox(nextPdoTime + cycle);

            // DC phase trim: slow proportional correction of the average send
            // phase. A residual offset remains when the host clock and the DC
            // reference clock have a frequency difference.
            if (cfg.dcSync)
            {
                int64_t phase = bus.ctx.DCtime % cycleNs;
                if (phase < 0)
                    phase += cycleNs;

                int64_t err = phase;
                if (err > cycleNs / 2)
                    err -= cycleNs;
                else if (err < -cycleNs / 2)
                    err += cycleNs;

                dcTrimNs = -err / 1000;
                if (dcTrimNs > 1000)
                    dcTrimNs = 1000;
                else if (dcTrimNs < -1000)
                    dcTrimNs = -1000;
            }
            else
            {
                dcTrimNs = 0;
            }
        }

        // The process image is stable until the next send, which only this
        // thread performs. Publish one compact frame per active group.
        for (auto &group : groups)
            publishGroupPdo(*group, wkc, timestampUs);

        runtime.lastWkc.store(static_cast<uint16_t>(wkc < 0 ? 0 : wkc),
                              std::memory_order_relaxed);
        runtime.pdoHealthy.store(
            wkc >= static_cast<int>(bus.expectedWkc),
            std::memory_order_relaxed);

        nextPdoTime += cycle + std::chrono::nanoseconds(dcTrimNs);
    }
}


}
