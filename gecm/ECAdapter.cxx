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
#include <utility>

#include <cstdlib>

namespace DexRobot::EC
{

namespace
{

constexpr const char *DEFAULT_IPC_CONFIG_PATH = "/etc/dexrobot/gcm4dr.ini";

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

// Resolves the config path (empty = default) and loads the INI file. A
// missing default file is not an error: built-in defaults apply. A missing
// explicitly supplied file is an error.
bool loadConfigIni(const std::string &explicitPath, IniConfig &ini,
                   bool &present, std::string &error)
{
    const std::string path = explicitPath.empty()
                                 ? std::string(DEFAULT_IPC_CONFIG_PATH)
                                 : explicitPath;
    present = false;

    std::ifstream probe(path);
    if (!probe)
    {
        if (!explicitPath.empty())
        {
            error = "cannot open IPC config '" + path + "'";
            return false;
        }
        return true;
    }

    present = true;
    if (!ini.load(path, error))
    {
        error = "IPC config '" + path + "': " + error;
        return false;
    }

    return true;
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

void ECAdapter::signalSlaveScanStop()
{
    // std::promise::set_value() may be called only once.
    if (slaveScanSignalled.exchange(true, std::memory_order_acq_rel))
        return;

    std::lock_guard lock(scanMtx);

    if (!slaveScanFuture.valid())
        return;

    try
    {
        slaveScanPromise.set_value();
    }
    catch (const std::future_error &)
    {
        // No promise state to satisfy; the future is already satisfied.
    }
}

void ECAdapter::teardownBus()
{
    // The SDO worker uses the shared bus; stop it before teardown.
    stopSdoWorker();

    // start() and close() may both reach here around the same time.
    std::lock_guard lock(teardownMtx);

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

    closeSharedMemory();
}

bool ECAdapter::initSharedMemory()
{
    GCMServerRWMem::Config ipcConfig;
    std::string ipcError;

    IniConfig ini;
    bool present = false;
    if (!loadConfigIni(ipcConfigPath, ini, present, ipcError))
    {
        std::fprintf(stderr, "%s\n", ipcError.c_str());
        return false;
    }

    const std::string configPath = ipcConfigPath.empty()
                                       ? std::string(DEFAULT_IPC_CONFIG_PATH)
                                       : ipcConfigPath;

    if (!present)
    {
        startDebug("IPC config '" + configPath
                   + "' not found; using defaults");
    }
    else
    {
        const auto read = [&](const char *key, uint32_t &target)
        {
            return !ini.has("ipc", key)
                   || ini.getUInt("ipc", key, target, ipcError);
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
            std::fprintf(stderr, "IPC config '%s': %s\n",
                         configPath.c_str(), ipcError.c_str());
            return false;
        }

        // [sdo] controls how the PDO thread paces the SDO mailbox.
        const auto readSdo = [&](const char *key, uint32_t &target)
        {
            return !ini.has("sdo", key)
                   || ini.getUInt("sdo", key, target, ipcError);
        };

        uint32_t cyclic     = cfg.sdoCyclicMailbox ? 1u : 0u;
        uint32_t opsPerCycle = cfg.sdoMailboxOpsPerCycle;
        uint32_t guardUs    = cfg.sdoMailboxGuardUs;
        uint32_t cyclicUs   = cfg.sdoCyclicTimeoutUs;
        uint32_t blockingUs = cfg.sdoBlockingTimeoutUs;

        const bool sdoOk =
            readSdo("cyclic_mailbox", cyclic)
            && readSdo("mailbox_ops_per_cycle", opsPerCycle)
            && readSdo("mailbox_guard_us", guardUs)
            && readSdo("cyclic_timeout_us", cyclicUs)
            && readSdo("blocking_timeout_us", blockingUs);

        if (!sdoOk
            || cyclic > 1
            || opsPerCycle < 1 || opsPerCycle > 8
            || guardUs > 5000
            || cyclicUs < 1000 || cyclicUs > 1000000
            || blockingUs < 100 || blockingUs > 100000)
        {
            std::fprintf(stderr,
                         "IPC config '%s': invalid [sdo] section%s%s\n",
                         configPath.c_str(),
                         sdoOk ? "" : ": ", sdoOk ? "" : ipcError.c_str());
            return false;
        }

        cfg.sdoCyclicMailbox      = cyclic != 0;
        cfg.sdoMailboxOpsPerCycle = static_cast<uint16_t>(opsPerCycle);
        cfg.sdoMailboxGuardUs     = guardUs;
        cfg.sdoCyclicTimeoutUs    = cyclicUs;
        cfg.sdoBlockingTimeoutUs  = blockingUs;
    }

    if (!ipcConfig.validate(ipcError))
    {
        std::fprintf(stderr, "invalid IPC config: %s\n", ipcError.c_str());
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

    rwMem = std::make_unique<GCMServerRWMem>(GCMServerRWMem::DEFAULT_KEY,
                                             ipcConfig);
    if (!rwMem->open(true))
    {
        rwMem.reset();
        return false;
    }

    std::vector<GCMServerRWMem::SlaveLayout> layout;
    layout.reserve(static_cast<size_t>(bus.ctx.slavecount));

    for (int s = 1; s <= bus.ctx.slavecount
                    && layout.size() < GCMServerRWMem::MAX_SLAVES; ++s)
    {
        const ec_slavet & sl = bus.ctx.slavelist[s];

        GCMServerRWMem::SlaveLayout entry;
        entry.slave     = static_cast<uint16_t>(s);
        entry.vendorId  = sl.eep_man;
        entry.productId = sl.eep_id;
        entry.revision  = sl.eep_rev;

        if (sl.inputs != nullptr
            && sl.inputs >= bus.ioMap
            && sl.inputs + sl.Ibytes <= bus.ioMap + sizeof(bus.ioMap))
        {
            entry.inputOffset = static_cast<uint16_t>(sl.inputs - bus.ioMap);
            entry.inputLength = sl.Ibytes;
        }

        if (sl.outputs != nullptr
            && sl.outputs >= bus.ioMap
            && sl.outputs + sl.Obytes <= bus.ioMap + sizeof(bus.ioMap))
        {
            entry.outputOffset = static_cast<uint16_t>(sl.outputs - bus.ioMap);
            entry.outputLength = sl.Obytes;
        }

        layout.push_back(entry);
    }

    if (!rwMem->publishLayout(layout))
    {
        closeSharedMemory();
        return false;
    }

    const GCMServerRWMem::LayoutDescription description = rwMem->describe();

    dexrobot::ipc::SegmentDescriptor descriptor;
    descriptor.set_layout_version(description.layoutVersion);
    descriptor.set_abi_version(description.abiVersion);
    descriptor.set_data_layout_version(description.layoutVersion);
    descriptor.set_key(description.key);
    descriptor.set_segment_size(description.segmentSize);

    auto *config = descriptor.mutable_config();
    config->set_pdo_queue_depth(description.config.pdoQueueDepth);
    config->set_pdo_output_queue_depth(description.config.pdoOutputQueueDepth);
    config->set_sdo_queue_depth(description.config.sdoQueueDepth);
    config->set_sdo_response_queue_depth(description.config.sdoResponseQueueDepth);
    config->set_max_slaves(description.config.maxSlaves);
    config->set_pdo_input_bytes(description.config.pdoInputBytes);
    config->set_pdo_output_bytes(description.config.pdoOutputBytes);
    config->set_sdo_data_bytes(description.config.sdoDataBytes);
    config->set_pdo_layout_version(description.config.pdoLayoutVersion);
    config->set_sdo_layout_version(description.config.sdoLayoutVersion);
    config->set_slave_group_edition(description.config.slaveGroupEdition);

    descriptor.set_pdo_slot_stride(description.pdoSlotStride);
    descriptor.set_pdo_output_slot_stride(description.pdoOutputSlotStride);
    descriptor.set_sdo_slot_stride(description.sdoSlotStride);
    descriptor.set_sdo_response_slot_stride(description.sdoResponseSlotStride);
    descriptor.set_pdo_frames_offset(description.pdoFramesOffset);
    descriptor.set_pdo_output_offset(description.pdoOutputOffset);
    descriptor.set_sdo_requests_offset(description.sdoRequestsOffset);
    descriptor.set_sdo_responses_offset(description.sdoResponsesOffset);
    descriptor.set_pdo_output_depth(description.config.pdoOutputQueueDepth);

    for (const GCMServerRWMem::SlaveLayout & slave : layout)
    {
        auto * entry = descriptor.add_slaves();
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
        }
    }

    std::string payload;
    if (!descriptor.SerializeToString(&payload)
        || !rwMem->publishDescriptor(payload.data(), payload.size()))
    {
        closeSharedMemory();
        return false;
    }

    pdoPublishWarned = false;
    return true;
}

bool ECAdapter::loadEsiCatalog(std::string &error)
{
    esiCatalog = EsiCatalog{};
    esiAvailable = false;
    esiRequired = false;

    IniConfig ini;
    bool present = false;
    if (!loadConfigIni(ipcConfigPath, ini, present, error))
        return false;

    // No config file: identity validation stays off.
    if (!present)
        return true;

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

void ECAdapter::closeSharedMemory()
{
    if (rwMem != nullptr)
    {
        rwMem->close();
        rwMem.reset();
    }
}

void ECAdapter::applyPdoOutputs()
{
    if (rwMem == nullptr || !rwMem->isOpen())
        return;

    GCMServerRWMem::PdoOutputFrame frame;

    // Bound the work per cycle so a burst of client commands cannot starve
    // the PDO exchange.
    for (int applied = 0; applied < 64 && rwMem->readPdoOutput(frame); ++applied)
    {
        if (frame.outputLength == 0)
            continue;

        for (int s = 1; s <= bus.ctx.slavecount; ++s)
        {
            if (frame.slaveMask != 0 && s <= 64
                && (frame.slaveMask & (uint64_t{1} << (s - 1))) == 0)
            {
                continue;
            }

            ec_slavet & sl = bus.ctx.slavelist[s];
            if (sl.outputs == nullptr || sl.Obytes == 0)
                continue;

            const auto offset = static_cast<size_t>(sl.outputs - bus.ioMap);
            if (offset + sl.Obytes > frame.outputLength)
                continue;

            std::memcpy(sl.outputs, frame.outputs + offset, sl.Obytes);
        }
    }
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
    // steps instead of letting the SDO thread issue datagrams of its own.
    if (!cyclicMailboxActive())
        return;

    const auto guard = std::chrono::microseconds(cfg.sdoMailboxGuardUs);

    for (uint16_t op = 0; op < cfg.sdoMailboxOpsPerCycle; ++op)
    {
        // Every mailbox step is a normal EtherCAT datagram. Stop early when
        // the next PDO slot is close enough that the step would push the
        // process-data send past its deadline.
        if (std::chrono::steady_clock::now() + guard >= cycleEnd)
            break;

        ecx_mbxhandler(&bus.ctx, 0, 1);
    }
}

void ECAdapter::startSdoWorker()
{
    if (sdoRunning.exchange(true, std::memory_order_relaxed))
        return;

    if (sdoThread.joinable())
        sdoThread.join();

    sdoThread = std::thread([this] { sdoProc(); });
}

void ECAdapter::stopSdoWorker()
{
    sdoRunning.store(false, std::memory_order_relaxed);

    if (sdoThread.joinable())
        sdoThread.join();
}

void ECAdapter::sdoProc()
{
    while (sdoRunning.load(std::memory_order_relaxed))
    {
        bool handled = false;

        if (rwMem != nullptr && rwMem->isOpen())
        {
            GCMServerRWMem::SdoRequest request;
            uint64_t sequence = 0;

            if (rwMem->peekSdo(request, sequence))
            {
                GCMServerRWMem::SdoResponse response;
                response.requestSequence = sequence;
                response.slave           = request.slave;
                response.index           = request.index;
                response.subindex        = request.subindex;
                response.read            = request.read;

                int32_t status = -1;
                int32_t native = 0;

                const ec_slavet *slave = nullptr;
                if (request.slave >= 1 && request.slave <= bus.ctx.slavecount)
                    slave = &bus.ctx.slavelist[request.slave];

                if (slave == nullptr
                    || request.dataLength > GCMServerRWMem::MAX_SDO_DATA_BYTES
                    || slave->mbx_l < EC_MBX_MINSIZE)
                {
                    native = -EINVAL;
                }
                else
                {
                    // With the cyclic mailbox transport the PDO thread owns
                    // the bus and feeds this call through ecx_mbxhandler();
                    // the SDO thread only waits on the mailbox queue. It
                    // therefore takes no bus mutex, and PDO keeps its cycle.
                    // Segmented transfers are fine: every request/response
                    // exchange is sliced across PDO cycles.
                    //
                    // Without that transport (or while PDO is not running)
                    // fall back to one blocking exchange under the bus mutex,
                    // bounded by the short blocking timeout.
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
                                request.subindex, request.completeAccess != 0,
                                &size, response.data, timeoutUs);
                            if (rc > 0)
                            {
                                status = 1;
                                response.dataLength = static_cast<uint16_t>(
                                    std::min(size, static_cast<int>(
                                        GCMServerRWMem::MAX_SDO_DATA_BYTES)));
                            }
                            return rc;
                        }

                        const int32_t rc = ecx_SDOwrite(
                            &bus.ctx, request.slave, request.index,
                            request.subindex, request.completeAccess != 0,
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

                    startDebug(std::string("SDO ")
                               + (request.read ? "read" : "write")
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
                        std::chrono::steady_clock::now().time_since_epoch()).count();

                // Publish the completion before marking the request done so a
                // blocking client can find the response as soon as it wakes.
                rwMem->publishSdoResponse(response);
                rwMem->completeSdo(sequence, status, native);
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

bool ECAdapter::start()
{
    close();
    errors.clear();

    // close() above requests a stop; this call starts a new scan.
    stopRequested.store(false, std::memory_order_relaxed);

    // From here on close() must not touch the bus: this thread owns it and
    // will tear it down when it observes the stop.
    scanning.store(true, std::memory_order_release);

    if (interface_name.empty())
    {
        scanning.store(false, std::memory_order_release);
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

    auto fail = [&](const ErrorCode code, const FaultDomain domain, const ConnectStage stage,
                    std::string message, std::string detail = {}, std::string remedy = {}) -> bool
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

        // Called from start(): tear the bus down here. Going through close()
        // would defer to the scanning thread, which is this thread.
        scanning.store(false, std::memory_order_release);
        teardownBus();
        current_state = NOT_AVAILABLE;

        return false;
    };

    std::string esiError;
    if (!loadEsiCatalog(esiError))
    {
        return fail(ErrorCode::ERR_INTERNAL, FaultDomain::Configuration,
                    ConnectStage::Init, "invalid ESI configuration",
                    std::move(esiError),
                    "fix the [esi] section in the IPC config file");
    }

    if (ecx_init(&bus.ctx, interface_name.c_str()) <= 0)
    {
        return fail(ErrorCode::ERR_INTERFACE_NOT_FOUND, FaultDomain::Environment, ConnectStage::Init,
                    "failed to open the EtherCAT interface",
                    "ecx_init(" + interface_name + ") <= 0",
                    "check the interface name, run as administrator/root, and verify Npcap/libpcap");
    }

    runtime.opened.store(true, std::memory_order_relaxed);
    startDebug("ecx_init ok");

    int slaveCount = 0;
    slaves.clear();
    untrusted_slaves.clear();

    {
        std::lock_guard lock(scanMtx);
        slaveScanPromise = std::promise<void>();
        slaveScanFuture = slaveScanPromise.get_future();
        slaveScanSignalled.store(false, std::memory_order_relaxed);
    }

    std::printf("Waiting for EtherCAT slave devices to establish connection......\n");

    // Warn at most once per vendor across scan retries.
    std::vector<uint32_t> esiWarnedVendors;

    do {
        if (stopRequestedNow())
            break;

        if (detectSlaveCount(&bus.ctx) > 0)
        {
            slaveCount = ecx_config_init(&bus.ctx);
        }

        startDebug("config_init slaveCount=" + std::to_string(slaveCount));

        if (startDebugEnabled())
        {
            for (int s = 1; s <= slaveCount; ++s)
            {
                const ec_slavet & sl = bus.ctx.slavelist[s];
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

        if (slaveCount <= 0)
        {
            slaveCount = 0;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }

        for (int s = 1; s <= slaveCount; ++s)
        {
            const ec_slavet& sl = bus.ctx.slavelist[s];
            if (sl.eep_man != static_cast<uint32_t>(TRUSTED_EC_VID::DEX_ROBOT)
                && sl.eep_man != static_cast<uint32_t>(TRUSTED_EC_VID::SEEN_PIN))
            {
                const auto it = std::find_if(untrusted_slaves.begin(),
                    untrusted_slaves.end(),
                    [&](const uint32_t & vid) ->bool {
                        return vid == sl.eep_man;
                    });

                if (it == untrusted_slaves.end())
                {
                    untrusted_slaves.push_back(sl.eep_man);
                    std::printf("EtherCAT slave node of untrusted supplier(VID=0x%08x) is detected.\n", sl.eep_man);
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

            // DexRobot devices carry a ProductCode in their ESI description.
            // Validate the EEPROM identity against it and record the <Type>
            // name and RevisionNo for the shared-memory descriptor.
            if (sl.eep_man == static_cast<uint32_t>(TRUSTED_EC_VID::DEX_ROBOT))
            {
                const EsiMatch match =
                    esiAvailable
                        ? esiCatalog.match(sl.eep_man, sl.eep_id, sl.eep_rev,
                                           sl.name)
                        : EsiMatch{};

                if (match.device != nullptr)
                {
                    info.deviceType     = match.device->typeName;
                    info.esiVendorId    = match.device->vendorId;
                    info.esiProductId   = match.device->productCode;
                    info.esiRevision    = match.device->revisionNo;
                    info.identityMapped = !match.exact;

                    if (match.exact)
                    {
                        std::printf(
                            "EtherCAT slave %d: identity %s/%s/%s matches "
                            "ESI type '%s'\n",
                            s, toHex32(sl.eep_man).c_str(),
                            toHex32(sl.eep_id).c_str(),
                            toHex32(sl.eep_rev).c_str(),
                            info.deviceType.c_str());
                    }
                    else
                    {
                        std::printf(
                            "EtherCAT slave %d: EEPROM %s/%s/%s mapped to ESI "
                            "type '%s' (%s/%s/%s) by device name '%s'\n",
                            s, toHex32(sl.eep_man).c_str(),
                            toHex32(sl.eep_id).c_str(),
                            toHex32(sl.eep_rev).c_str(),
                            info.deviceType.c_str(),
                            toHex32(match.device->vendorId).c_str(),
                            toHex32(match.device->productCode).c_str(),
                            toHex32(match.device->revisionNo).c_str(),
                            sl.name);

                        if (match.device->revisionNo != sl.eep_rev)
                        {
                            std::fprintf(
                                stderr,
                                "warning: slave %d: mapped ESI RevisionNo=%s "
                                "but EEPROM revision=%s\n",
                                s, toHex32(match.device->revisionNo).c_str(),
                                toHex32(sl.eep_rev).c_str());
                        }
                    }
                }
                else if (esiAvailable && esiCatalog.hasVendor(sl.eep_man))
                {
                    std::string expected;
                    for (const EsiDevice &candidate : esiCatalog.devices())
                    {
                        if (!expected.empty())
                            expected += ", ";
                        expected += toHex32(candidate.vendorId) + "/"
                                    + toHex32(candidate.productCode) + "/"
                                    + toHex32(candidate.revisionNo);
                        if (!candidate.typeName.empty())
                            expected += " (" + candidate.typeName + ")";
                    }

                    return fail(
                        ErrorCode::ERR_DEV_TYPE_MISMATCH, FaultDomain::Device,
                        ConnectStage::Identify,
                        "EtherCAT slave identity does not match any ESI",
                        "slave " + std::to_string(s)
                            + " SII name='" + std::string(sl.name) + "'"
                            + " EEPROM=" + toHex32(sl.eep_man) + "/"
                            + toHex32(sl.eep_id) + "/"
                            + toHex32(sl.eep_rev)
                            + "; ESI entries: " + expected,
                        "load the ESI XML that matches the connected device, "
                        "or replace the slave");
                }
                else if (esiRequired)
                {
                    return fail(
                        ErrorCode::ERR_DEV_TYPE_MISMATCH,
                        FaultDomain::Configuration, ConnectStage::Identify,
                        "no ESI description for this EtherCAT vendor",
                        "slave " + std::to_string(s)
                            + " SII name='" + std::string(sl.name) + "'"
                            + " EEPROM=" + toHex32(sl.eep_man) + "/"
                            + toHex32(sl.eep_id) + "/"
                            + toHex32(sl.eep_rev),
                        "install the vendor ESI XML under the [esi] path");
                }
                else if (std::find(esiWarnedVendors.begin(),
                                   esiWarnedVendors.end(),
                                   sl.eep_man) == esiWarnedVendors.end())
                {
                    esiWarnedVendors.push_back(sl.eep_man);
                    std::fprintf(
                        stderr,
                        "warning: no ESI description for VID=%s (SII name "
                        "'%s'); identity will not be validated\n",
                        toHex32(sl.eep_man).c_str(), sl.name);
                }
            }

            bus.ctx.slavelist[s].group = 0;

            slaves.push_back(std::move(info));
        }

        /// TODO: Need to add some validation process to confirm connected slave nodes
        /// are legal, instead of just empty() validation
        if (slaves.empty())
        {
            slaveCount = 0;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }

        if (const int mapSize = ecx_config_map_group(&bus.ctx, bus.ioMap, 0)
            ; mapSize <= 0 || mapSize > static_cast<int>(sizeof(bus.ioMap)))
        {
            return fail(ErrorCode::ERR_INTERNAL, FaultDomain::Sdk, ConnectStage::ConfigMap,
                        "PDO mapping failed",
                        "ecx_config_map_group size=" + std::to_string(mapSize),
                        "capture logs and report the SOEM mapping size");
        }

        bus.expectedWkc = static_cast<uint16_t>(bus.ctx.grouplist[0].outputsWKC * 2
                                               + bus.ctx.grouplist[0].inputsWKC);
        startDebug("config_map ok, expectedWkc=" + std::to_string(bus.expectedWkc)
                   + ", mapped=" + std::to_string(slaves.size())
                   + ", groupI=" + std::to_string(bus.ctx.grouplist[0].Ibytes)
                   + ", groupO=" + std::to_string(bus.ctx.grouplist[0].Obytes));

        if (startDebugEnabled())
        {
            for (const EcSlaveInfo & info : slaves)
            {
                const ec_slavet & sl = bus.ctx.slavelist[info.slave];
                startDebug("  mapped slave " + std::to_string(info.slave)
                           + ": I=" + std::to_string(sl.Ibytes)
                           + " O=" + std::to_string(sl.Obytes));
            }
        }

        if (!initSharedMemory())
        {
            return fail(ErrorCode::ERR_INTERNAL, FaultDomain::Environment, ConnectStage::ConfigMap,
                        "failed to initialize the shared-memory IPC service",
                        "GCMServerRWMem startup failed",
                        "check System V shared memory limits (ipcs -m) and stale "
                        "segments (ipcrm -M 0x6E406BC0)");
        }

        // Put every slave with a usable mailbox on SOEM's cyclic mailbox
        // transport. The PDO thread then feeds the mailbox from
        // pdoSyncProc() in bounded steps, and the SDO thread only waits for
        // a response instead of owning the bus. Slaves that cannot use it
        // keep the blocking fallback in sdoProc().
        //
        // Runs after initSharedMemory() because that is where the [sdo]
        // section of the INI file is loaded.
        int cyclicSlaves = 0;
        if (cfg.sdoCyclicMailbox)
        {
            for (int s = 1; s <= bus.ctx.slavecount; ++s)
            {
                const ec_slavet &sl = bus.ctx.slavelist[s];
                if (sl.mbx_l >= EC_MBX_MINSIZE
                    && ecx_slavembxcyclic(&bus.ctx,
                                          static_cast<uint16_t>(s)) > 0)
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

            for (const EcSlaveInfo & info : slaves)
            {
                constexpr int32_t SYNC_SHIFT_NS = 200000;
                const ec_slavet& sl = bus.ctx.slavelist[info.slave];
                if (!sl.hasdc)
                {
                    continue;
                }

                ecx_dcsync0(&bus.ctx, info.slave, TRUE, cycleNs, SYNC_SHIFT_NS);

#ifdef _DEBUG
                std::printf("DC slave%u hasdc=%d name=%s active=%d cycle=%d shift=%d\n",
                            info.slave,
                            static_cast<int>(sl.hasdc),
                            sl.name,
                            static_cast<int>(sl.DCactive),
                            static_cast<int>(sl.DCcycle),
                            static_cast<int>(sl.DCshift));
#endif
            }
        }

        if (!requestState(EC_STATE_SAFE_OP, ConnectStage::SafeOp, nullptr))
        {
            scanning.store(false, std::memory_order_release);
            teardownBus();
            current_state = NOT_AVAILABLE;
            return false;
        }
        startDebug("SAFE_OP reached");

        ecx_send_processdata(&bus.ctx);
        ecx_receive_processdata(&bus.ctx, EC_TIMEOUTRET);

        // A broadcast write can be acknowledged by only part of the chain
        // (opWkc below the slave count), leaving some slaves in SAFE_OP. The
        // request therefore has to be re-asserted until they all transition.
        constexpr int OP_MAX_ATTEMPTS = 200;   // ~2 s with the 10 ms backoff
        bool allOp = false;

        for (int i = 0; i < OP_MAX_ATTEMPTS; ++i)
        {
            bus.ctx.slavelist[0].state = EC_STATE_OPERATIONAL;
            const int opWkc = ecx_writestate(&bus.ctx, 0);

            ecx_send_processdata(&bus.ctx);
            const int wkc = ecx_receive_processdata(&bus.ctx, EC_TIMEOUTRET);
            runtime.lastWkc.store(static_cast<uint16_t>(wkc < 0 ? 0 : wkc), std::memory_order_relaxed);

            ecx_readstate(&bus.ctx);

            allOp = true;
            for (int s = 1; s <= bus.ctx.slavecount; ++s)
            {
                allOp = allOp
                        && ((bus.ctx.slavelist[s].state & 0x0F) == EC_STATE_OPERATIONAL);
            }
            for (EcSlaveInfo & info : slaves)
            {
                info.op = ((bus.ctx.slavelist[info.slave].state & 0x0F) == EC_STATE_OPERATIONAL);
            }

            if (startDebugEnabled())
            {
                std::string states;
                for (int s = 1; s <= bus.ctx.slavecount; ++s)
                {
                    const ec_slavet& sl = bus.ctx.slavelist[s];
                    states += " s" + std::to_string(s)
                            + "=" + toHexStr(sl.state)
                            + "/AL=" + toHexStr(sl.ALstatuscode);
                }
                startDebug("OP attempt " + std::to_string(i)
                           + " wkc=" + std::to_string(wkc)
                           + "/" + std::to_string(bus.expectedWkc)
                           + " opWriteWkc=" + std::to_string(opWkc) + ":" + states);
            }

            if (allOp)
                break;

            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }

        if (!allOp)
        {
            std::string detail;
            for (int s = 1; s <= bus.ctx.slavecount; ++s)
            {
                const ec_slavet& sl = bus.ctx.slavelist[s];
                detail += " slave" + std::to_string(s)
                        + " state=" + toHexStr(sl.state)
                        + " AL=" + toHexStr(sl.ALstatuscode);
            }

            return fail(ErrorCode::ERR_STATE_TRANSITION_FAILED, FaultDomain::Device, ConnectStage::Op,
                        "not all slaves reached OPERATIONAL", std::move(detail),
                        "check AL status codes, slave power, and ESI/PDO configuration");
        }
    } while (slaveCount <= 0
             && !stopRequestedNow()
             && slaveScanFuture.wait_for(std::chrono::milliseconds(100))
                == std::future_status::timeout);

    scanning.store(false, std::memory_order_release);

    // close()/signal raced with a successful scan: honour the stop and leave
    // the bus in a clean state.
    if (stopRequestedNow())
    {
        teardownBus();
        current_state = CLOSED;
        return false;
    }

    ecx_readstate(&bus.ctx);
    errors.clear();
    runtime.pdoHealthy.store(runtime.lastWkc.load() >= bus.expectedWkc, std::memory_order_relaxed);
    startSdoWorker();
    current_state = READY;
    return true;
}

bool ECAdapter::close()
{
    // Wakes a start() that is waiting for slaves, and makes the scan exit at
    // its next check even if it is not currently blocked on the future.
    stopRequested.store(true, std::memory_order_relaxed);
    signalSlaveScanStop();

    stopListen();

    // start() owns the bus while scanning; it tears down as soon as it sees
    // the stop. Touching the bus from here would race with it.
    if (scanning.load(std::memory_order_acquire))
        return true;

    teardownBus();

    this->current_state = CLOSED;
    return true;
}

void ECAdapter::listen(bool enable)
{
    if (enable)
        startListen();
    else
        stopListen();
}

bool ECAdapter::isListening() const
{
    return runtime.running.load(std::memory_order_relaxed);
}

void ECAdapter::startListen()
{
    if (!runtime.opened.load(std::memory_order_relaxed))
        return;

    if (runtime.running.exchange(true, std::memory_order_relaxed))
        return;

    if (runtime.thread.joinable())
        runtime.thread.join();

    runtime.thread = std::thread([this] { pdoSyncProc(); });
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
    const auto cycle = std::chrono::microseconds(cycleUs);          //cycle -> us
    const int64_t cycleNs = static_cast<int64_t>(cycleUs) * 1000;   //cycle -> ns

    auto nextPdoTime = std::chrono::steady_clock::now() + cycle;    //send time of first time
    int64_t dcTrimNs = 0;

    while (runtime.running.load(std::memory_order_relaxed))
    {
        // Busy-wait instead of sleep_until:
        // otherwise, the Windows timer granularity(~1.5 ms) will drops the loop far below the configured rate.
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

            // Apply client output commands to the slave process image before
            // sending. This is a multi-producer/single-consumer ring; the PDO
            // thread is the only consumer and never blocks on the producer mutex.
            applyPdoOutputs();

            // The mutex guards the SOEM context against the blocking SDO
            // fallback. In the normal cyclic-mailbox path the SDO thread
            // never touches the port, and serviceSdoMailbox() runs here.
            ecx_send_processdata(&bus.ctx);
            wkc = ecx_receive_processdata(&bus.ctx, EC_TIMEOUTRET);

            timestampUs = std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count();

            // Move the SDO mailbox with whatever time is left in this cycle.
            // Bounded by sdoMailboxOpsPerCycle and the guard before the next
            // process-data send; the SDO thread never touches the bus.
            serviceSdoMailbox(nextPdoTime + cycle);

            // DC phase trim: slow proportional correction of the average send phase,
            // but a residual offset remains when the host clock and the DC reference clock have a frequency difference.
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
        // thread performs.
        if (rwMem != nullptr && rwMem->isOpen())
        {
            const auto * inputs  = bus.ctx.grouplist[0].inputs;
            const auto * outputs = bus.ctx.grouplist[0].outputs;

            if (!rwMem->publishPdo(timestampUs,
                                   wkc < 0 ? 0u : static_cast<uint32_t>(wkc),
                                   inputs,
                                   static_cast<uint16_t>(bus.ctx.grouplist[0].Ibytes),
                                   outputs,
                                   static_cast<uint16_t>(bus.ctx.grouplist[0].Obytes))
                && !pdoPublishWarned)
            {
                pdoPublishWarned = true;
                std::fprintf(stderr,
                             "PDO frame not published: I=%d O=%d; shared-memory "
                             "limits are I=%u O=%u\n",
                             bus.ctx.grouplist[0].Ibytes,
                             bus.ctx.grouplist[0].Obytes,
                             GCMServerRWMem::MAX_PDO_INPUT_BYTES,
                             GCMServerRWMem::MAX_PDO_OUTPUT_BYTES);
            }
        }

        runtime.lastWkc.store(static_cast<uint16_t>(wkc < 0 ? 0 : wkc), std::memory_order_relaxed);
        runtime.pdoHealthy.store(wkc >= static_cast<int>(bus.expectedWkc),std::memory_order_relaxed);

        nextPdoTime += cycle + std::chrono::nanoseconds(dcTrimNs);
    }
}

}
