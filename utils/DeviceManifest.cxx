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

#include "IniConfig.hxx"

#include <algorithm>
#include <cctype>
#include <limits>
#include <utility>

namespace DexRobot
{

namespace
{

std::string trim(const std::string &value)
{
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos)
    {
        return {};
    }

    const auto last = value.find_last_not_of(" \t\r\n");
    return value.substr(first, last - first + 1);
}

// Accepts "#x1234", "0x1234" (any case) and plain decimal.
bool parseNumber(const std::string &raw, uint32_t &value)
{
    const std::string text = trim(raw);
    if (text.empty())
    {
        return false;
    }

    unsigned base = 10;
    size_t pos = 0;
    if (text.size() >= 2 && text[0] == '#' && (text[1] == 'x' || text[1] == 'X'))
    {
        base = 16;
        pos = 2;
    }
    else if (text.size() >= 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X'))
    {
        base = 16;
        pos = 2;
    }

    if (pos >= text.size())
    {
        return false;
    }

    uint64_t parsed = 0;
    for (; pos < text.size(); ++pos)
    {
        const char c = text[pos];
        unsigned digit;
        if (c >= '0' && c <= '9')
        {
            digit = static_cast<unsigned>(c - '0');
        }
        else if (base == 16 && c >= 'a' && c <= 'f')
        {
            digit = static_cast<unsigned>(c - 'a' + 10);
        }
        else if (base == 16 && c >= 'A' && c <= 'F')
        {
            digit = static_cast<unsigned>(c - 'A' + 10);
        }
        else
        {
            return false;
        }

        parsed = parsed * base + digit;
        if (parsed > UINT32_MAX)
        {
            return false;
        }

    }

    value = static_cast<uint32_t>(parsed);
    return true;
}

std::vector<std::string> split(const std::string &text, const char separator)
{
    std::vector<std::string> fields;
    size_t begin = 0;

    while (true)
    {
        const auto end = text.find(separator, begin);
        if (end == std::string::npos)
        {
            fields.push_back(text.substr(begin));
            break;
        }

        fields.push_back(text.substr(begin, end - begin));
        begin = end + 1;
    }

    return fields;
}

bool parseSlaveSpecs(const std::string &path, const std::string &section, const IniConfig &ini,
                     DeviceGroup &group, std::string &error)
{
    for (uint32_t index = 0;; ++index)
    {
        const std::string key = "slave" + std::to_string(index);
        if (!ini.has(section, key))
        {
            break;
        }

        std::string value;
        if (!ini.getString(section, key, value, error))
        {
            return false;
        }

        const auto fields = split(value, '|');
        if (fields.size() < 4 || fields.size() > 5)
        {
            error = path + ": [" + section + "] " + key +
                    ": expected vendor|product|revision|count|name";
            return false;
        }

        DeviceSlaveSpec spec;
        if (!parseNumber(fields[0], spec.vendorId) || !parseNumber(fields[1], spec.productId) ||
            !parseNumber(fields[2], spec.revision))
        {
            error = path + ": [" + section + "] " + key + ": invalid vendor/product/revision";
            return false;
        }

        uint32_t count = 0;
        if (!parseNumber(fields[3], count) || count == 0)
        {
            error = path + ": [" + section + "] " + key + ": count must be >= 1";
            return false;
        }

        spec.count = count;

        if (fields.size() == 5)
        {
            spec.name = trim(fields[4]);
        }

        group.slaves.push_back(std::move(spec));
    }

    if (group.slaves.empty())
    {
        error = path + ": [" + section + "] declares no slave entries";
        return false;
    }

    return true;
}

} // namespace

size_t DeviceGroup::totalSlaves() const noexcept
{
    size_t total = 0;
    for (const DeviceSlaveSpec &spec : slaves)
    {
        if (spec.count > std::numeric_limits<size_t>::max() - total)
        {
            return std::numeric_limits<size_t>::max();
        }

        total += spec.count;
    }

    return total;
}

bool DeviceManifest::load(const std::string &path, std::string &error)
{
    groups_.clear();

    IniConfig ini;
    if (!ini.load(path, error))
    {
        return false;
    }

    std::vector<DeviceGroup> groups;

    for (const std::string &section : ini.sections())
    {
        const bool legacy = section == "device";
        const bool named = section.rfind("device-", 0) == 0;
        if (!legacy && !named)
        {
            continue;
        }

        DeviceGroup group;

        std::string explicitName;
        if (ini.has(section, "name") && !ini.getString(section, "name", explicitName, error))
        {
            return false;
        }

        if (!explicitName.empty())
        {
            group.name = explicitName;
        }
        else if (named)
        {
            group.name = section.substr(7);
        }
        else
        {
            group.name = "device";
        }

        if (group.name.empty())
        {
            error = path + ": [" + section + "] has an empty device name";
            return false;
        }

        if (ini.has(section, "enable") && !ini.getBool(section, "enable", group.enabled, error))
        {
            return false;
        }

        if (ini.has(section, "strict_complete") &&
            !ini.getBool(section, "strict_complete", group.strictComplete, error))
        {
            return false;
        }

        if (!parseSlaveSpecs(path, section, ini, group, error))
        {
            return false;
        }

        const auto duplicate = std::find_if(groups.begin(), groups.end(),
                                            [&](const DeviceGroup &existing)
                                            {
                                                return existing.name == group.name;
                                            });

        if (duplicate != groups.end())
        {
            error = path + ": duplicate device group '" + group.name + "'";
            return false;
        }

        groups.push_back(std::move(group));
    }

    if (groups.empty())
    {
        error = path + ": no [device] or [device-<name>] sections";
        return false;
    }

    groups_ = std::move(groups);
    return true;
}

size_t DeviceManifest::enabledGroupCount() const noexcept
{
    size_t count = 0;
    for (const DeviceGroup &group : groups_)
    {
        if (group.enabled)
        {
            ++count;
        }

    }

    return count;
}

} // namespace DexRobot
