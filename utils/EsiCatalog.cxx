/**
 * Copyright (C) 2025 - 2027 DexRobot CO., LTD. China
 *
 * This software is dual-licensed under GPLv3 and a commercial
 * license. See the file LICENSE.md distributed with this software for
 * full license information.
 *
 * Date: Nov 17th, 2026
 * Author: Zuo, Ruoyu
 *
 **/

#include "EsiCatalog.hxx"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <system_error>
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

// Device/Type entries are the only thing we look for; comments could contain
// a second copy of them and must not be parsed.
void stripComments(std::string &xml)
{
    size_t pos = 0;
    while ((pos = xml.find("<!--", pos)) != std::string::npos)
    {
        const auto end = xml.find("-->", pos + 4);
        if (end == std::string::npos)
        {
            xml.erase(pos);
            return;
        }

        xml.replace(pos, end + 3 - pos, " ");
    }

}

bool isTagBoundary(const char c)
{
    return c == '>' || std::isspace(static_cast<unsigned char>(c)) != 0;
}

// Accepts "#x1234", "0x1234" (any case) and plain decimal.
bool parseEsiNumber(const std::string &raw, uint32_t &value)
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

// Finds name="value" (or name='value') inside an opening tag. A match is only
// accepted on an attribute boundary so "Code" cannot match "ProductCode".
bool findAttribute(const std::string &tag, const std::string &name, std::string &value)
{
    size_t pos = 0;
    while ((pos = tag.find(name, pos)) != std::string::npos)
    {
        const bool boundaryBefore =
            pos == 0 || std::isspace(static_cast<unsigned char>(tag[pos - 1])) != 0;

        size_t cursor = pos + name.size();
        while (cursor < tag.size() && std::isspace(static_cast<unsigned char>(tag[cursor])) != 0)
        {
            ++cursor;
        }

        if (boundaryBefore && cursor < tag.size() && tag[cursor] == '=')
        {
            ++cursor;
            while (cursor < tag.size() &&
                   std::isspace(static_cast<unsigned char>(tag[cursor])) != 0)
            {
                ++cursor;
            }

            if (cursor < tag.size() && (tag[cursor] == '"' || tag[cursor] == '\''))
            {
                const char quote = tag[cursor++];
                const auto end = tag.find(quote, cursor);
                if (end == std::string::npos)
                {
                    return false;
                }

                value = tag.substr(cursor, end - cursor);
                return true;
            }

        }

        pos = cursor;
    }

    return false;
}

} // namespace

bool EsiCatalog::load(const std::string &path, std::string &error)
{
    devices_.clear();

    std::error_code ec;
    const auto status = std::filesystem::status(path, ec);
    if (ec || !std::filesystem::exists(status))
    {
        error = "cannot open ESI path '" + path + "'";
        return false;
    }

    if (std::filesystem::is_regular_file(status))
    {
        return loadFile(path, error);
    }

    if (!std::filesystem::is_directory(status))
    {
        error = "ESI path is neither a file nor a directory: '" + path + "'";
        return false;
    }

    std::vector<std::filesystem::path> files;
    std::filesystem::directory_iterator iterator(path, ec);
    if (ec)
    {
        error = "cannot read ESI directory '" + path + "': " + ec.message();
        return false;
    }

    for (const auto &entry : iterator)
    {
        if (!entry.is_regular_file())
        {
            continue;
        }

        std::string extension = entry.path().extension().string();
        std::transform(extension.begin(), extension.end(), extension.begin(),
                       [](const unsigned char c)
                       {
                           return static_cast<char>(std::tolower(c));
                       });

        if (extension == ".xml" || extension == ".esi")
        {
            files.push_back(entry.path());
        }

    }

    std::sort(files.begin(), files.end());

    if (files.empty())
    {
        error = "no ESI files (*.xml, *.esi) in '" + path + "'";
        return false;
    }

    for (const auto &file : files)
    {
        if (!loadFile(file.string(), error))
        {
            return false;
        }

    }

    return true;
}

