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

#include <mutex>
#include <string>
#include <memory>
#include <fstream>
#include <condition_variable>
#include "typedefs.hxx"

namespace DexRobot
{

class Logger final
{
public:
    using PTR = std::shared_ptr<Logger>;

    enum class State
    {
        INVALID = 0,
        OPENED,
        CLOSED,
    };

    enum class Type
    {
        TX,
        RX,
    };

public:
    static PTR createInstance(Type logType, LOG_LEVEL level=LOG_LEVEL::DX_ERROR);

private:
    static const char * TX_NAME_PREFIX;
    static const char * RX_NAME_PREFIX;
    static const uint32_t MAX_ROW_COUNT;
    static const uint32_t MAX_FILE_SIZE;  // as in kilo-bytes

public:
    Logger() = delete;
    ~Logger();

    [[nodiscard]] State state() const { return this->log_state; }
    [[nodiscard]] LOG_LEVEL logLevel() const { return this->log_level; }
    void setLevel(const LOG_LEVEL level) { this->log_level = level; }

    void writeLine(const char *);
    void writeLine(const std::string &);

    void operator<<(const char *);
    void operator<<(const std::string &);

    void split();

private:
    Type log_type;
    LOG_LEVEL   log_level;
    State       log_state;

    char log_file[256];
    std::ofstream file_stream;
    uint32_t curr_row_count;

    std::mutex mtx;
    std::condition_variable cv;

private:
    explicit Logger(Type, LOG_LEVEL level);
};

}
