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

// Reference client using the public GRCM C ABI.
//
// It attaches with the fixed System V key, retrieves the protobuf
// SegmentDescriptor through grcm_client_get_descriptor(), validates an
// optional IpcConfig file, then exercises the PDO input and SDO queues.
//
// Usage:
//   grcm_shm_client [--config <file>]

#include "grcm_ipc.h"
#include "gcm_ipc.pb.h"

#include <google/protobuf/text_format.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>

namespace
{

void printUsage(const char *program)
{
    std::printf(
        "Usage: %s [options]\n"
        "  --config <file>  IpcConfig text file to validate against the descriptor\n"
        "  --group <name>   attach to a device-group segment (e.g. DexHand021Pro)\n"
        "  --slave <n>      global slave index for the SDO test (default 1)\n"
        "  --list           list active device groups and exit\n"
        "  -h, --help       show this help\n",
        program);
}

std::string hex32(const uint32_t value)
{
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08X",
                  static_cast<unsigned>(value));
    return buffer;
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
    check("pdo_output_queue_depth", expected.pdo_output_queue_depth(),
          actual.pdo_output_queue_depth());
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
    check("pdo_layout_version", expected.pdo_layout_version(),
          actual.pdo_layout_version());
    check("sdo_layout_version", expected.sdo_layout_version(),
          actual.sdo_layout_version());
    check("slave_group_edition", expected.slave_group_edition(),
          actual.slave_group_edition());

    return match;
}

void printDescriptor(const dexrobot::ipc::SegmentDescriptor &layout)
{
    const dexrobot::ipc::IpcConfig &config = layout.config();

    std::printf("descriptor: group='%s' layoutVersion=%u abi=%u dataLayout=%u "
                "key=0x%08X segment=%llu\n",
                layout.group_name().c_str(),
                layout.layout_version(), layout.abi_version(),
                layout.data_layout_version(), layout.key(),
                static_cast<unsigned long long>(layout.segment_size()));

    std::printf("config: pdoDepth=%u pdoOutDepth=%u sdoDepth=%u "
                "sdoRespDepth=%u maxSlaves=%u pdoIn=%u pdoOut=%u sdoData=%u\n",
                config.pdo_queue_depth(), config.pdo_output_queue_depth(),
                config.sdo_queue_depth(), config.sdo_response_queue_depth(),
                config.max_slaves(), config.pdo_input_bytes(),
                config.pdo_output_bytes(), config.sdo_data_bytes());

    std::printf("editions: pdoLayout=%u sdoLayout=%u groupEdition=%u\n",
                config.pdo_layout_version(), config.sdo_layout_version(),
                config.slave_group_edition());

    std::printf("layout: pdoOff=%llu pdoStride=%llu pdoOutOff=%llu "
                "pdoOutStride=%llu sdoOff=%llu sdoStride=%llu "
                "respOff=%llu respStride=%llu\n",
                static_cast<unsigned long long>(layout.pdo_frames_offset()),
                static_cast<unsigned long long>(layout.pdo_slot_stride()),
                static_cast<unsigned long long>(layout.pdo_output_offset()),
                static_cast<unsigned long long>(layout.pdo_output_slot_stride()),
                static_cast<unsigned long long>(layout.sdo_requests_offset()),
                static_cast<unsigned long long>(layout.sdo_slot_stride()),
                static_cast<unsigned long long>(layout.sdo_responses_offset()),
                static_cast<unsigned long long>(layout.sdo_response_slot_stride()));

    for (const dexrobot::ipc::SlaveLayout &slave : layout.slaves())
    {
        std::printf("slave %u: input %u+%u, output %u+%u, "
                    "vid=0x%08X pid=0x%08X rev=0x%08X "
                    "esiType='%s' esi=%s/%s/%s src='%s' mapped=%u\n",
                    slave.slave(), slave.input_offset(), slave.input_length(),
                    slave.output_offset(), slave.output_length(),
                    slave.vendor_id(), slave.product_id(), slave.revision(),
                    slave.device_type().c_str(),
                    hex32(slave.esi_vendor_id()).c_str(),
                    hex32(slave.esi_product_id()).c_str(),
                    hex32(slave.esi_revision()).c_str(),
                    slave.declared_source().c_str(),
                    slave.identity_mapped() ? 1u : 0u);
    }
}

} // namespace

