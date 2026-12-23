/**
 * Copyright (C) 2025 - 2027 DexRobot CO., LTD. China
 *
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
#ifdef _WIN32
// The bundled legacy pcap headers define this C keyword as a macro.
#ifdef inline
#undef inline
#endif
#endif

#include "platform_ipc.hxx"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <set>
#include <thread>
#include <vector>

#include "typedefs.hxx"
#include "ectypes.hxx"
#include "DeviceManifest.hxx"
#include "PdoOutputLimits.hxx"
#include "GrcmIpcConfig.hxx"
#include "GrcmRegistry.hxx"
#include "grcm_ipc.h"
#include "IConnAdapter.hxx"
#include "ConnInterfaceContainer.hxx"

namespace DexRobot
{
class GCMServerRWMem;
}

namespace DexRobot::EC
{

class ECAdapter final : public IConnAdapter
{
    friend class SecureRulesServiceTest;

  public:
    using PTR = std::shared_ptr<ECAdapter>;

  private:
    // One slave inside one device-group segment. Offsets are group-local.
    struct GroupSlave
    {
        uint16_t slave = 0;        // global SOEM slave index
        uint16_t inputOffset = 0;  // offset into the group's input image
        uint16_t outputOffset = 0; // offset into the group's output image
        std::vector<PdoOutputLimits::Field> outputMap;
        PdoOutputLimits limits;
        bool hasRules = false;
    };

    // Runtime resources of one active product-wise device group (for example
    // DexHand021Pro). Only the supervisor creates and destroys these, with
    // the PDO/SDO threads stopped.
    struct GroupRuntime
    {
        std::string name;
        uint32_t key = 0;
        bool primary = false;
        uint16_t inputBytes = 0;
        uint16_t outputBytes = 0;
        std::vector<GroupSlave> members;
        std::vector<PdoOutputLimits> groupRules;
        std::vector<uint8_t> inputImage;
        std::vector<uint8_t> outputImage;
        std::vector<uint8_t> proposedOutputImage;

        // Identity signature used to decide whether a segment can be reused
        // across a live topology update.
        std::string identitySignature;

        std::unique_ptr<GCMServerRWMem> rwMem;
        std::thread sdoThread;
        std::atomic<bool> sdoRunning{false};
        bool publishWarned{false};
        uint64_t rulesVersion = 1;
    };

    enum class ScanResult
    {
        Ready,
        Waiting,
        Incomplete,
        Fatal,
        NoSlaves,
    };

    void startListen();
    void stopListen();
    void pdoSyncProc();

    [[nodiscard]] bool stopRequestedNow() const noexcept;

    bool loadIpcConfig(std::string &error);
    bool loadDeviceValidationConfig(std::string &error);
    bool ensureBusOpen(std::string &error);
    void teardownBus();
    void teardownGroups();

    void supervisorProc();
    ScanResult scanAndValidate(std::string &error);
    void collectScannedSlaves(int slaveCount);
    bool buildGroups(std::string &error);
    bool createGroupIpc(GroupRuntime &group, std::string &error);
    bool configureBusToOp(std::string &error);
    bool activateGroups(std::string &error);
    bool initializeGroups(std::string &error);
    bool liveUpdateGroups(std::string &error);
    bool groupsHealthy();
    bool topologyMatchesConfiguredSlaves();
    void supervisorFailure(ErrorCode code, FaultDomain domain, std::string detail,
                           std::string remedy);
    void waitSupervisor();

    bool prepareSecureRules(GroupRuntime &group, std::string &error);
    void reloadSecureRules(GroupRuntime &group, uint16_t slave, uint64_t sequence);
    void applyPdoOutputs(GroupRuntime &group);
    void publishGroupPdo(GroupRuntime &group, int wkc, int64_t timestampUs);
    void sdoProc(GroupRuntime &group);
    void startGroupSdo(GroupRuntime &group);
    void stopGroupSdo(GroupRuntime &group);
    void serviceSdoMailbox(std::chrono::steady_clock::time_point cycleEnd);
    std::atomic<uint32_t> mailboxRequests{0};
    std::atomic<uint64_t> mailboxServiceCalls{0};
    std::atomic<uint64_t> mailboxServiceSkipped{0};
    [[nodiscard]] bool cyclicMailboxActive() const noexcept;

    // FoE runs on the per-group mailbox worker (the same thread as SDO) so
    // there is only one mailbox client per group. The PDO thread keeps
    // driving the cyclic mailbox handler. Transfers are serialized globally
    // because SOEM exposes a single FOEhook per context.
    bool processFoeRequest(GroupRuntime &group, const grcm_foe_request &request, uint64_t sequence);
    static int foeHookTrampoline(uint16_t slave, int packetnumber, int datasize);
    int onFoeProgress(uint16_t slave, int packetnumber, int datasize);

    struct FoeTransfer
    {
        GCMServerRWMem *rw = nullptr;
        uint64_t sequence = 0;
        uint64_t totalBytes = 0;
        uint16_t slave = 0;
        uint32_t percent = 0;
    };

  public:
    ECAdapter() = delete;
    explicit ECAdapter(const std::string &interface);
    ~ECAdapter() override;

    AdapterType type() override;
    bool start() override;
    bool close() override;

    void listen(bool enable) override;
    [[nodiscard]] bool isListening() const override;

    bool requestState(uint16_t state, ConnectStage stage, ErrorInfo *err);

    // Optional external stop source polled by the supervisor (for example a
    // volatile sig_atomic_t flag set from a signal handler). The pointer must
    // outlive the adapter.
    void watchStopFlag(const volatile std::sig_atomic_t *flag) noexcept;

    // INI file with the [ipc]/[sdo]/[global] sections. An empty path selects
    // /etc/dexrobot/gcm4dr.ini. The file is mandatory: startup fails if it
    // cannot be opened.
    void setIpcConfigFile(std::string path);

  private:
    struct Config
    {
        uint16_t cycleUs = 1000;
        uint32_t busCheckIntervalMs = 1000;
        bool dcSync = true;

        // SDO keeps its own thread per device group, but the PDO thread owns
        // the bus and paces the mailbox. With the cyclic mailbox transport
        // enabled the PDO thread performs at most sdoMailboxOpsPerCycle
        // mailbox datagrams per cycle, after the process-data exchange and
        // only while at least sdoMailboxGuardUs remains before the next
        // cycle.
        bool sdoCyclicMailbox = true;
        uint16_t sdoMailboxOpsPerCycle = 1;
        uint32_t sdoMailboxGuardUs = 200;
        uint32_t sdoCyclicTimeoutUs = 20000; // per-response wait, cyclic

        // Fallback when cyclic mailboxes are unavailable or PDO is not
        // listening: one blocking mailbox exchange, bounded by this wait so
        // the shared bus cannot be held for long.
        uint32_t sdoBlockingTimeoutUs = 1200;

        // Global identity policy from [global]. Completeness is per device
        // group (`strict_complete` in devices.ini). Safe default: if no
        // configuration is available, refuse to start without declarations.
        bool strictSlaveMode = true;
    };

    // Serializes access to the SOEM context between the PDO thread and the
    // blocking SDO fallback (cyclic mailboxes need no bus lock: the mailbox
    // is moved by the PDO thread itself). Priority inheritance avoids
    // inversion if the PDO thread becomes RT.
    struct BusMutex
    {
        BusMutex()
        {
            pthread_mutexattr_t attr;
            pthread_mutexattr_init(&attr);
            pthread_mutexattr_setprotocol(&attr, PTHREAD_PRIO_INHERIT);
            pthread_mutex_init(&mutex, &attr);
            pthread_mutexattr_destroy(&attr);
        }

        ~BusMutex()
        {
            pthread_mutex_destroy(&mutex);
        }

        void lock()
        {
            pthread_mutex_lock(&mutex);
        }

        void unlock()
        {
            pthread_mutex_unlock(&mutex);
        }

        pthread_mutex_t mutex{};
    };

    struct Bus
    {
        ecx_contextt ctx{};
        uint8_t ioMap[4096] = {};
        uint16_t expectedWkc = 0;
        BusMutex mtx; // serializes PDO and SDO bus access
    };

    struct Runtime
    {
        std::atomic<bool> opened{false};
        std::atomic<bool> running{false};
        std::atomic<bool> pdoHealthy{false};
        std::atomic<uint16_t> lastWkc{0};
        std::thread thread;
    };

    bool deviceValidation(const Bus &bus);

    Config cfg;
    GCMServerRWMemConfig ipcConfig;
    Bus bus;
    std::vector<EcSlaveInfo> slaves;
    Runtime runtime;

    std::atomic<bool> stopRequested{false};

    const volatile std::sig_atomic_t *externalStopFlag{nullptr};

    std::string ipcConfigPath;

    // devices.ini is the sole identity/completeness declaration source.
    DeviceManifest deviceManifest;
    std::string deviceInventoryPath;
    std::mutex securedKeysMutex_;
    std::set<std::string> securedDeviceKeys_; // Retained across power-cycle rescans.
    bool deviceManifestAvailable{false};

    // Result of deviceValidation(), consumed by the supervisor.
    bool deviceValidationWaiting{false};
    bool deviceValidationIncomplete{false};
    ErrorCode deviceValidationCode{ErrorCode::ERR_DEV_TYPE_MISMATCH};
    FaultDomain deviceValidationDomain{FaultDomain::Device};
    std::string deviceValidationError;
    std::string deviceValidationRemedy;

    // Suppresses repeated per-slave logs while scanning.
    std::string lastValidationSignature;
    std::vector<uint32_t> declarationWarnedVendors;

    // Active device groups and their registry/discovery state.
    std::vector<std::unique_ptr<GroupRuntime>> groups;
    std::shared_ptr<GrcmRegistry> registry;

    // FoE is global to the SOEM context (one FOEhook), so only one transfer
    // runs at a time even when several groups are active.
    std::mutex foeMtx;
    FoeTransfer activeFoe;

    // Keeps the legacy fixed key on the same group across live updates.
    std::string preferredPrimaryGroup;

    // Supervisor thread: owns scanning, validation, bus state transitions and
    // group resource creation/destruction. start() returns after it starts.
    std::thread supervisorThread;
    std::atomic<bool> supervisorRunning{false};
    std::atomic<bool> listenEnabled{false};
    std::mutex supervisorMtx;
    std::condition_variable supervisorCv;
    int unhealthyChecks{0};
    int topologyMismatchChecks{0};
    std::string lastSupervisorError;

    // True when at least one slave was switched to SOEM's cyclic mailbox
    // transport; the PDO thread then drives ecx_mbxhandler().
    std::atomic<bool> sdoCyclicActive{false};

    // SOEM creates the per-group mailbox-queue mutexes in ecx_init_context()
    // (called by ecx_config_init) and destroys them in ecx_close(). Track
    // whether they exist for the current ecx_init() so a close after an empty
    // scan cannot destroy stale, already-freed mutexes.
    bool busQueuesInitialized{false};
};

} // namespace DexRobot::EC
