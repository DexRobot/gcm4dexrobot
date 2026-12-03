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

#include "GrcmIpcConfig.hxx"
#include "IniConfig.hxx"

#include <algorithm>
#include <cstdio>
#include <fstream>

#ifndef GCM_CONFIG_FILE
#define GCM_CONFIG_FILE "config/gcm4dr.ini"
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

} // namespace

int main()
{
    using namespace DexRobot;

    std::string error;

    GCMServerRWMemConfig defaults;
    check(defaults.validate(error), "default config validates");
    check(defaults.pdoQueueDepth == 30000, "default pdo queue depth");
    check(defaults.pdoOutputQueueDepth == 1000, "default pdo output depth");
    check(defaults.sdoQueueDepth == 10000, "default sdo queue depth");
    check(defaults.sdoResponseQueueDepth == 10000, "default sdo response depth");
    check(defaults.maxSlaves == 16, "default max slaves");
    check(defaults.pdoInputBytes == 1024, "default pdo input bytes");
    check(defaults.pdoOutputBytes == 512, "default pdo output bytes");
    check(defaults.sdoDataBytes == 256, "default sdo data bytes");
    check(defaults.pdoLayoutVersion == 1, "default pdo layout version");
    check(defaults.sdoLayoutVersion == 1, "default sdo layout version");
    check(defaults.slaveGroupEdition == 0, "default slave group edition");

    GCMServerRWMemConfig overCap;
    overCap.pdoQueueDepth = GCMServerRWMemConfig::MAX_PDO_QUEUE_DEPTH + 1;
    check(!overCap.validate(error), "over-cap queue depth rejected");

    GCMServerRWMemConfig zeroPdoVersion;
    zeroPdoVersion.pdoLayoutVersion = 0;
    check(!zeroPdoVersion.validate(error), "zero pdo layout version rejected");

    GCMServerRWMemConfig zeroSdoVersion;
    zeroSdoVersion.sdoLayoutVersion = 0;
    check(!zeroSdoVersion.validate(error), "zero sdo layout version rejected");

    IniConfig ini;
    check(ini.load(GCM_CONFIG_FILE, error), "load config/gcm4dr.ini");

    uint32_t value = 0;
    check(ini.getUInt("ipc", "pdo_queue_depth", value, error) && value == 30000,
          "read pdo_queue_depth");
    check(ini.getUInt("ipc", "pdo_output_queue_depth", value, error) && value == 1000,
          "read pdo_output_queue_depth");
    check(ini.getUInt("ipc", "sdo_queue_depth", value, error) && value == 10000,
          "read sdo_queue_depth");
    check(ini.getUInt("ipc", "max_slaves", value, error) && value == 16,
          "read max_slaves");
    check(ini.getUInt("ipc", "pdo_layout_version", value, error) && value == 1,
          "read pdo_layout_version");
    check(ini.getUInt("ipc", "slave_group_edition", value, error) && value == 0,
          "read slave_group_edition");

    check(ini.getUInt("sdo", "cyclic_mailbox", value, error) && value == 1,
          "read sdo cyclic_mailbox");
    check(ini.getUInt("sdo", "mailbox_ops_per_cycle", value, error) && value == 1,
          "read sdo mailbox_ops_per_cycle");
    check(ini.getUInt("sdo", "mailbox_guard_us", value, error) && value == 200,
          "read sdo mailbox_guard_us");
    check(ini.getUInt("sdo", "cyclic_timeout_us", value, error) && value == 20000,
          "read sdo cyclic_timeout_us");
    check(ini.getUInt("sdo", "blocking_timeout_us", value, error) && value == 1200,
          "read sdo blocking_timeout_us");

    std::string esiPath;
    check(ini.getString("esi", "path", esiPath, error)
              && esiPath == "/etc/dexrobot/esi",
          "read esi path");
    check(ini.getUInt("esi", "required", value, error) && value == 0,
          "read esi required");

    check(ini.getUInt("global", "strict_slave_mode", value, error)
              && value == 1,
          "read strict_slave_mode");
    check(!ini.has("global", "strict_complete_slave_mode"),
          "strict_complete moved to devices.ini");
    std::string deviceConfig;
    check(ini.getString("global", "device_config", deviceConfig, error)
              && deviceConfig == "/etc/dexrobot/devices.ini",
          "read device_config");

    bool strictSlave = false;
    check(ini.getBool("global", "strict_slave_mode", strictSlave, error)
              && strictSlave,
          "read strict_slave_mode as bool");

    const auto sections = ini.sections();
    check(std::find(sections.begin(), sections.end(), "global") != sections.end()
              && std::find(sections.begin(), sections.end(), "esi") != sections.end(),
          "enumerate INI sections");

    check(!ini.getUInt("ipc", "does_not_exist", value, error),
          "missing key rejected");

    {
        std::ofstream bad("/tmp/grcm_ipc_config_bad.ini");
        bad << "[ipc]\npdo_queue_depth = abc\n";
    }

    IniConfig badIni;
    check(badIni.load("/tmp/grcm_ipc_config_bad.ini", error),
          "load invalid-value INI");
    check(!badIni.getUInt("ipc", "pdo_queue_depth", value, error),
          "invalid integer rejected");

    IniConfig missingIni;
    check(!missingIni.load("/tmp/grcm_ipc_config_missing.ini", error),
          "missing file rejected");

    {
        std::ofstream badBool("/tmp/grcm_ipc_config_bad_bool.ini");
        badBool << "[global]\nstrict_slave_mode = maybe\n";
    }

    IniConfig boolIni;
    check(boolIni.load("/tmp/grcm_ipc_config_bad_bool.ini", error),
          "load invalid-boolean INI");
    bool parsedBool = false;
    check(!boolIni.getBool("global", "strict_slave_mode", parsedBool, error),
          "invalid boolean rejected");

    std::remove("/tmp/grcm_ipc_config_bad.ini");
    std::remove("/tmp/grcm_ipc_config_bad_bool.ini");

    if (failures == 0)
        std::printf("ipc config tests passed\n");
    else
        std::printf("ipc config tests FAILED: %d\n", failures);

    return failures == 0 ? 0 : 1;
}
