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
#include "cpu_utils.hxx"
#include "gcm_ipc.pb.h"

#include <cstdlib>

namespace DexRobot::EC
{

namespace
{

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
    bus.expectedWkc = 0;
    slaves.clear();
    untrusted_slaves.clear();

    closeSharedMemory();
}

bool ECAdapter::initSharedMemory()
{
    rwMem = std::make_unique<GCMServerRWMem>(GCMServerRWMem::kDefaultKey);
    if (!rwMem->open(true))
    {
        rwMem.reset();
        return false;
    }

    std::vector<GCMServerRWMem::SlaveLayout> layout;
    layout.reserve(static_cast<size_t>(bus.ctx.slavecount));

    for (int s = 1; s <= bus.ctx.slavecount
                    && layout.size() < GCMServerRWMem::kMaxSlaves; ++s)
    {
        const ec_slavet & sl = bus.ctx.slavelist[s];

        GCMServerRWMem::SlaveLayout entry;
        entry.slave = static_cast<uint16_t>(s);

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
    descriptor.set_key(description.key);
    descriptor.set_segment_size(description.segmentSize);

    auto *config = descriptor.mutable_config();
    config->set_pdo_queue_depth(description.config.pdoQueueDepth);
    config->set_sdo_queue_depth(description.config.sdoQueueDepth);
    config->set_sdo_response_queue_depth(description.config.sdoResponseQueueDepth);
    config->set_max_slaves(description.config.maxSlaves);
    config->set_pdo_input_bytes(description.config.pdoInputBytes);
    config->set_pdo_output_bytes(description.config.pdoOutputBytes);
    config->set_sdo_data_bytes(description.config.sdoDataBytes);

    descriptor.set_pdo_slot_stride(description.pdoSlotStride);
    descriptor.set_sdo_slot_stride(description.sdoSlotStride);
    descriptor.set_sdo_response_slot_stride(description.sdoResponseSlotStride);
    descriptor.set_pdo_frames_offset(description.pdoFramesOffset);
    descriptor.set_sdo_requests_offset(description.sdoRequestsOffset);
    descriptor.set_sdo_responses_offset(description.sdoResponsesOffset);

    std::string payload;
    if (!descriptor.SerializeToString(&payload)
        || !rwMem->publishDescriptor(payload.data(), payload.size())
        || !rwMem->publishRendezvous())
    {
        closeSharedMemory();
        return false;
    }

    pdoPublishWarned = false;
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

void ECAdapter::processSdoSlice(const std::chrono::steady_clock::time_point nextDeadline)
{
    if (rwMem == nullptr || !rwMem->isOpen())
        return;

    const auto now = std::chrono::steady_clock::now();

    // Do not start a transfer that cannot finish before the next PDO deadline.
    const auto remainingUs =
        std::chrono::duration_cast<std::chrono::microseconds>(nextDeadline - now).count();

    // The call itself may overrun the deadline by up to sdoTimeoutUs; it is
    // never allowed to start with less than the guard left in the cycle.
    if (remainingUs < static_cast<int64_t>(cfg.sdoGuardUs))
    {
        return;
    }

    if (now < sdoState.retryAt)
        return;

    GCMServerRWMem::SdoRequest request;
    uint64_t sequence = 0;

    if (!rwMem->peekSdo(request, sequence))
    {
        sdoState = SdoCycleState{};
        return;
    }

    if (sequence != sdoState.sequence)
    {
        sdoState.sequence = sequence;
        sdoState.attempts = 0;
    }

    GCMServerRWMem::SdoResponse response;
    response.requestSequence = sequence;
    response.slave           = request.slave;
    response.index           = request.index;
    response.subindex        = request.subindex;
    response.read            = request.read;

    int32_t status = -1;
    int32_t native = 0;

    if (request.slave < 1
        || request.slave > bus.ctx.slavecount
        || request.dataLength > GCMServerRWMem::kMaxSdoDataBytes)
    {
        native = -EINVAL;
    }
    else if (request.read != 0)
    {
        const auto t0 = std::chrono::steady_clock::now();
        int size = static_cast<int>(GCMServerRWMem::kMaxSdoDataBytes);
        native = ecx_SDOread(&bus.ctx, request.slave, request.index,
                             request.subindex,
                             request.completeAccess != 0,
                             &size, response.data,
                             static_cast<int>(cfg.sdoTimeoutUs));
        startDebug("SDO read seq=" + std::to_string(sequence)
                   + " native=" + std::to_string(native)
                   + " elapsedUs=" + std::to_string(
                         std::chrono::duration_cast<std::chrono::microseconds>(
                             std::chrono::steady_clock::now() - t0).count()));
        if (native > 0)
        {
            status = 1;
            response.dataLength = static_cast<uint16_t>(
                std::min(size, static_cast<int>(GCMServerRWMem::kMaxSdoDataBytes)));
        }
    }
    else
    {
        const auto t0 = std::chrono::steady_clock::now();
        native = ecx_SDOwrite(&bus.ctx, request.slave, request.index,
                              request.subindex,
                              request.completeAccess != 0,
                              request.dataLength, request.data,
                              static_cast<int>(cfg.sdoTimeoutUs));
        startDebug("SDO write seq=" + std::to_string(sequence)
                   + " native=" + std::to_string(native)
                   + " elapsedUs=" + std::to_string(
                         std::chrono::duration_cast<std::chrono::microseconds>(
                             std::chrono::steady_clock::now() - t0).count()));
        status = native > 0 ? 1 : -1;
    }

    if (std::chrono::steady_clock::now() > nextDeadline)
    {
        startDebug("SDO slice overran the PDO deadline by "
                   + std::to_string(
                         std::chrono::duration_cast<std::chrono::microseconds>(
                             std::chrono::steady_clock::now() - nextDeadline).count())
                   + " us");
    }

    // Only a mailbox timeout is worth retrying. An SDO abort (native 0) or an
    // invalid request is final.
    if (status != 1 && native == EC_TIMEOUT)
    {
        ++sdoState.attempts;
        if (sdoState.attempts < cfg.sdoMaxAttempts)
        {
            sdoState.retryAt = std::chrono::steady_clock::now()
                               + std::chrono::milliseconds(cfg.sdoRetryDelayMs);
            return;
        }
    }

    response.status      = status;
    response.nativeCode  = native;
    response.timestampUs =
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();

    // Publish the completion before marking the request done so a producer
    // that polls the request status can immediately find the response.
    rwMem->publishSdoResponse(response);
    rwMem->completeSdo(sequence, status, native);
    sdoState = SdoCycleState{};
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
                        "GCMServerRWMem/GCMServerControlServer startup failed",
                        "check System V shared memory limits (ipcs -m), stale segments "
                        "(ipcrm -M 0x47434D52), and the control socket path");
        }

        if (cfg.dcSync)
        {
            ecx_configdc(&bus.ctx);

            const uint32_t cycleNs = static_cast<uint32_t>(cfg.cycleUs) * 1000u;

            for (const EcSlaveInfo & info : slaves)
            {
                constexpr int32_t kSyncShiftNs = 200000;
                const ec_slavet& sl = bus.ctx.slavelist[info.slave];
                if (!sl.hasdc)
                {
                    continue;
                }

                ecx_dcsync0(&bus.ctx, info.slave, TRUE, cycleNs, kSyncShiftNs);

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
        constexpr int kOpMaxAttempts = 200;   // ~2 s with the 10 ms backoff
        bool allOp = false;

        for (int i = 0; i < kOpMaxAttempts; ++i)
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

        // This thread is the only owner of the SOEM context: no PDO/SDO
        // mutex is needed here anymore.
        ecx_send_processdata(&bus.ctx);
        wkc = ecx_receive_processdata(&bus.ctx, EC_TIMEOUTRET);

        timestampUs = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();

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
                             GCMServerRWMem::kMaxPdoInputBytes,
                             GCMServerRWMem::kMaxPdoOutputBytes);
            }
        }

        runtime.lastWkc.store(static_cast<uint16_t>(wkc < 0 ? 0 : wkc), std::memory_order_relaxed);
        runtime.pdoHealthy.store(wkc >= static_cast<int>(bus.expectedWkc),std::memory_order_relaxed);

        nextPdoTime += cycle + std::chrono::nanoseconds(dcTrimNs);

        // Run SDO only in the slack before the next deadline. The call is
        // bounded by cfg.sdoTimeoutUs, so a slow mailbox cannot stall the
        // control loop for more than one short slice.
        processSdoSlice(nextPdoTime);
    }
}

}
