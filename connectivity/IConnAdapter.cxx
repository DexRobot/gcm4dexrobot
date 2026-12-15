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

#include "IConnAdapter.hxx"
#include "ECAdapter.hxx"

namespace DexRobot
{

IConnAdapter::PTR IConnAdapter::createInstance(const std::string &interface,
                                               const AdapterType adapterType)
{
    switch (adapterType)
    {
    case EtherCAT:
        return std::make_shared<EC::ECAdapter>(interface);
    case EtherNET:
    default:
        return nullptr;
    }

}

IConnAdapter::IConnAdapter(const std::string &interface)
    : current_state(NOT_AVAILABLE), interface_name(interface),
      logger_(Logger::createInstance(Logger::Type::TX))
{
}

bool IConnAdapter::isAvailable() const
{
    return current_state != NOT_AVAILABLE && current_state != NOT_READY && current_state != CLOSED;
}

ConnAdapterState IConnAdapter::state() const
{
    return current_state;
}

void IConnAdapter::appendError(const ErrorInfo &error)
{
    if (this->errors.size() >= 512)
    {
        this->errors.pop_front();
    }

    this->errors.emplace(error);
}

const ErrorInfo &IConnAdapter::nextError()
{
    return this->errors.next();
}

const ErrorInfo &IConnAdapter::lastestError() const
{
    return this->errors.back();
}

const std::string &IConnAdapter::latestErrorMessage() const
{
    return this->errors.back().message;
}

void IConnAdapter::setTxLogLevel(const LOG_LEVEL level) const
{
    if (logger_ != nullptr)
    {
        logger_->setLevel(level);
    }

}

void IConnAdapter::setRxLogLevel(const LOG_LEVEL level) const
{
    if (logger_ != nullptr)
    {
        logger_->setLevel(level);
    }

}

void IConnAdapter::appendTxLog(const char *message, const LOG_LEVEL level) const
{
    if (logger_ != nullptr && level <= logger_->logLevel())
    {
        logger_->writeLine(std::string("[TX] ") + message);
    }

}

void IConnAdapter::appendTxLog(const std::string &message, const LOG_LEVEL level) const
{
    appendTxLog(message.c_str(), level);
}

void IConnAdapter::appendRxLog(const char *message, const LOG_LEVEL level) const
{
    if (logger_ != nullptr && level <= logger_->logLevel())
    {
        logger_->writeLine(std::string("[RX] ") + message);
    }

}

void IConnAdapter::appendRxLog(const std::string &message, const LOG_LEVEL level) const
{
    appendRxLog(message.c_str(), level);
}

} // namespace DexRobot
