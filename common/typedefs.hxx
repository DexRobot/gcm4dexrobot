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

#pragma once
//
// commondef.h - base definitions (aligned with DexLibCommon/interfaces/commondef.h)
//

#include <cstdint>
#include <string>

#ifdef WIN32
#define EXPORT_API_DX21 __declspec(dllexport)
#define IMPORT_API_DX21 __declspec(dllimport)

#ifdef BUILD_DLL   // building the SDK -> export symbols masked by DEXHAND_API
#define DEXHAND_API    EXPORT_API_DX21
#else              // using the SDK  -> import symbols masked by DEXHAND_API
#define DEXHAND_API    IMPORT_API_DX21
#endif

#else              // Linux: no explicit export/import attribute
#define DEXHAND_API
#endif

namespace DexRobot
{

// Log levels. Order must match DexLibCommon.
enum class LOG_LEVEL
{
    DX_CLOSE = 0,
    DX_FATAL,
    DX_ERROR,
    DX_WARN,
    DX_INFO,
    DX_DEBUG,
};

typedef enum
{
    INVALID   = 0x00,
    WIREDUSB  = 0x01,
    WLAN80211 = 0x02,
    COMMONUSB = 0x03, // Reserved for internal use, useless for common user
    BLUETOOTH = 0x04,
    WLAN_TCP  = 0x08,
    EtherCAT  = 0x16,
    EtherNET  = 0x32,
} AdapterType;

// Stable error codes. Append only; never reorder.
enum class ErrorCode : int32_t
{
    ERR_NONE = 0,
    ERR_ADAPTER_NA,
    ERR_DEV_TYPE_MISMATCH,
    ERR_CONN_LOST,
    ERR_CONN_TIMEOUT,
    ERR_BOOT_FAILURE,

    // EC-specific codes
    ERR_PERMISSION_DENIED,
    ERR_DEPENDENCY_MISSING,
    ERR_INTERFACE_NOT_FOUND,
    ERR_NO_SLAVE_FOUND,
    ERR_PDO_LAYOUT_MISMATCH,
    ERR_PDO_UNHEALTHY,
    ERR_STATE_TRANSITION_FAILED,
    ERR_SDO_ABORT,
    ERR_SII_INVALID,
    ERR_UPGRADE_FAILED,
    ERR_MAINTENANCE_BUSY,
    ERR_INTERNAL,
};

// Failure attribution.
enum class FaultDomain : uint8_t
{
    None = 0,
    Environment,
    Hardware,
    Configuration,
    Device,
    Sdk,
};

// EC connection stages.
enum class ConnectStage : uint8_t
{
    Idle = 0,
    Init,
    ConfigInit,
    ConfigMap,
    Identify,
    SafeOp,
    Op,
    Verify,
    Ready,
};

namespace Dex021
{

enum class ProductType : int
{
    UNSUPPORTED = -1,
    DX021_PRO = 0,
};

enum class AdapterType : int
{
    UNKNOWN = -1,
    EC_SOEM = 1,
};

// PDO layout version. The extent (byte sizes) is the dispatch key.
enum class PdoVersion : uint8_t
{
    UNKNOWN = 0,
    V1_0 = 1,
    V1_1 = 2,
};

}   // namespace Dex021

// Structured error. Text is for humans; code/domain/stage are for program logic.
struct ErrorInfo
{
    ErrorCode code = ErrorCode::ERR_NONE;
    FaultDomain domain = FaultDomain::None;
    ConnectStage stage = ConnectStage::Idle;

    std::string message;  // short, actionable
    std::string detail;   // slave, expected/actual, WKC, AL status, ...
    std::string remedy;   // suggested action
    int nativeCode = 0;   // pcap/errno/AL status if available
    uint64_t timestamp = 0;

    ErrorInfo() = default;
    ErrorInfo(const ErrorInfo & info)
    {
        code = info.code;
        domain = info.domain;
        stage = info.stage;
        message = info.message;
        detail = info.detail;
        remedy = info.remedy;
        nativeCode = info.nativeCode;
        timestamp = info.timestamp;
    }

    ErrorInfo & operator=(const ErrorInfo & info)
    {
        if (this == &info)
            return *this;

        code = info.code;
        domain = info.domain;
        stage = info.stage;
        message = info.message;
        detail = info.detail;
        remedy = info.remedy;
        nativeCode = info.nativeCode;
        timestamp = info.timestamp;

        return *this;
    }

    [[nodiscard]] bool ok() const { return code == ErrorCode::ERR_NONE; }
    explicit operator bool() const { return ok(); }
};

// Human-readable name for logs. Not for program logic.
inline const char* toString(const ErrorCode code)
{
    switch (code)
    {
        case ErrorCode::ERR_NONE:                     return "NONE";
        case ErrorCode::ERR_ADAPTER_NA:               return "ADAPTER_NA";
        case ErrorCode::ERR_DEV_TYPE_MISMATCH:        return "DEV_TYPE_MISMATCH";
        case ErrorCode::ERR_CONN_LOST:                return "CONN_LOST";
        case ErrorCode::ERR_CONN_TIMEOUT:             return "CONN_TIMEOUT";
        case ErrorCode::ERR_BOOT_FAILURE:             return "BOOT_FAILURE";
        case ErrorCode::ERR_PERMISSION_DENIED:        return "PERMISSION_DENIED";
        case ErrorCode::ERR_DEPENDENCY_MISSING:       return "DEPENDENCY_MISSING";
        case ErrorCode::ERR_INTERFACE_NOT_FOUND:      return "INTERFACE_NOT_FOUND";
        case ErrorCode::ERR_NO_SLAVE_FOUND:           return "NO_SLAVE_FOUND";
        case ErrorCode::ERR_PDO_LAYOUT_MISMATCH:      return "PDO_LAYOUT_MISMATCH";
        case ErrorCode::ERR_PDO_UNHEALTHY:            return "PDO_UNHEALTHY";
        case ErrorCode::ERR_STATE_TRANSITION_FAILED:  return "STATE_TRANSITION_FAILED";
        case ErrorCode::ERR_SDO_ABORT:                return "SDO_ABORT";
        case ErrorCode::ERR_SII_INVALID:              return "SII_INVALID";
        case ErrorCode::ERR_UPGRADE_FAILED:           return "UPGRADE_FAILED";
        case ErrorCode::ERR_MAINTENANCE_BUSY:         return "MAINTENANCE_BUSY";
        case ErrorCode::ERR_INTERNAL:                 return "INTERNAL";
    }

    return "UNKNOWN";
}

}   // namespace DexRobot
