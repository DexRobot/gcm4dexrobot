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

#include "logger.hxx"
#include "DateTimeUtils.hxx"

#include <cstdio>
#include <cstring>
#include <errno.h>
#include <filesystem>

#ifdef WIN32
#include <windows.h>
#else
#include <errno.h>
#endif

namespace DexRobot
{

#ifdef WIN32
const char *Logger::TX_NAME_PREFIX = ".\\log\\gcm4dr-tx-%s.log";
const char *Logger::RX_NAME_PREFIX = ".\\log\\gcm4dr-rx-%s.log";
#else
const char *Logger::TX_NAME_PREFIX = "./log/gcm4dr-tx-%s.log";
const char *Logger::RX_NAME_PREFIX = "./log/gcm4dr-rx-%s.log";
#endif

const uint32_t Logger::MAX_ROW_COUNT = 20000;
const uint32_t Logger::MAX_FILE_SIZE = 512;

Logger::PTR Logger::createInstance(Type type, const LOG_LEVEL level)
{
    const auto ptr = new Logger(type, level);
    auto instance = std::shared_ptr<Logger>(ptr);
    if (instance->state() != State::OPENED)
    {
        return nullptr;
    }

    return instance;
}

Logger::Logger(Type type, const LOG_LEVEL level)
    : log_type(type), log_level(level), log_state(State::INVALID), log_file{0}, curr_row_count(0)
{
    if (!std::filesystem::exists("log"))
    {
        if (!std::filesystem::create_directory("log"))
        {
            fprintf(stderr, "[ERROR]: ./log directory does not exist, and failed to be created.");
            return;
        }

    }

    auto strFileTs = timestamp_to_loc_string(current_timestamp(), MICROSECOND);
    strFileTs.erase(strFileTs.begin() + strFileTs.length() - 4, strFileTs.end());
    if (this->log_type == Type::RX)
    {
        sprintf(this->log_file, RX_NAME_PREFIX, strFileTs.c_str());
    }
    else
    {
        sprintf(this->log_file, TX_NAME_PREFIX, strFileTs.c_str());
    }

    try
    {
        if (!std::filesystem::exists(this->log_file))
        {
            this->file_stream.open(this->log_file);
        }
        else
        {
            this->file_stream.open(this->log_file, std::ios::app);
        }

        if (!this->file_stream.is_open())
        {
#ifdef WIN32
            auto errCode = strerror(static_cast<int>(::GetLastError()));
#else
            auto errCode = strerror(errno);
#endif
            fprintf(stderr, "[ERROR]: Failed to open log file %s, due to system error %s",
                    this->log_file, errCode);
            this->log_state = State::INVALID;
            return;
        }

    }
    catch (...)
    {
        fprintf(stderr, "[ERROR]: Failed to open log file ./log/%s", this->log_file);
        this->log_state = State::INVALID;
        return;
    }

    this->log_state = State::OPENED;
}

Logger::~Logger()
{
    std::unique_lock<std::mutex> lock(this->mtx);
    this->file_stream.close();
}

void Logger::writeLine(const char *info)
{
    if (this->curr_row_count >= MAX_FILE_SIZE)
    {
        split();
    }

    if (this->file_stream.is_open())
    {
        this->file_stream << "[" << timestamp_to_loc_string(current_timestamp(), MICROSECOND)
                          << "]: " << info << std::endl;
        curr_row_count++;
    }

}

void Logger::writeLine(const std::string &info)
{
    if (this->curr_row_count >= MAX_FILE_SIZE)
    {
        split();
    }

    if (this->file_stream.is_open())
    {
        this->file_stream << "[" << timestamp_to_loc_string(current_timestamp(), MICROSECOND)
                          << "]: " << info << std::endl;
        curr_row_count++;
    }

}

void Logger::operator<<(const char *info)
{
    this->writeLine(info);
}

void Logger::operator<<(const std::string &info)
{
    this->writeLine(info);
}

void Logger::split()
{
    auto strFileTs = timestamp_to_loc_string(current_timestamp(), MICROSECOND);
    strFileTs.erase(strFileTs.begin() + strFileTs.length() - 4, strFileTs.end());
    if (this->log_type == Type::RX)
    {
        sprintf(this->log_file, RX_NAME_PREFIX, strFileTs.c_str());
    }
    else
    {
        sprintf(this->log_file, TX_NAME_PREFIX, strFileTs.c_str());
    }

    this->file_stream.close();
    try
    {
        this->file_stream.open(this->log_file);
    }
    catch (...)
    {
        fprintf(stderr, "[ERROR]: Failed to open log file %s", this->log_file);
        this->log_state = State::INVALID;
        return;
    }

}

} // namespace DexRobot
