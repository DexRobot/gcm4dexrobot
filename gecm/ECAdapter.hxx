/**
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

#include <pthread.h>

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
#include <thread>
#include <vector>

#include "typedefs.hxx"
#include "ectypes.hxx"
#include "DeviceManifest.hxx"
#include "EsiCatalog.hxx"
#include "GrcmIpcConfig.hxx"
#include "GrcmRegistry.hxx"
#include "IConnAdapter.hxx"
#include "ConnInterfaceContainer.hxx"

namespace DexRobot
{
class GCMServerRWMem;
}

namespace DexRobot::EC
{

enum class TRUSTED_EC_VID : uint32_t
{
    DEX_ROBOT        = 0x00000001,
    DEX_ROBOT_LEGACY = 0x000012A9,
    SEEN_PIN         = 0x00ff2000,
};

class ECAdapter final : public IConnAdapter
{
public:
    using PTR = std::shared_ptr<ECAdapter>;

private:
    // One slave inside one device-group segment. Offsets are group-local.
    struct GroupSlave
    {
        uint16_t slave = 0;         // global SOEM slave index
        uint16_t inputOffset = 0;   // offset into the group's input image
        uint16_t outputOffset = 0;  // offset into the group's output image
    };

    // Runtime resources of one active device group. Only the supervisor
    // creates and destroys these, with the PDO/SDO threads stopped.
    struct GroupRuntime
    {
        std::string name;
        uint32_t    key = 0;
        bool        primary = false;
        uint16_t    inputBytes = 0;
        uint16_t    outputBytes = 0;
        std::vector<GroupSlave> members;
        std::vector<uint8_t>    inputImage;
        std::vector<uint8_t>    outputImage;

        // Identity signature used to decide whether a segment can be reused
        // across a live topology update.
        std::string identitySignature;

        std::unique_ptr<GCMServerRWMem> rwMem;
        std::thread                     sdoThread;
        std::atomic<bool>               sdoRunning{false};
        bool                            publishWarned{false};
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
    bool loadEsiCatalog(std::string &error);
    bool loadDeviceValidationConfig(std::string &error);
    bool ensureBusOpen(std::string &error);
    void teardownBus();
    void teardownGroups();

    void supervisorProc();
    ScanResult scanAndValidate(std::string &error);
    void collectTrustedSlaves(int slaveCount);
    bool buildGroups(std::string &error);
    bool createGroupIpc(GroupRuntime &group, std::string &error);
    bool configureBusToOp(std::string &error);
    bool activateGroups(std::string &error);
    bool initializeGroups(std::string &error);
    bool liveUpdateGroups(std::string &error);
    bool groupsHealthy();
    void supervisorFailure(ErrorCode code, FaultDomain domain,
                           std::string detail, std::string remedy);
    void waitSupervisor();

    void applyPdoOutputs(GroupRuntime &group);
    void publishGroupPdo(GroupRuntime &group, int wkc, int64_t timestampUs);
    void sdoProc(GroupRuntime &group);
    void startGroupSdo(GroupRuntime &group);
    void stopGroupSdo(GroupRuntime &group);
    void serviceSdoMailbox(std::chrono::steady_clock::time_point cycleEnd);
    [[nodiscard]] bool cyclicMailboxActive() const noexcept;

public:
    ECAdapter() = delete;
    explicit ECAdapter(const std::string & interface);
    ~ECAdapter() override;

    AdapterType type() override;
    bool start() override;
    bool close() override;

    void listen(bool enable) override;
    [[nodiscard]] bool isListening() const override;

    bool requestState(uint16_t state, ConnectStage stage, ErrorInfo* err);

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
        bool     dcSync  = true;

        // SDO keeps its own thread per device group, but the PDO thread owns
        // the bus and paces the mailbox. With the cyclic mailbox transport
        // enabled the PDO thread performs at most sdoMailboxOpsPerCycle
        // mailbox datagrams per cycle, after the process-data exchange and
        // only while at least sdoMailboxGuardUs remains before the next
        // cycle.
        bool     sdoCyclicMailbox      = true;
        uint16_t sdoMailboxOpsPerCycle = 1;
        uint32_t sdoMailboxGuardUs     = 200;
        uint32_t sdoCyclicTimeoutUs    = 20000;  // per-response wait, cyclic

        // Fallback when cyclic mailboxes are unavailable or PDO is not
        // listening: one blocking mailbox exchange, bounded by this wait so
        // the shared bus cannot be held for long.
        uint32_t sdoBlockingTimeoutUs  = 1200;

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

        void lock() { pthread_mutex_lock(&mutex); }
        void unlock() { pthread_mutex_unlock(&mutex); }

        pthread_mutex_t mutex{};
    };

    struct Bus
    {
        ecx_contextt ctx {};
        uint8_t      ioMap[4096] = {};
        uint16_t     expectedWkc = 0;
        BusMutex     mtx;             // serializes PDO and SDO bus access
    };

    struct Runtime
    {
        std::atomic<bool>     opened{false};
        std::atomic<bool>     running{false};
        std::atomic<bool>     pdoHealthy{false};
        std::atomic<uint16_t> lastWkc{0};
        std::thread           thread;
    };

    bool deviceValidation(const Bus &bus);

    Config                cfg;
    GCMServerRWMemConfig  ipcConfig;
    Bus                   bus;
    std::vector<EcSlaveInfo> slaves;
    std::vector<uint32_t> untrusted_slaves;
    Runtime               runtime;

    std::atomic<bool> stopRequested{false};

    const volatile std::sig_atomic_t *externalStopFlag{nullptr};

    std::string ipcConfigPath;

    // ESI XML support is retained for a future revision. It is not loaded by
    // the current server (devices.ini is the declaration source), so these
    // stay empty/false; loadEsiCatalog() is kept for that future use.
    EsiCatalog esiCatalog;
    bool       esiAvailable{false};
    bool       esiRequired{false};

    // Inventory used for completeness checks and as the declaration source
    // for vendors without an ESI description (for example SEENPIN).
    DeviceManifest deviceManifest;
    bool           deviceManifestAvailable{false};

    // Result of deviceValidation(), consumed by the supervisor.
    bool        deviceValidationWaiting{false};
    bool        deviceValidationIncomplete{false};
    ErrorCode   deviceValidationCode{ErrorCode::ERR_DEV_TYPE_MISMATCH};
    FaultDomain deviceValidationDomain{FaultDomain::Device};
    std::string deviceValidationError;
    std::string deviceValidationRemedy;

    // Suppresses repeated per-slave logs while scanning.
    std::string           lastValidationSignature;
    std::vector<uint32_t> declarationWarnedVendors;

    // Active device groups and their registry/discovery state.
    std::vector<std::unique_ptr<GroupRuntime>> groups;
    std::unique_ptr<GrcmRegistry>              registry;

    // Keeps the legacy fixed key on the same group across live updates.
    std::string preferredPrimaryGroup;

    // Supervisor thread: owns scanning, validation, bus state transitions and
    // group resource creation/destruction. start() returns after it starts.
    std::thread             supervisorThread;
    std::atomic<bool>       supervisorRunning{false};
    std::atomic<bool>       listenEnabled{false};
    std::mutex              supervisorMtx;
    std::condition_variable supervisorCv;
    int                     unhealthyChecks{0};
    std::string             lastSupervisorError;

    // True when at least one slave was switched to SOEM's cyclic mailbox
    // transport; the PDO thread then drives ecx_mbxhandler().
    std::atomic<bool> sdoCyclicActive{false};
};

}