int main(int argc, char **argv)
{
    using Clock = std::chrono::steady_clock;

    std::string configPath;
    std::string groupName;
    uint16_t sdoSlave = 1;
    bool listGroups = false;

    for (int i = 1; i < argc; ++i)
    {
        const std::string arg = argv[i];

        if (arg == "--config" && i + 1 < argc)
            configPath = argv[++i];
        else if (arg == "--group" && i + 1 < argc)
            groupName = argv[++i];
        else if (arg == "--slave" && i + 1 < argc)
        {
            sdoSlave = static_cast<uint16_t>(
                std::strtoul(argv[++i], nullptr, 0));
        }
        else if (arg == "--list")
            listGroups = true;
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

    if (listGroups)
    {
        grcm_group_info groups[GRCM_MAX_GROUPS]{};
        size_t count = 0;
        const grcm_result listed =
            grcm_client_list_groups(groups, GRCM_MAX_GROUPS, &count);
        if (listed != GRCM_OK)
        {
            std::printf("cannot read the group registry (result=%d)\n",
                        static_cast<int>(listed));
            return 1;
        }

        std::printf("active device groups: %zu\n", count);
        for (size_t i = 0; i < count; ++i)
        {
            std::printf("  '%s' key=0x%08X size=%llu layout=%u generation=%llu\n",
                        groups[i].name,
                        static_cast<unsigned>(groups[i].key),
                        static_cast<unsigned long long>(groups[i].segment_size),
                        static_cast<unsigned>(groups[i].layout_version),
                        static_cast<unsigned long long>(groups[i].generation));
        }
        return 0;
    }

    grcm_client_t *client = nullptr;
    const grcm_result opened =
        groupName.empty()
            ? grcm_client_open(&client)
            : grcm_client_open_group(&client, groupName.c_str());

    if (opened != GRCM_OK)
    {
        std::printf("attach failed (%s, result=%d)\n",
                    groupName.empty() ? "primary group" : groupName.c_str(),
                    static_cast<int>(opened));
        return 1;
    }

    uint8_t *descriptorData = nullptr;
    size_t descriptorSize = 0;
    if (grcm_client_get_descriptor(client, &descriptorData, &descriptorSize) != GRCM_OK)
    {
        std::printf("descriptor not published yet\n");
        grcm_client_close(client);
        return 3;
    }

    dexrobot::ipc::SegmentDescriptor descriptor;
    const bool parsed = descriptor.ParseFromArray(
        descriptorData, static_cast<int>(descriptorSize));
    grcm_client_free(descriptorData);

    if (!parsed)
    {
        std::printf("cannot parse SegmentDescriptor\n");
        grcm_client_close(client);
        return 3;
    }

    printDescriptor(descriptor);

    if (!configPath.empty())
    {
        dexrobot::ipc::IpcConfig requested;
        if (!loadIpcConfig(configPath, requested))
        {
            std::printf("cannot parse IpcConfig '%s'\n", configPath.c_str());
            grcm_client_close(client);
            return 3;
        }

        const bool match = compareConfig(requested, descriptor.config());
        std::printf("IpcConfig '%s': %s\n", configPath.c_str(),
                    match ? "matches the descriptor" : "DOES NOT match");
        if (!match)
        {
            grcm_client_close(client);
            return 3;
        }
    }

    const auto printSdo = [](const grcm_sdo_response &rsp)
    {
        std::printf("RSP reqSeq=%llu status=%d native=%d index=0x%04X "
                    "read=%u len=%u data=",
                    static_cast<unsigned long long>(rsp.request_sequence),
                    rsp.status, rsp.native_code, rsp.index,
                    rsp.read, rsp.data_length);
        for (uint16_t b = 0; b < rsp.data_length; ++b)
            std::printf("%02X", rsp.data[b]);
        std::printf("\n");
    };

    grcm_sdo_request readRequest{};
    readRequest.slave = sdoSlave;
    readRequest.index = 0x1000;
    readRequest.subindex = 0;
    readRequest.read = 1;

    grcm_sdo_response readResponse{};
    if (grcm_client_sdo_transfer(client, &readRequest, &readResponse, 5000)
        != GRCM_OK)
    {
        std::printf("SDO read transfer failed\n");
        grcm_client_close(client);
        return 4;
    }
    printSdo(readResponse);

    grcm_sdo_request writeRequest{};
    writeRequest.slave = sdoSlave;
    writeRequest.index = 0xFFFF;
    writeRequest.subindex = 0;
    writeRequest.read = 0;
    writeRequest.data_length = 1;

    grcm_sdo_response writeResponse{};
    if (grcm_client_sdo_transfer(client, &writeRequest, &writeResponse, 5000)
        != GRCM_OK)
    {
        std::printf("SDO write transfer failed\n");
        grcm_client_close(client);
        return 4;
    }
    printSdo(writeResponse);

    uint64_t pdoCursor = 0;
    int frames = 0;
    int64_t lastTs = 0;
    int64_t maxDeltaUs = 0;
    const auto start = Clock::now();

    while (Clock::now() - start < std::chrono::seconds(1))
    {
        grcm_pdo_frame frame{};
        while (grcm_client_pdo_next(client, &pdoCursor, &frame) == GRCM_OK)
        {
            if (lastTs != 0)
                maxDeltaUs = std::max(maxDeltaUs, frame.timestamp_us - lastTs);
            lastTs = frame.timestamp_us;
            ++frames;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    std::printf("frames=%d maxPdoGap=%lld us, readStatus=%d writeStatus=%d\n",
                frames, static_cast<long long>(maxDeltaUs),
                readResponse.status, writeResponse.status);

    grcm_client_close(client);
    return readResponse.status == 1 ? 0 : 4;
}
