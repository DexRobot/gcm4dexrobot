/**
* This software is dual-licensed under GPLv3 and a commercial
* license. See the file LICENSE.md distributed with this software for
* full license information.
*
* Date: Oct 23rd, 2026
* Author: Zuo, Ruoyu
*
**/

#include "GCMServerRWMem.hxx"

#include <sys/ipc.h>
#include <sys/shm.h>

#include <cstdio>
#include <cstring>
#include <vector>

namespace
{

int failures = 0;

void check(const bool condition, const char *what)
{
    if (condition)
    {
        std::printf("ok:   %s\n", what);
    }
    else
    {
        std::printf("FAIL: %s\n", what);
        ++failures;
    }
}

} // namespace

int main()
{
    using namespace DexRobot;

    constexpr key_t TEST_KEY = static_cast<key_t>(0x54455354);   // "TEST"

    // Clean up a segment left by an earlier failed run.
    if (const int stale = ::shmget(TEST_KEY, 0, 0); stale >= 0)
        ::shmctl(stale, IPC_RMID, nullptr);

    GCMServerRWMem::Config config;
    config.pdoQueueDepth         = 8;
    config.pdoOutputQueueDepth   = 4;
    config.sdoQueueDepth         = 4;
    config.sdoResponseQueueDepth = 4;
    config.maxSlaves             = 4;
    config.pdoInputBytes         = 64;
    config.pdoOutputBytes        = 32;
    config.sdoDataBytes          = 16;
    config.pdoLayoutVersion      = 3;
    config.sdoLayoutVersion      = 4;
    config.slaveGroupEdition     = 42;

    GCMServerRWMem owner(TEST_KEY, config);
    check(owner.open(true), "owner creates the segment");

    const auto ownerDescription = owner.describe();
    check(ownerDescription.config.pdoQueueDepth == 8, "owner pdo depth");
    check(ownerDescription.config.pdoOutputQueueDepth == 4, "owner output depth");
    check(ownerDescription.config.sdoQueueDepth == 4, "owner sdo depth");
    check(ownerDescription.config.sdoResponseQueueDepth == 4, "owner sdo response depth");
    check(ownerDescription.config.maxSlaves == 4, "owner max slaves");
    check(ownerDescription.config.pdoLayoutVersion == 3, "owner pdo layout version");
    check(ownerDescription.config.sdoLayoutVersion == 4, "owner sdo layout version");
    check(ownerDescription.config.slaveGroupEdition == 42, "owner group edition");
    check(ownerDescription.segmentSize < 1024 * 1024, "small segment size");

    std::vector<GCMServerRWMem::SlaveLayout> layout(2);
    layout[0].slave = 1;
    layout[0].inputOffset = 0;
    layout[0].inputLength = 4;
    layout[0].outputOffset = 0;
    layout[0].outputLength = 2;
    layout[0].vendorId = 0x00FF2000;
    layout[0].productId = 0x26483052;
    layout[0].revision = 0x00020111;

    layout[1].slave = 2;
    layout[1].inputOffset = 4;
    layout[1].inputLength = 4;
    layout[1].outputOffset = 2;
    layout[1].outputLength = 2;
    layout[1].vendorId = 0x00000001;
    layout[1].productId = 0x00000002;
    layout[1].revision = 0x00000001;

    check(owner.publishLayout(layout), "publish slave layout");

    const char descriptor[] = "test-descriptor";
    check(owner.publishDescriptor(descriptor, sizeof(descriptor)),
          "publish descriptor");

    // A client constructed with default config must discover the owner layout.
    GCMServerRWMem client(TEST_KEY);
    check(client.open(false), "client attaches via discovery");

    const auto clientDescription = client.describe();
    check(clientDescription.config.pdoQueueDepth == 8, "client discovers pdo depth");
    check(clientDescription.config.pdoOutputQueueDepth == 4,
          "client discovers output depth");
    check(clientDescription.config.pdoLayoutVersion == 3,
          "client discovers pdo layout version");
    check(clientDescription.config.sdoLayoutVersion == 4,
          "client discovers sdo layout version");
    check(clientDescription.config.slaveGroupEdition == 42,
          "client discovers group edition");
    check(clientDescription.segmentSize == ownerDescription.segmentSize,
          "client discovers segment size");

    const auto slaves = client.slaveLayout();
    check(slaves.size() == 2, "client reads slave layout");
    check(slaves[0].vendorId == 0x00FF2000, "slave 1 vendor id");
    check(slaves[1].revision == 0x00000001, "slave 2 revision");

    std::vector<uint8_t> descriptorBytes;
    check(client.readDescriptor(descriptorBytes), "client reads descriptor");
    check(descriptorBytes.size() == sizeof(descriptor), "descriptor length");
    check(std::memcmp(descriptorBytes.data(), descriptor, sizeof(descriptor)) == 0,
          "descriptor content");

    // Input PDO.
    const uint8_t inputs[4] = {1, 2, 3, 4};
    const uint8_t outputs[2] = {5, 6};
    check(owner.publishPdo(123456, 4, inputs, sizeof(inputs),
                           outputs, sizeof(outputs)),
          "publish pdo frame");

    GCMServerRWMem::PdoFrame frame;
    uint64_t pdoCursor = 0;
    check(client.readPdoFrame(pdoCursor, frame), "client reads pdo frame");
    check(frame.timestampUs == 123456 && frame.wkc == 4, "pdo header");
    check(frame.inputLength == 4 && std::memcmp(frame.inputs, inputs, 4) == 0,
          "pdo inputs");

    // Output PDO (client -> owner).
    const uint8_t command[4] = {9, 8, 7, 6};
    check(client.pushPdoOutput(command, sizeof(command), 0x1),
          "client pushes output command");

    GCMServerRWMem::PdoOutputFrame outputFrame;
    check(owner.readPdoOutput(outputFrame), "owner reads output command");
    check(outputFrame.slaveMask == 0x1 && outputFrame.outputLength == 4,
          "output command header");
    check(std::memcmp(outputFrame.outputs, command, 4) == 0,
          "output command data");

    // Synchronous SDO exchange.
    GCMServerRWMem::SdoRequest request;
    request.slave = 1;
    request.index = 0x1000;
    request.subindex = 0;
    request.read = 1;

    uint64_t sdoSequence = 0;
    check(client.pushSdo(request, &sdoSequence), "client pushes sdo request");

    GCMServerRWMem::SdoRequest seen;
    uint64_t seenSequence = 0;
    check(owner.peekSdo(seen, seenSequence) && seenSequence == sdoSequence,
          "owner sees sdo request");

    GCMServerRWMem::SdoResponse response;
    response.requestSequence = sdoSequence;
    response.slave = seen.slave;
    response.index = seen.index;
    response.subindex = seen.subindex;
    response.read = seen.read;
    response.status = 1;
    response.nativeCode = 1;
    response.dataLength = 2;
    response.data[0] = 0xAA;
    response.data[1] = 0xBB;
    owner.publishSdoResponse(response);
    owner.completeSdo(sdoSequence, 1, 1);

    check(client.sdoStatus(sdoSequence) == 1, "client sees sdo completion");

    GCMServerRWMem::SdoResponse received;
    uint64_t responseCursor = 0;
    check(client.readSdoResponse(responseCursor, received),
          "client reads sdo response");
    check(received.requestSequence == sdoSequence && received.status == 1,
          "sdo response header");
    check(received.dataLength == 2 && received.data[0] == 0xAA,
          "sdo response data");

    client.close();
    owner.close();

    check(::shmget(TEST_KEY, 0, 0) < 0, "segment removed after close");

    if (failures == 0)
        std::printf("grcm ipc tests passed\n");
    else
        std::printf("grcm ipc tests FAILED: %d\n", failures);

    return failures == 0 ? 0 : 1;
}
