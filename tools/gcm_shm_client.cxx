/**
* This software is dual-licensed under GPLv3 and a commercial
* license. See the file LICENSE.md distributed with this software for
* full license information.
*
* Date: Oct 23rd, 2026
* Author: Zuo, Ruoyu
*
**/

// Reference client for the GCMServerRWMem shared-memory queues.
//
// Flow:
//   1. read the server's rendezvous file to discover the SysV shmid/key;
//   2. attach the segment directly with shmat();
//   3. read the protobuf SegmentDescriptor stored in the segment and, if
//      requested, validate an IpcConfig text-format file against it;
//   4. read a few PDO frames, queue an SDO read (0x1000:00) and an invalid
//      SDO write, and report both responses plus the largest PDO gap.
//
// Usage:
//   gcm_shm_client [--rendezvous <path>] [--config <file>]

#include "GCMServerRWMem.hxx"
#include "gcm_ipc.pb.h"

#include <google/protobuf/text_format.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace
{

void printUsage(const char *program)
{
    std::printf(
        "Usage: %s [options]\n"
        "  --rendezvous <path>  rendezvous file (default %s,\n"
        "                       or GCM4DR_SHM_RENDEZVOUS if set)\n"
        "  --config <file>      IpcConfig text file to validate against the descriptor\n"
        "  -h, --help           show this help\n",
        program, DexRobot::GCMServerRWMem::kDefaultRendezvousPath);
}

bool loadIpcConfig(const std::string &path, dexrobot::ipc::IpcConfig &config)
{
    std::ifstream input(path);
    if (!input)
        return false;

    std::stringstream buffer;
    buffer << input.rdbuf();

    return google::protobuf::TextFormat::ParseFromString(buffer.str(), &config);
}

bool compareConfig(const dexrobot::ipc::IpcConfig &expected,
                   const dexrobot::ipc::IpcConfig &actual)
{
    bool match = true;

    const auto check = [&match](const char *name, const uint32_t expect,
                                const uint32_t got)
    {
        if (expect != got)
        {
            std::printf("MISMATCH %s expected=%u descriptor=%u\n",
                        name, expect, got);
            match = false;
        }
    };

    check("pdo_queue_depth", expected.pdo_queue_depth(),
          actual.pdo_queue_depth());
    check("sdo_queue_depth", expected.sdo_queue_depth(),
          actual.sdo_queue_depth());
    check("sdo_response_queue_depth", expected.sdo_response_queue_depth(),
          actual.sdo_response_queue_depth());
    check("max_slaves", expected.max_slaves(), actual.max_slaves());
    check("pdo_input_bytes", expected.pdo_input_bytes(),
          actual.pdo_input_bytes());
    check("pdo_output_bytes", expected.pdo_output_bytes(),
          actual.pdo_output_bytes());
    check("sdo_data_bytes", expected.sdo_data_bytes(),
          actual.sdo_data_bytes());

    return match;
}

void printDescriptor(const dexrobot::ipc::SegmentDescriptor &layout)
{
    const dexrobot::ipc::IpcConfig &config = layout.config();

    std::printf("descriptor: layoutVersion=%u key=0x%08X segment=%llu\n",
                layout.layout_version(), layout.key(),
                static_cast<unsigned long long>(layout.segment_size()));

    std::printf("config: pdoDepth=%u sdoDepth=%u sdoRespDepth=%u maxSlaves=%u "
                "pdoIn=%u pdoOut=%u sdoData=%u\n",
                config.pdo_queue_depth(), config.sdo_queue_depth(),
                config.sdo_response_queue_depth(), config.max_slaves(),
                config.pdo_input_bytes(), config.pdo_output_bytes(),
                config.sdo_data_bytes());

    std::printf("layout: pdoOff=%llu pdoStride=%llu sdoOff=%llu sdoStride=%llu "
                "respOff=%llu respStride=%llu\n",
                static_cast<unsigned long long>(layout.pdo_frames_offset()),
                static_cast<unsigned long long>(layout.pdo_slot_stride()),
                static_cast<unsigned long long>(layout.sdo_requests_offset()),
                static_cast<unsigned long long>(layout.sdo_slot_stride()),
                static_cast<unsigned long long>(layout.sdo_responses_offset()),
                static_cast<unsigned long long>(layout.sdo_response_slot_stride()));
}

} // namespace

