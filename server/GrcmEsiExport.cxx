/**
 * SPDX-License-Identifier: Apache-2.0
 * Licensing notice updated December 3, 2026: Apache-2.0 client SDK scope.
 * Copyright (C) 2025 - 2027 DexRobot CO., LTD. China
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     https://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 *
 * See LICENSE.md for project scope and LICENSES/Apache-2.0.txt for the text.
 **/

#include "GrcmEsiExport.hxx"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <utility>

namespace DexRobot
{

namespace
{

class WireReader
{
  public:
    WireReader(const uint8_t *data, const size_t size) : p_(data), end_(data + size)
    {
    }

    [[nodiscard]] bool done() const
    {
        return p_ >= end_;
    }

    bool varint(uint64_t &value)
    {
        value = 0;
        for (int shift = 0; shift < 64 && p_ < end_; shift += 7)
        {
            const uint8_t byte = *p_++;
            value |= static_cast<uint64_t>(byte & 0x7Fu) << shift;
            if ((byte & 0x80u) == 0)
            {
                return true;
            }

        }

        return false;
    }

    bool bytes(const uint8_t *&data, size_t &size)
    {
        uint64_t length = 0;
        if (!varint(length) || length > static_cast<uint64_t>(end_ - p_))
        {
            return false;
        }

        data = p_;
        size = static_cast<size_t>(length);
        p_ += length;
        return true;
    }

    bool skip(const uint32_t wireType)
    {
        switch (wireType)
        {
        case 0:
        {
            uint64_t ignored = 0;
            return varint(ignored);
        }

        case 1:
            if (end_ - p_ < 8)
            {
                return false;
            }

            p_ += 8;
            return true;
        case 2:
        {
            const uint8_t *ignored = nullptr;
            size_t length = 0;
            return bytes(ignored, length);
        }

        case 5:
            if (end_ - p_ < 4)
            {
                return false;
            }

            p_ += 4;
            return true;
        default:
            return false;
        }

    }

