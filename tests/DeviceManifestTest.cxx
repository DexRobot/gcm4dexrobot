/**
* Copyright (C) 2025 - 2027 DexRobot CO., LTD. China
*
* This software is dual-licensed under GPLv3 and a commercial
* license. See the file LICENSE.md distributed with this software for
* full license information.
*
* Date: Nov 18th, 2026
* Author: Zuo, Ruoyu
*
**/

#include "DeviceManifest.hxx"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

#include <unistd.h>

#ifndef GCM_DEVICE_CONFIG_FILE
#define GCM_DEVICE_CONFIG_FILE "config/devices.ini"
#endif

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

void writeFile(const std::filesystem::path &path, const std::string &text)
{
    std::ofstream output(path, std::ios::binary);
    output << text;
}

} // namespace

int main()
{
    using namespace DexRobot;
    namespace fs = std::filesystem;

    const fs::path root = fs::temp_directory_path()
                          / ("gcm_manifest_test_" + std::to_string(::getpid()));
    fs::remove_all(root);
    fs::create_directories(root);

    const fs::path valid = root / "devices.ini";
    writeFile(valid, R"INI(
[device-DexHand021Pro]
enable = true
strict_complete = true
slave0 = 0x00000001|0x00000002|0x00000001|2|DexHand021Pro
slave1 = #x00FF2000|#x26483052|#x00020111|2|SEENPIN Servo Driver

[device-OtherHand]
enable = false
strict_complete = false
slave0 = 0x00000001|0x00000009|0x00000002|1|OtherHand
)INI");

    DeviceManifest manifest;
    std::string error;
    check(manifest.load(valid.string(), error), "load multi-group manifest");
    check(manifest.groups().size() == 2, "two device groups");
    check(manifest.enabledGroupCount() == 1, "one enabled group");

    if (manifest.groups().size() == 2)
    {
        const DeviceGroup &dexHand = manifest.groups()[0];
        check(dexHand.name == "DexHand021Pro", "group name from section");
        check(dexHand.enabled, "dexhand enabled");
        check(dexHand.strictComplete, "dexhand strict_complete");
        check(dexHand.slaves.size() == 2, "two slave groups");
        check(dexHand.totalSlaves() == 4, "total expected slaves");

        if (dexHand.slaves.size() == 2)
        {
            const DeviceSlaveSpec &board = dexHand.slaves[0];
            check(board.vendorId == 0x00000001, "dexhand vendor");
            check(board.productId == 0x00000002, "dexhand product");
            check(board.revision == 0x00000001, "dexhand revision");
            check(board.count == 2, "dexhand count");
            check(board.name == "DexHand021Pro", "dexhand name");

            const DeviceSlaveSpec &seenpin = dexHand.slaves[1];
            check(seenpin.vendorId == 0x00FF2000, "seenpin vendor");
            check(seenpin.productId == 0x26483052, "seenpin product");
            check(seenpin.revision == 0x00020111, "seenpin revision");
            check(seenpin.count == 2, "seenpin count");
            check(seenpin.name == "SEENPIN Servo Driver", "seenpin name");
        }

        const DeviceGroup &other = manifest.groups()[1];
        check(other.name == "OtherHand", "second group name");
        check(!other.enabled, "second group disabled");
        check(!other.strictComplete, "second group not strict_complete");
        check(other.totalSlaves() == 1, "second group total");
    }

    // Explicit name overrides the section suffix; enable accepts yes/no/1/0.
    const fs::path overrides = root / "overrides.ini";
    writeFile(overrides, R"INI(
[device-section-name]
name = DisplayName
enable = yes
strict_complete = yes
slave0 = 0x1|0x2|0x3|1|Thing
[device-off]
enable = no
strict_complete = no
slave0 = 0x1|0x4|0x3|1|OtherThing
)INI");

    DeviceManifest overridden;
    check(overridden.load(overrides.string(), error), "load name overrides");
    if (overridden.groups().size() == 2)
    {
        check(overridden.groups()[0].name == "DisplayName", "name override");
        check(overridden.groups()[0].enabled, "yes is true");
        check(overridden.groups()[0].strictComplete, "strict_complete yes");
        check(!overridden.groups()[1].enabled, "no is false");
        check(!overridden.groups()[1].strictComplete, "strict_complete no");
    }

    // Legacy single-group section.
    const fs::path legacy = root / "legacy.ini";
    writeFile(legacy, R"INI(
[device]
name = LegacyDevice
slave0 = 0x1|0x2|0x3|1|LegacySlave
)INI");

    DeviceManifest legacyManifest;
    check(legacyManifest.load(legacy.string(), error), "load legacy [device]");
    check(legacyManifest.groups().size() == 1
              && legacyManifest.groups()[0].enabled
              && !legacyManifest.groups()[0].strictComplete,
          "legacy group enabled, strict_complete defaults to false");

    const fs::path bad = root / "bad.ini";

    writeFile(bad, "[device-A]\nenable = maybe\nslave0 = 0x1|0x2|0x3|1|X\n");
    DeviceManifest badBool;
    check(!badBool.load(bad.string(), error), "invalid enable rejected");

    writeFile(bad,
              "[device-A]\nstrict_complete = maybe\n"
              "slave0 = 0x1|0x2|0x3|1|X\n");
    DeviceManifest badStrictComplete;
    check(!badStrictComplete.load(bad.string(), error),
          "invalid strict_complete rejected");

    writeFile(bad, "[device-A]\nenable = true\n");
    DeviceManifest noSlaves;
    check(!noSlaves.load(bad.string(), error), "empty group rejected");

    writeFile(bad, "[device-A]\nslave0 = 0x1|0x2|0x3|0|X\n");
    DeviceManifest zeroCount;
    check(!zeroCount.load(bad.string(), error), "zero count rejected");

    writeFile(bad, "[device-A]\nslave0 = 0x1|0x2|0x3\n");
    DeviceManifest tooFew;
    check(!tooFew.load(bad.string(), error), "missing fields rejected");

    writeFile(bad, "[device-A]\nslave1 = 0x1|0x2|0x3|1|Gap\n");
    DeviceManifest gap;
    check(!gap.load(bad.string(), error), "non-contiguous keys rejected");

    writeFile(bad, "[device-A]\nslave0 = 0xZZ|0x2|0x3|1|Bad\n");
    DeviceManifest badNumber;
    check(!badNumber.load(bad.string(), error), "invalid number rejected");

    writeFile(bad, R"INI(
[device-A]
slave0 = 0x1|0x2|0x3|1|X
[device-B]
name = A
slave0 = 0x1|0x4|0x3|1|Y
)INI");
    DeviceManifest duplicate;
    check(!duplicate.load(bad.string(), error), "duplicate group name rejected");

    writeFile(bad, "[other]\nkey = value\n");
    DeviceManifest noGroups;
    check(!noGroups.load(bad.string(), error), "no device groups rejected");

    DeviceManifest missing;
    check(!missing.load((root / "missing.ini").string(), error),
          "missing file rejected");

    DeviceManifest shipped;
    check(shipped.load(GCM_DEVICE_CONFIG_FILE, error),
          "load shipped config/devices.ini");
    check(shipped.groups().size() == 1
              && shipped.groups()[0].enabled
              && shipped.groups()[0].strictComplete
              && shipped.groups()[0].totalSlaves() == 4,
          "shipped inventory expects 4 strict-complete slaves");

    fs::remove_all(root);

    if (failures == 0)
        std::printf("device manifest tests passed\n");
    else
        std::printf("device manifest tests FAILED: %d\n", failures);

    return failures == 0 ? 0 : 1;
}
