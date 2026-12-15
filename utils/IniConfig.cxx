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

#include "IniConfig.hxx"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <fstream>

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

} // namespace

bool IniConfig::load(const std::string &path, std::string &error)
{
    values_.clear();
    sectionOrder_.clear();

    std::ifstream input(path);
    if (!input)
    {
        error = "cannot open '" + path + "'";
        return false;
    }

    std::string line;
    std::string section;
    unsigned lineNumber = 0;

    while (std::getline(input, line))
    {
        ++lineNumber;

        const std::string trimmed = trim(line);
        if (trimmed.empty() || trimmed[0] == '#' || trimmed[0] == ';')
        {
            continue;
        }

        if (trimmed.front() == '[' && trimmed.back() == ']')
        {
            section = trim(trimmed.substr(1, trimmed.size() - 2));
            if (section.empty())
            {
                error = "empty section at line " + std::to_string(lineNumber);
                return false;
            }

            if (std::find(sectionOrder_.begin(), sectionOrder_.end(), section) ==
                sectionOrder_.end())
            {
                sectionOrder_.push_back(section);
            }

            continue;
        }

        const auto separator = trimmed.find('=');
        if (separator == std::string::npos)
        {
            error = "expected key=value at line " + std::to_string(lineNumber);
            return false;
        }

        const std::string key = trim(trimmed.substr(0, separator));
        const std::string value = trim(trimmed.substr(separator + 1));

        if (key.empty())
        {
            error = "empty key at line " + std::to_string(lineNumber);
            return false;
        }

        if (section.empty())
        {
            error = "key outside a section at line " + std::to_string(lineNumber);
            return false;
        }

        values_[section][key] = value;
    }

    return true;
}

bool IniConfig::has(const std::string &section, const std::string &key) const
{
    const auto sectionIt = values_.find(section);
    if (sectionIt == values_.end())
    {
        return false;
    }

    return sectionIt->second.find(key) != sectionIt->second.end();
}

bool IniConfig::getUInt(const std::string &section, const std::string &key, uint32_t &value,
                        std::string &error) const
{
    const auto sectionIt = values_.find(section);
    if (sectionIt == values_.end())
    {
        error = "missing section [" + section + "]";
        return false;
    }

    const auto valueIt = sectionIt->second.find(key);
    if (valueIt == sectionIt->second.end())
    {
        error = "missing key " + key + " in [" + section + "]";
        return false;
    }

    errno = 0;
    char *end = nullptr;
    const unsigned long parsed = std::strtoul(valueIt->second.c_str(), &end, 0);

    if (errno == ERANGE || end == valueIt->second.c_str() || *end != '\0' || parsed > UINT32_MAX)
    {
        error = "invalid value for " + key + ": '" + valueIt->second + "'";
        return false;
    }

    value = static_cast<uint32_t>(parsed);
    return true;
}

bool IniConfig::getString(const std::string &section, const std::string &key, std::string &value,
                          std::string &error) const
{
    const auto sectionIt = values_.find(section);
    if (sectionIt == values_.end())
    {
        error = "missing section [" + section + "]";
        return false;
    }

    const auto valueIt = sectionIt->second.find(key);
    if (valueIt == sectionIt->second.end())
    {
        error = "missing key " + key + " in [" + section + "]";
        return false;
    }

    value = valueIt->second;
    return true;
}

bool IniConfig::getBool(const std::string &section, const std::string &key, bool &value,
                        std::string &error) const
{
    std::string text;
    if (!getString(section, key, text, error))
    {
        return false;
    }

    std::transform(text.begin(), text.end(), text.begin(),
                   [](const unsigned char c)
                   {
                       return static_cast<char>(std::tolower(c));
                   });

    if (text == "true" || text == "yes" || text == "on" || text == "1")
    {
        value = true;
        return true;
    }

    if (text == "false" || text == "no" || text == "off" || text == "0")
    {
        value = false;
        return true;
    }

    error = "invalid boolean for " + key + ": '" + text + "'";
    return false;
}

std::vector<std::string> IniConfig::sections() const
{
    return sectionOrder_;
}

} // namespace DexRobot