bool EsiCatalog::loadFile(const std::string &path, std::string &error)
{
    std::ifstream input(path, std::ios::binary);
    if (!input)
    {
        error = "cannot open ESI file '" + path + "'";
        return false;
    }

    std::string xml((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    stripComments(xml);

    const auto malformed = [&](const std::string &what) -> bool
    {
        error = path + ": " + what;
        return false;
    };

    // <Vendor><Id>#x1</Id></Vendor>
    const auto vendor = xml.find("<Vendor");
    if (vendor == std::string::npos)
    {
        return malformed("missing <Vendor>");
    }

    const auto vendorOpenEnd = xml.find('>', vendor);
    if (vendorOpenEnd == std::string::npos)
    {
        return malformed("malformed <Vendor>");
    }

    const auto vendorClose = xml.find("</Vendor>", vendorOpenEnd);
    if (vendorClose == std::string::npos)
    {
        return malformed("missing </Vendor>");
    }

    const auto id = xml.find("<Id", vendorOpenEnd);
    if (id == std::string::npos || id > vendorClose)
    {
        return malformed("missing <Vendor><Id>");
    }

    const auto idOpenEnd = xml.find('>', id);
    const auto idClose = xml.find("</Id>", idOpenEnd);
    if (idOpenEnd == std::string::npos || idClose == std::string::npos || idClose > vendorClose)
    {
        return malformed("malformed <Vendor><Id>");
    }

    uint32_t vendorId = 0;
    if (!parseEsiNumber(xml.substr(idOpenEnd + 1, idClose - idOpenEnd - 1), vendorId))
    {
        return malformed("invalid <Vendor><Id>");
    }

    // <Devices> ... <Device><Type ...>name</Type> ... </Devices>
    const auto devices = xml.find("<Devices", vendorClose);
    if (devices == std::string::npos)
    {
        return malformed("missing <Devices>");
    }

    const auto devicesOpenEnd = xml.find('>', devices);
    const auto devicesClose = xml.find("</Devices>", devicesOpenEnd);
    if (devicesOpenEnd == std::string::npos || devicesClose == std::string::npos)
    {
        return malformed("malformed <Devices>");
    }

    size_t pos = devicesOpenEnd + 1;
    size_t count = 0;

    while (true)
    {
        const auto device = xml.find("<Device", pos);
        if (device == std::string::npos || device >= devicesClose)
        {
            break;
        }

        // Reject a longer element name such as <DeviceSettings>.
        if (device + 7 >= xml.size() || !isTagBoundary(xml[device + 7]))
        {
            pos = device + 7;
            continue;
        }

        const auto deviceOpenEnd = xml.find('>', device);
        if (deviceOpenEnd == std::string::npos || deviceOpenEnd > devicesClose)
        {
            return malformed("malformed <Device>");
        }

        const auto deviceClose = xml.find("</Device>", deviceOpenEnd);
        if (deviceClose == std::string::npos || deviceClose > devicesClose)
        {
            return malformed("missing </Device>");
        }

        // The first <Type> directly inside <Device> is the identity entry;
        // the <Type> under <Groups> is outside this range.
        const auto type = xml.find("<Type", deviceOpenEnd);
        if (type == std::string::npos || type >= deviceClose)
        {
            return malformed("<Device> without <Type>");
        }

        if (type + 5 >= xml.size() || !isTagBoundary(xml[type + 5]))
        {
            return malformed("malformed <Type>");
        }

        const auto typeOpenEnd = xml.find('>', type);
        if (typeOpenEnd == std::string::npos || typeOpenEnd > deviceClose)
        {
            return malformed("malformed <Type>");
        }

        const bool selfClosing = typeOpenEnd > type && xml[typeOpenEnd - 1] == '/';
        const std::string typeTag = xml.substr(type, typeOpenEnd - type + 1);

        std::string rawProduct;
        if (!findAttribute(typeTag, "ProductCode", rawProduct))
        {
            return malformed("<Device><Type> without ProductCode");
        }

        uint32_t productCode = 0;
        if (!parseEsiNumber(rawProduct, productCode))
        {
            return malformed("invalid ProductCode '" + rawProduct + "'");
        }

        uint32_t revisionNo = 0;
        std::string rawRevision;
        if (findAttribute(typeTag, "RevisionNo", rawRevision) &&
            !parseEsiNumber(rawRevision, revisionNo))
        {
            return malformed("invalid RevisionNo '" + rawRevision + "'");
        }

        std::string typeName;
        if (!selfClosing)
        {
            const auto typeClose = xml.find("</Type>", typeOpenEnd);
            if (typeClose == std::string::npos || typeClose > deviceClose)
            {
                return malformed("missing </Type>");
            }

            typeName = trim(xml.substr(typeOpenEnd + 1, typeClose - typeOpenEnd - 1));

            // The name is recorded in the shared-memory descriptor; keep it
            // bounded so an oversized ESI cannot inflate the segment.
            constexpr size_t MAX_TYPE_NAME = 64;
            if (typeName.size() > MAX_TYPE_NAME)
            {
                typeName.resize(MAX_TYPE_NAME);
            }

        }

        EsiDevice entry;
        entry.vendorId = vendorId;
        entry.productCode = productCode;
        entry.revisionNo = revisionNo;
        entry.typeName = std::move(typeName);
        entry.sourceFile = path;
        devices_.push_back(std::move(entry));
        ++count;

        pos = deviceClose + 9; // strlen("</Device>")
    }

    if (count == 0)
    {
        return malformed("no <Device> entries");
    }

    return true;
}

const EsiDevice *EsiCatalog::find(const uint32_t vendorId, const uint32_t productCode) const
{
    const auto it =
        std::find_if(devices_.begin(), devices_.end(),
                     [&](const EsiDevice &device)
                     {
                         return device.vendorId == vendorId && device.productCode == productCode;
                     });

    return it == devices_.end() ? nullptr : &*it;
}

EsiMatch EsiCatalog::match(const uint32_t vendorId, const uint32_t productCode,
                           const uint32_t revisionNo, const std::string &typeName) const
{
    // Strict identity first: every numeric field must agree.
    for (const EsiDevice &device : devices_)
    {
        if (device.vendorId == vendorId && device.productCode == productCode &&
            device.revisionNo == revisionNo)
        {
            return {&device, true};
        }

    }

    // Compatibility mapping by declared device type. When several ESI
    // editions share the type name, prefer the one that agrees on the most
    // numeric fields, then the one whose vendor id matches the EEPROM.
    if (typeName.empty())
    {
        return {};
    }

    const EsiDevice *best = nullptr;
    int bestScore = -1;
    bool bestVendorMatch = false;

    for (const EsiDevice &device : devices_)
    {
        if (device.typeName != typeName)
        {
            continue;
        }

        const int score = (device.vendorId == vendorId ? 1 : 0) +
                          (device.productCode == productCode ? 1 : 0) +
                          (device.revisionNo == revisionNo ? 1 : 0);
        const bool vendorMatch = device.vendorId == vendorId;

        if (best == nullptr || score > bestScore ||
            (score == bestScore && vendorMatch && !bestVendorMatch))
        {
            best = &device;
            bestScore = score;
            bestVendorMatch = vendorMatch;
        }

    }

    return {best, false};
}

bool EsiCatalog::hasVendor(const uint32_t vendorId) const
{
    return std::any_of(devices_.begin(), devices_.end(),
                       [&](const EsiDevice &device)
                       {
                           return device.vendorId == vendorId;
                       });

}

std::vector<const EsiDevice *> EsiCatalog::devicesForVendor(const uint32_t vendorId) const
{
    std::vector<const EsiDevice *> result;
    for (const EsiDevice &device : devices_)
    {
        if (device.vendorId == vendorId)
        {
            result.push_back(&device);
        }

    }

    return result;
}

} // namespace DexRobot