int main(int argc, char **argv)
{
    using namespace DexRobot;
    using Clock = std::chrono::steady_clock;

    std::string rendezvousPath;
    std::string configPath;

    for (int i = 1; i < argc; ++i)
    {
        const std::string arg = argv[i];

        if (arg == "--rendezvous" && i + 1 < argc)
            rendezvousPath = argv[++i];
        else if (arg == "--config" && i + 1 < argc)
            configPath = argv[++i];
        else if (arg == "-h" || arg == "--help")
        {
            printUsage(argv[0]);
            return 0;
        }
        else
        {
            printUsage(argv[0]);
            return 2;
        }
    }

    GCMServerRWMem shm;
    if (!shm.open(false, rendezvousPath))
    {
        std::printf("attach failed (rendezvous '%s')\n",
                    shm.rendezvousPath().c_str());
        return 1;
    }

    std::printf("attached: rendezvous='%s' key=0x%08X segment=%zu bytes\n",
                shm.rendezvousPath().c_str(),
                static_cast<unsigned>(shm.key()), shm.segmentSize());

    std::vector<uint8_t> descriptorPayload;
    dexrobot::ipc::SegmentDescriptor descriptor;

    if (!shm.readDescriptor(descriptorPayload)
        || !descriptor.ParseFromArray(descriptorPayload.data(),
                                      static_cast<int>(descriptorPayload.size())))
    {
        std::printf("no descriptor found in the shared segment\n");
        return 3;
    }

    printDescriptor(descriptor);

    if (!configPath.empty())
    {
        dexrobot::ipc::IpcConfig requested;
        if (!loadIpcConfig(configPath, requested))
        {
            std::printf("cannot parse IpcConfig '%s'\n", configPath.c_str());
            return 3;
        }

        const bool match = compareConfig(requested, descriptor.config());
        std::printf("IpcConfig '%s': %s\n", configPath.c_str(),
                    match ? "matches the descriptor" : "DOES NOT match");
        if (!match)
            return 3;
    }

    const uint64_t rspStart = shm.sdoResponseSeq();
    uint64_t rspCursor = rspStart;
    uint64_t pdoCursor = 0;

    GCMServerRWMem::SdoRequest readReq;
    readReq.slave = 1;
    readReq.index = 0x1000;
    readReq.subindex = 0;
    readReq.read = 1;

    GCMServerRWMem::SdoRequest writeReq;
    writeReq.slave = 1;
    writeReq.index = 0xFFFF;
    writeReq.subindex = 0;
    writeReq.read = 0;
    writeReq.dataLength = 1;

    uint64_t seqRead = 0;
    uint64_t seqWrite = 0;
    if (!shm.pushSdo(readReq, &seqRead) || !shm.pushSdo(writeReq, &seqWrite))
    {
        std::printf("push failed\n");
        return 2;
    }

    std::printf("queued read seq=%llu write seq=%llu\n",
                static_cast<unsigned long long>(seqRead),
                static_cast<unsigned long long>(seqWrite));

    int responses = 0;
    int readStatus = 0;
    int frames = 0;
    int64_t lastTs = 0;
    int64_t maxDeltaUs = 0;
    auto responsesDone = Clock::time_point::max();
    const auto start = Clock::now();

    while (Clock::now() - start < std::chrono::seconds(3))
    {
        GCMServerRWMem::PdoFrame frame;
        while (shm.readPdoFrame(pdoCursor, frame))
        {
            if (lastTs != 0)
                maxDeltaUs = std::max(maxDeltaUs, frame.timestampUs - lastTs);
            lastTs = frame.timestampUs;
            ++frames;
        }

        GCMServerRWMem::SdoResponse rsp;
        while (shm.readSdoResponse(rspCursor, rsp))
        {
            std::printf("RSP reqSeq=%llu status=%d native=%d index=0x%04X read=%u len=%u data=",
                        static_cast<unsigned long long>(rsp.requestSequence),
                        rsp.status, rsp.nativeCode, rsp.index,
                        rsp.read, rsp.dataLength);
            for (uint16_t b = 0; b < rsp.dataLength; ++b)
                std::printf("%02X", rsp.data[b]);
            std::printf("\n");

            if (rsp.requestSequence == seqRead || rsp.requestSequence == seqWrite)
                ++responses;
            if (rsp.requestSequence == seqRead)
                readStatus = rsp.status;
            if (responses >= 2 && responsesDone == Clock::time_point::max())
                responsesDone = Clock::now();
        }

        if (responsesDone != Clock::time_point::max()
            && Clock::now() - responsesDone > std::chrono::milliseconds(500))
            break;

        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    std::printf("frames=%d maxPdoGap=%lld us, responses=%d readStatus=%d\n",
                frames, static_cast<long long>(maxDeltaUs), responses, readStatus);

    return responses == 2 && readStatus == 1 ? 0 : 4;
}
