/**
* This software is dual-licensed under GPLv3 and a commercial
* license. See the file LICENSE.md distributed with this software for
* full license information.
*
* Date: Oct 23rd, 2026
* Author: Zuo, Ruoyu
*
**/

#pragma once

#include <cstdint>
#include <map>
#include <string>

namespace DexRobot
{

// Minimal INI reader used for /etc/dexrobot/gcm4dr.ini.
// Supports [sections], key = value, # and ; comments.
class IniConfig final
{
public:
    bool load(const std::string &path, std::string &error);

    [[nodiscard]] bool has(const std::string &section,
                           const std::string &key) const;

    // Parses the value as an unsigned integer (decimal or 0x-prefixed).
    bool getUInt(const std::string &section, const std::string &key,
                 uint32_t &value, std::string &error) const;

    // Returns the value as-is (already trimmed by the parser).
    bool getString(const std::string &section, const std::string &key,
                   std::string &value, std::string &error) const;

private:
    std::map<std::string, std::map<std::string, std::string>> values_;
};

} // namespace DexRobot