  private:
    const uint8_t *p_ = nullptr;
    const uint8_t *end_ = nullptr;
};

bool parseConfig(const uint8_t *data, const size_t size, GrcmEsiMap &out)
{
    WireReader reader(data, size);
    while (!reader.done())
    {
        uint64_t key = 0;
        if (!reader.varint(key))
        {
            return false;
        }

        const uint32_t field = static_cast<uint32_t>(key >> 3);
        const uint32_t wire = static_cast<uint32_t>(key & 0x07u);
        if (wire != 0)
        {
            if (!reader.skip(wire))
            {
                return false;
            }

            continue;
        }

        uint64_t value = 0;
        if (!reader.varint(value))
        {
            return false;
        }

        if (field == 5)
        {
            out.pdoInputBytes = static_cast<uint32_t>(value);
        }
        else if (field == 6)
        {
            out.pdoOutputBytes = static_cast<uint32_t>(value);
        }

    }

    return true;
}

bool parseSlave(const uint8_t *data, const size_t size, GrcmEsiSlave &out)
{
    WireReader reader(data, size);
    while (!reader.done())
    {
        uint64_t key = 0;
        if (!reader.varint(key))
        {
            return false;
        }

        const uint32_t field = static_cast<uint32_t>(key >> 3);
        const uint32_t wire = static_cast<uint32_t>(key & 0x07u);

        if (wire == 2)
        {
            const uint8_t *bytes = nullptr;
            size_t length = 0;
            if (!reader.bytes(bytes, length))
            {
                return false;
            }

            if (field == 9)
            {
                out.deviceType.assign(reinterpret_cast<const char *>(bytes), length);
            }

            continue;
        }

        if (wire != 0)
        {
            if (!reader.skip(wire))
            {
                return false;
            }

            continue;
        }

        uint64_t value = 0;
        if (!reader.varint(value))
        {
            return false;
        }

        switch (field)
        {
        case 1:
            out.slave = static_cast<uint32_t>(value);
            break;
        case 2:
            out.inputOffset = static_cast<uint32_t>(value);
            break;
        case 3:
            out.inputLength = static_cast<uint32_t>(value);
            break;
        case 4:
            out.outputOffset = static_cast<uint32_t>(value);
            break;
        case 5:
            out.outputLength = static_cast<uint32_t>(value);
            break;
        case 6:
            out.vendorId = static_cast<uint32_t>(value);
            break;
        case 7:
            out.productId = static_cast<uint32_t>(value);
            break;
        case 8:
            out.revision = static_cast<uint32_t>(value);
            break;
        default:
            break;
        }

    }

    return true;
}

std::string hex32(const uint32_t value)
{
    char buf[16];
    std::snprintf(buf, sizeof(buf), "0x%08X", static_cast<unsigned>(value));
    return buf;
}

std::string xmlEscape(const std::string &text)
{
    std::string out;
    out.reserve(text.size());
    for (const char c : text)
    {
        switch (c)
        {
        case '&':
            out += "&amp;";
            break;
        case '<':
            out += "&lt;";
            break;
        case '>':
            out += "&gt;";
            break;
        case '"':
            out += "&quot;";
            break;
        case '\'':
            out += "&apos;";
            break;
        default:
            out += c;
            break;
        }

    }

    return out;
}

std::string displayName(const GrcmEsiSlave &slave)
{
    if (!slave.deviceType.empty())
    {
        return slave.deviceType;
    }

    return "GCM EC slave " + std::to_string(slave.slave);
}

std::string fileNameFor(const GrcmEsiSlave &slave)
{
    char buf[96];
    std::snprintf(buf, sizeof(buf), "esi_%08X_%08X_%08X.xml", static_cast<unsigned>(slave.vendorId),
                  static_cast<unsigned>(slave.productId), static_cast<unsigned>(slave.revision));
    return buf;
}

std::string pdoEntries(const uint32_t baseIndex, const uint32_t bytes, const char *label)
{
    if (bytes == 0)
    {
        return {};
    }

    std::ostringstream out;
    for (uint32_t i = 0; i < bytes; ++i)
    {
        out << "          <Entry>\n"
            << "            <Index>" << hex32(baseIndex + i) << "</Index>\n"
            << "            <SubIndex>0</SubIndex>\n"
            << "            <BitLen>8</BitLen>\n"
            << "            <Name>" << label << " " << i << "</Name>\n"
            << "            <DataType>USINT</DataType>\n"
            << "          </Entry>\n";
    }

    return out.str();
}

} // namespace

bool parseGrcmSegmentMap(const uint8_t *data, const size_t size, GrcmEsiMap &out,
                         std::string &error)
{
    out = GrcmEsiMap{};
    if (data == nullptr || size == 0)
    {
        error = "empty SegmentDescriptor";
        return false;
    }

    WireReader reader(data, size);
    while (!reader.done())
    {
        uint64_t key = 0;
        if (!reader.varint(key))
        {
            error = "malformed SegmentDescriptor";
            return false;
        }

        const uint32_t field = static_cast<uint32_t>(key >> 3);
        const uint32_t wire = static_cast<uint32_t>(key & 0x07u);

        if (wire == 2)
        {
            const uint8_t *bytes = nullptr;
            size_t length = 0;
            if (!reader.bytes(bytes, length))
            {
                error = "malformed length-delimited field";
                return false;
            }

            if (field == 4)
            {
                if (!parseConfig(bytes, length, out))
                {
                    error = "malformed IpcConfig";
                    return false;
                }

            }
            else if (field == 16)
            {
                GrcmEsiSlave slave;
                if (!parseSlave(bytes, length, slave))
                {
                    error = "malformed SlaveLayout";
                    return false;
                }

                out.slaves.push_back(std::move(slave));
            }
            else if (field == 17)
            {
                out.groupName.assign(reinterpret_cast<const char *>(bytes), length);
            }

            continue;
        }

        if (!reader.skip(wire))
        {
            error = "malformed SegmentDescriptor field";
            return false;
        }

    }

    return true;
}

bool renderGrcmEsiXml(const GrcmEsiSlave &slave, const GrcmEsiMap &map, std::string &xml,
                      std::string &error)
{
    if (slave.vendorId == 0 || slave.productId == 0)
    {
        error = "slave identity is incomplete (vendor/product is zero)";
        return false;
    }

    const std::string name = xmlEscape(displayName(slave));
    const std::string group = xmlEscape(map.groupName.empty() ? "GCM4DR IO map" : map.groupName);

    std::ostringstream out;
    out << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        << "<!-- Generated by GCM4DR from the runtime IO map for group '" << group
        << "'. This is a generated description, not a vendor ESI. "
        << "-->\n"
        << "<EtherCATInfo>\n"
        << "  <Vendor>\n"
        << "    <Id>" << hex32(slave.vendorId) << "</Id>\n"
        << "  </Vendor>\n"
        << "  <Descriptions>\n"
        << "    <Groups>\n"
        << "      <Group>\n"
        << "        <Type>" << group << "</Type>\n"
        << "      </Group>\n"
        << "    </Groups>\n"
        << "    <Devices>\n"
        << "      <Device Physics=\"YY\">\n"
        << "        <Type ProductCode=\"" << hex32(slave.productId) << "\" RevisionNo=\""
        << hex32(slave.revision) << "\">" << name << "</Type>\n"
        << "        <Name>" << name << "</Name>\n"
        << "        <GroupType>" << group << "</GroupType>\n"
        << "        <Fmmu>Outputs</Fmmu>\n"
        << "        <Fmmu>Inputs</Fmmu>\n"
        << "        <Sm StartAddress=\"#x1000\" DefaultSize=\"128\" "
           "ControlByte=\"#x26\" Enable=\"1\">MBoxOut</Sm>\n"
        << "        <Sm StartAddress=\"#x1400\" DefaultSize=\"128\" "
           "ControlByte=\"#x22\" Enable=\"1\">MBoxIn</Sm>\n";

    if (slave.outputLength > 0)
    {
        out << "        <Sm StartAddress=\"#x1800\" DefaultSize=\"" << slave.outputLength
            << "\" ControlByte=\"#x64\" Enable=\"1\">Outputs</Sm>\n";
    }

    if (slave.inputLength > 0)
    {
        out << "        <Sm StartAddress=\"#x1C00\" DefaultSize=\"" << slave.inputLength
            << "\" ControlByte=\"#x20\" Enable=\"1\">Inputs</Sm>\n";
    }

    out << "        <Mailbox DataLinkLayer=\"true\">\n"
        << "          <CoE/>\n"
        << "        </Mailbox>\n";

    if (slave.outputLength > 0)
    {
        out << "        <RxPdo Sm=\"2\" Fixed=\"1\" Mandatory=\"1\">\n"
            << "          <Index>#x1600</Index>\n"
            << "          <Name>Outputs</Name>\n"
            << pdoEntries(0x6000, slave.outputLength, "Output byte") << "        </RxPdo>\n";
    }

    if (slave.inputLength > 0)
    {
        out << "        <TxPdo Sm=\"3\" Fixed=\"1\" Mandatory=\"1\">\n"
            << "          <Index>#x1A00</Index>\n"
            << "          <Name>Inputs</Name>\n"
            << pdoEntries(0x7000, slave.inputLength, "Input byte") << "        </TxPdo>\n";
    }

    out << "      </Device>\n"
        << "    </Devices>\n"
        << "  </Descriptions>\n"
        << "</EtherCATInfo>\n";

    xml = out.str();
    return true;
}

bool writeGrcmEsiXmlFiles(const GrcmEsiMap &map, const std::string &directory, size_t &fileCount,
                          std::string &error)
{
    fileCount = 0;
    if (directory.empty())
    {
        error = "output directory is empty";
        return false;
    }

    std::error_code ec;
    std::filesystem::create_directories(directory, ec);
    if (ec)
    {
        error = "cannot create directory '" + directory + "': " + ec.message();
        return false;
    }

    // One ESI document per EC-slave type. Instances of the same type share it;
    // use the largest process-data slices observed in the group.
    std::map<std::string, GrcmEsiSlave> unique;
    for (const GrcmEsiSlave &slave : map.slaves)
    {
        if (slave.vendorId == 0 || slave.productId == 0)
        {
            continue;
        }

        char key[96];
        std::snprintf(key, sizeof(key), "%08X/%08X/%08X", static_cast<unsigned>(slave.vendorId),
                      static_cast<unsigned>(slave.productId),
                      static_cast<unsigned>(slave.revision));

        auto it = unique.find(key);
        if (it == unique.end())
        {
            unique.emplace(key, slave);
        }
        else
        {
            it->second.inputLength = std::max(it->second.inputLength, slave.inputLength);
            it->second.outputLength = std::max(it->second.outputLength, slave.outputLength);
        }

    }

    if (unique.empty())
    {
        error = "the IO map has no EC slave with a usable identity";
        return false;
    }

    for (const auto &entry : unique)
    {
        std::string xml;
        if (!renderGrcmEsiXml(entry.second, map, xml, error))
        {
            return false;
        }

        const std::filesystem::path path =
            std::filesystem::path(directory) / fileNameFor(entry.second);

        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        if (!file)
        {
            error = "cannot open '" + path.string() + "' for writing";
            return false;
        }

        file.write(xml.data(), static_cast<std::streamsize>(xml.size()));
        if (!file)
        {
            error = "cannot write '" + path.string() + "'";
            return false;
        }

        ++fileCount;
    }

    return true;
}

} // namespace DexRobot
