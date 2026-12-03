/**
* Copyright (C) 2025 - 2027 DexRobot CO., LTD. China
*
* This software is dual-licensed under GPLv3 and a commercial license.
* See the file LICENSE.md distributed with this software for full
* license information.
*
* Date: Oct 23rd, 2026
* Author: Zuo, Ruoyu
*
**/

#pragma once

#include <deque>
#include <string>
#include <memory>
#include "typedefs.hxx"
#include "logger.hxx"

namespace DexRobot
{

enum ConnAdapterState
{
    NOT_AVAILABLE = 0,
    AVAILABLE,
    READY,
    READY_WITH_INFO,
    NOT_READY,
    BUSY,
    BUSY_WITH_INFO,
    BUSY_WITH_ERROR,
    CLOSED
};

class IConnAdapter
{
public:
    using PTR = std::shared_ptr<IConnAdapter>;
    static PTR createInstance(const std::string & interface, AdapterType adapterType);

private:
    class InternalErrorList final
    {
    public:
        using iterator = std::deque<ErrorInfo>::const_iterator;
        using rev_iterator = std::deque<ErrorInfo>::const_reverse_iterator;

        InternalErrorList()
            : cursor(actual_errors.begin())
        {
        }

        ~InternalErrorList() = default;

        [[nodiscard]] bool empty() const
        {
            return this->actual_errors.empty();
        }

        [[nodiscard]] size_t size() const
        {
            return this->actual_errors.size();
        }

        void clear()
        {
            actual_errors.clear();
        }

        [[nodiscard]] const ErrorInfo & dummy() const
        {
            return this->dummy_error;
        }

        void emplace(const ErrorInfo & err)
        {
            actual_errors.emplace_back(err);
        }

        [[nodiscard]] const ErrorInfo & front() const
        {
            return actual_errors.front();
        }

        [[nodiscard]] const ErrorInfo & back() const
        {
            return actual_errors.back();
        }

        void pop_front()
        {
            actual_errors.pop_front();
        }

        void pop_back()
        {
            actual_errors.pop_back();
        }

        [[nodiscard]] iterator begin() const
        {
            return this->actual_errors.begin();
        }

        [[nodiscard]] iterator end() const
        {
            return this->actual_errors.end();
        }

        const ErrorInfo & next()
        {
            if (this->actual_errors.empty())
                return dummy_error;

            if (cursor == this->actual_errors.begin())
            {
                cursor = this->actual_errors.begin()++;
                return *(this->actual_errors.begin());
            }

            if (cursor == this->actual_errors.end())
            {
                return *(this->actual_errors.end());
            }

            const auto & error = *cursor;
            ++cursor;
            return error;
        }

    private:
        ErrorInfo dummy_error;
        std::deque<ErrorInfo> actual_errors;
        iterator cursor;
    };

public:
    IConnAdapter() = delete;
    explicit IConnAdapter(const std::string & interface);
    virtual ~IConnAdapter() = default;

    virtual AdapterType type() = 0;

    virtual bool start() = 0;
    virtual bool close() = 0;
    [[nodiscard]] bool isAvailable() const;

    virtual void listen(bool start) = 0;
    [[nodiscard]] virtual bool isListening() const = 0;

    [[nodiscard]] ConnAdapterState state() const;

    [[nodiscard]] const ErrorInfo & nextError();
    [[nodiscard]] const ErrorInfo & lastestError() const;
    [[nodiscard]] const std::string & latestErrorMessage() const;

    // TX/RX compatibility methods share one logger and one log level.
    void setTxLogLevel(LOG_LEVEL level) const;
    void setRxLogLevel(LOG_LEVEL level) const;
    void appendTxLog(const char*, LOG_LEVEL) const;
    void appendTxLog(const std::string&, LOG_LEVEL) const;
    void appendRxLog(const char*, LOG_LEVEL) const;
    void appendRxLog(const std::string&, LOG_LEVEL) const;

protected:
    void appendError(const ErrorInfo & error);

protected:
    ConnAdapterState current_state;
    std::string interface_name;
    InternalErrorList errors;

protected:
    // Derived classes and owned services reuse this instance; never create
    // another file logger for the same adapter.
    [[nodiscard]] Logger::PTR sharedLogger() const { return logger_; }

private:
    Logger::PTR logger_;
};

}
