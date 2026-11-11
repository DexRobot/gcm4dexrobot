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
    void closeSharedMemory();
    void processSdoSlice(std::chrono::steady_clock::time_point nextDeadline);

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

private:
    struct Config
    {
        uint16_t cycleUs = 1000;
        bool     dcSync  = true;

        // SDO is executed from the PDO thread in bounded slices, so its
        // mailbox latency cannot stall the control cycle.
        uint32_t sdoTimeoutUs    = 1200;  // max block time of one mailbox exchange
        uint32_t sdoGuardUs      = 100;   // kept free before starting a slice
        uint32_t sdoMaxAttempts  = 3;     // attempts before the request fails
        uint32_t sdoRetryDelayMs = 2;     // delay between attempts
    };

    struct Bus
    {
        ecx_contextt ctx {};
        uint8_t      ioMap[4096] = {};
        uint16_t     expectedWkc = 0;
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
    bool                            pdoPublishWarned{false};

    // State of the SDO request currently at the front of the shared queue.
    // Only the PDO thread touches it.
    struct SdoCycleState
    {
        uint64_t sequence = std::numeric_limits<uint64_t>::max();
        uint32_t attempts = 0;
        std::chrono::steady_clock::time_point retryAt{};
    };

    SdoCycleState sdoState;
};

}
