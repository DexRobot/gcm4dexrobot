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
#include <csignal>
#include <cstdio>
#include <cstring>
#include <future>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "typedefs.hxx"
#include "ectypes.hxx"
#include "EsiCatalog.hxx"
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
    DEX_ROBOT = 0x00000001,
    // DEX_ROBOT = 0x000012A9,
    SEEN_PIN  = 0x00ff2000,
};

class ECAdapter final : public IConnAdapter
{
public:
    using PTR = std::shared_ptr<ECAdapter>;

private:
    void startListen();
    void stopListen();
    void pdoSyncProc();

    void signalSlaveScanStop();
    void teardownBus();
    [[nodiscard]] bool stopRequestedNow() const noexcept;

    bool initSharedMemory();
    bool loadEsiCatalog(std::string &error);
    void closeSharedMemory();
    void sdoProc();
    void startSdoWorker();
    void stopSdoWorker();
    void applyPdoOutputs();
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

    // Optional external stop source polled by the slave scan (for example a
    // volatile sig_atomic_t flag set from a signal handler). The pointer must
    // outlive the adapter.
    void watchStopFlag(const volatile std::sig_atomic_t *flag) noexcept;

    // Optional INI file with the [ipc] sizing section. An empty path uses the
    // default file; a missing default file keeps the built-in defaults.
    void setIpcConfigFile(std::string path);

private:
    struct Config
    {
        uint16_t cycleUs = 1000;
        bool     dcSync  = true;

        // SDO keeps its own thread, but the PDO thread owns the bus and
        // paces the mailbox. With the cyclic mailbox transport enabled the
        // PDO thread performs at most sdoMailboxOpsPerCycle mailbox
        // datagrams per cycle, after the process-data exchange and only
        // while at least sdoMailboxGuardUs remains before the next cycle.
        // The SDO thread then blocks on the mailbox queue and never issues
        // a datagram itself, so an SDO exchange cannot delay PDO.
        bool     sdoCyclicMailbox      = true;
        uint16_t sdoMailboxOpsPerCycle = 1;
        uint32_t sdoMailboxGuardUs     = 200;
        uint32_t sdoCyclicTimeoutUs    = 20000;  // per-response wait, cyclic

        // Fallback when cyclic mailboxes are unavailable or PDO is not
        // listening: one blocking mailbox exchange, bounded by this wait so
        // the shared bus cannot be held for long.
        uint32_t sdoBlockingTimeoutUs  = 1200;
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

    Config      cfg;
    Bus         bus;
    std::vector<EcSlaveInfo> slaves;
    std::vector<uint32_t> untrusted_slaves;
    Runtime     runtime;

    std::future<void>  slaveScanFuture;
    std::promise<void> slaveScanPromise;
    std::mutex         scanMtx;              // guards the promise/future above
    std::mutex         teardownMtx;           // serializes bus teardown

    std::atomic<bool>  slaveScanSignalled{false};
    std::atomic<bool>  stopRequested{false};
    std::atomic<bool>  scanning{false};

    const volatile std::sig_atomic_t *externalStopFlag{nullptr};

    std::unique_ptr<GCMServerRWMem> rwMem;
    std::string                     ipcConfigPath;
    bool                            pdoPublishWarned{false};

    // ESI device descriptions used to validate vendor-1 ProductCodes and to
    // record the <Device><Type> name and RevisionNo.
    EsiCatalog esiCatalog;
    bool       esiAvailable{false};
    bool       esiRequired{false};

    std::thread       sdoThread;
    std::atomic<bool> sdoRunning{false};

    // True when at least one slave was switched to SOEM's cyclic mailbox
    // transport; the PDO thread then drives ecx_mbxhandler().
    std::atomic<bool> sdoCyclicActive{false};
};

}
