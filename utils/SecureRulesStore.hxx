/**
 * Copyright (C) 2025 - 2027 DexRobot CO., LTD. China
 * Dual-licensed under GPL-3.0-only and a commercial license. See LICENSE.md.
 */
#pragma once
#include "PdoOutputLimits.hxx"
#include <filesystem>
#include <fstream>
#include <google/protobuf/util/json_util.h>
#include <set>

namespace DexRobot
{
// Called only during preparation, never by the PDO cycle.
inline bool loadSecureRules(const std::filesystem::path &directory, const std::string &key,
                            const std::vector<PdoOutputLimits::Field> &wire, size_t bytes,
                            bool declared, PdoOutputLimits &compiled, bool &found,
                            std::string &error, google::protobuf::Struct *snapshot = nullptr,
                            const std::vector<PdoOutputLimits::Field> *groupWire = nullptr,
                            uint16_t activeSlave = 0)
{
    found = false;
    try
    {
        std::error_code ec;
        if (!std::filesystem::exists(directory, ec))
        {
            if (ec)
            {
                throw std::runtime_error(ec.message());
            }

            return true;
        }

        google::protobuf::Struct selected;
        std::set<std::string> identities;
        size_t count = 0;
        for (const auto &entry : std::filesystem::directory_iterator(directory))
        {
            if (entry.path().extension() != ".json")
            {
                continue;
            }

            if (++count > 64)
            {
                throw std::runtime_error("At most 64 secure rule files are allowed");
            }

            if (!entry.is_regular_file() || entry.file_size() > 1024 * 1024)
            {
                throw std::runtime_error("Invalid/oversized rule file: " + entry.path().string());
            }

            std::ifstream input(entry.path(), std::ios::binary);
            if (!input)
            {
                throw std::runtime_error("Cannot read " + entry.path().string());
            }

            std::string json(1024 * 1024 + 1, '\0');
            input.read(json.data(), static_cast<std::streamsize>(json.size()));
            json.resize(static_cast<size_t>(input.gcount()));
            if (input.bad() || json.size() > 1024 * 1024)
            {
                throw std::runtime_error("Cannot read/oversized rule file");
            }

            google::protobuf::Struct document;
            const auto result = google::protobuf::util::JsonStringToMessage(json, &document);
            if (!result.ok())
            {
                throw std::runtime_error(entry.path().string() + ": " + result.ToString());
            }

            auto it = document.fields().find("device_key");
            if (it == document.fields().end() ||
                it->second.kind_case() != google::protobuf::Value::kStringValue)
            {
                throw std::runtime_error("Missing device_key in " + entry.path().string());
            }

            const auto identity = PdoOutputLimits::canonicalDeviceKey(it->second.string_value());
            if (identity.empty())
            {
                throw std::runtime_error("Invalid device_key in " + entry.path().string());
            }

            if (!identities.insert(identity).second)
            {
                throw std::runtime_error("Duplicate device_key: " + identity);
            }

            if (identity != key)
            {
                continue;
            }

            if (!declared)
            {
                throw std::runtime_error("Rule identity is not declared exactly in devices.ini: " +
                                         key);
            }

            std::vector<PdoOutputLimits::Field> typed;
            if (!PdoOutputLimits::schemaFields(document, wire, bytes, typed, error))
            {
                throw std::runtime_error(error);
            }

            const auto group = document.fields().find("group_outputs");
            if (group != document.fields().end())
            {
                if (!groupWire ||
                    !PdoOutputLimits::groupSchemaFields(document, *groupWire, typed, error))
                {
                    throw std::runtime_error(
                        groupWire ? error : "group_outputs requires active group context");
                }
            }
            else if (activeSlave != 0)
            {
                for (auto &field : typed)
                {
                    field.slave = activeSlave;
                    field.deviceKey = key;
                }
            }

            if (!compiled.compile(document, typed, error))
            {
                throw std::runtime_error(error);
            }

            // Optional schema identity must agree with the authoritative tuple.
            const auto id = document.fields().find("identity");
            if (id != document.fields().end())
            {
                const auto &fields = id->second.struct_value().fields();
                auto component = [&](const char *name)
                {
                    auto f = fields.find(name);
                    if (f == fields.end())
                    {
                        throw std::runtime_error("Incomplete schema identity");
                    }

                    size_t used = 0;
                    auto v = std::stoull(f->second.string_value(), &used, 0);
                    if (used != f->second.string_value().size() || v > UINT32_MAX)
                    {
                        throw std::runtime_error("Invalid schema identity");
                    }

                    return static_cast<uint32_t>(v);
                };

                if (PdoOutputLimits::deviceKey(component("vendor_id"), component("product_id"),
                                               component("revision")) != key)
                {
                    throw std::runtime_error("Schema identity conflicts with device_key");
                }
            }

            found = true;
            selected = std::move(document);
        }

        if (snapshot && found)
        {
            *snapshot = std::move(selected);
        }

        return true;
    }
    catch (const std::exception &e)
    {
        error = e.what();
        return false;
    }
}

} // namespace DexRobot
