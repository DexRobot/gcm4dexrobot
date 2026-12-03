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

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

#include <unistd.h>

namespace
{

int failures = 0;

void check(const bool condition, const char *what)
{
    if (condition)
    {
        std::printf("ok:   %s\n", what);
    }
    else
    {
        std::printf("FAIL: %s\n", what);
        ++failures;
    }
}

void writeFile(const std::filesystem::path &path, const std::string &text)
{
    std::ofstream output(path, std::ios::binary);
    output << text;
}

} // namespace

int main()
{
    using namespace DexRobot;
    namespace fs = std::filesystem;

    const fs::path root = fs::temp_directory_path()
                          / ("gcm_esi_test_" + std::to_string(::getpid()));
    fs::remove_all(root);
    fs::create_directories(root);

    const std::string document = R"XML(
<EtherCATInfo>
  <Vendor><Id>#x1</Id><Name>DexRobot</Name></Vendor>
  <Descriptions>
    <Groups><Group><Type>SSC_Device</Type></Group></Groups>
    <Devices>
      <!-- <Device><Type ProductCode="#xBAD" RevisionNo="#x1">Commented</Type></Device> -->
      <Device Physics="YY">
        <Type ProductCode="#x00009252" RevisionNo="#x00020111">DexHand021Pro</Type>
        <Name>DexHand021Pro</Name>
      </Device>
      <Device>
        <Type ProductCode="3" RevisionNo="1">DexHand021ProV11</Type>
      </Device>
    </Devices>
  </Descriptions>
</EtherCATInfo>)XML";

    const fs::path single = root / "single.xml";
    writeFile(single, document);

    EsiCatalog catalog;
    std::string error;
    check(catalog.load(single.string(), error), "load single ESI file");
    check(catalog.size() == 2, "two Device entries");
    check(catalog.hasVendor(1), "vendor 1 present");
    check(!catalog.hasVendor(2), "vendor 2 absent");

    const EsiDevice *device = catalog.find(1, 0x00009252);
    check(device != nullptr, "find product 0x00009252");
    if (device != nullptr)
    {
        check(device->vendorId == 1, "device vendor id");
        check(device->revisionNo == 0x00020111, "device RevisionNo");
        check(device->typeName == "DexHand021Pro", "device Type text");
        check(!device->sourceFile.empty(), "device source file");
    }

    const EsiDevice *decimal = catalog.find(1, 3);
    check(decimal != nullptr && decimal->revisionNo == 1,
          "decimal ProductCode/RevisionNo");
    check(catalog.find(1, 2) == nullptr, "unknown product not found");
    check(catalog.devicesForVendor(1).size() == 2, "devices for vendor 1");

    // Exact identity match wins over the name-based compatibility mapping.
    const EsiMatch exact = catalog.match(1, 0x00009252, 0x00020111,
                                         "DexHand021Pro");
    check(exact.device != nullptr && exact.exact,
          "exact identity match");
    check(catalog.match(1, 0x00009252, 0x00000000, "DexHand021Pro").exact
              == false,
          "revision difference is not exact");

    // Directory mode: two vendor documents, a non-ESI file must be ignored.
    const fs::path directory = root / "esi";
    fs::create_directories(directory);
    writeFile(directory / "a.xml", document);
    writeFile(directory / "b.esi", R"XML(<EtherCATInfo><Vendor><Id>#x000012A9</Id></Vendor><Descriptions><Devices><Device><Type ProductCode="#x00000002" RevisionNo="#x00000001">DexHand021Pro</Type></Device></Devices></Descriptions></EtherCATInfo>)XML");
    writeFile(directory / "ignore.txt", "not an ESI file");

    EsiCatalog directoryCatalog;
    check(directoryCatalog.load(directory.string(), error), "load ESI directory");
    check(directoryCatalog.size() == 3, "directory Device count");
    check(directoryCatalog.hasVendor(0x000012A9), "second vendor present");

    // The current hardware identity (vendor 1 / product 2 / revision 1)
    // matches neither edition exactly; it maps to the entry with the same
    // declared type name that agrees on the most numeric fields (the
    // 0x12A9/2/1 edition).
    const EsiMatch mapped = directoryCatalog.match(1, 2, 1, "DexHand021Pro");
    check(mapped.device != nullptr && !mapped.exact, "type-name mapping");
    if (mapped.device != nullptr)
    {
        check(mapped.device->vendorId == 0x000012A9,
              "mapped to the closest ESI edition");
        check(mapped.device->productCode == 2 && mapped.device->revisionNo == 1,
              "mapped ESI numeric identity");
    }

    check(directoryCatalog.match(0x000012A9, 2, 1, "DexHand021Pro").exact,
          "future V1.1 identity is exact");
    check(directoryCatalog.match(1, 0x00009252, 0x00020111,
                                 "DexHand021Pro").exact,
          "vendor-1 edition identity is exact");
    check(directoryCatalog.match(1, 2, 1, "").device == nullptr,
          "no mapping without a type name");

    // Malformed inputs must be rejected, not silently ignored.
    const fs::path bad = root / "bad.xml";
    writeFile(bad,
              "<EtherCATInfo><Vendor><Id>#x1</Id></Vendor><Descriptions>"
              "<Devices><Device><Type RevisionNo=\"#x1\">NoProduct</Type>"
              "</Device></Devices></Descriptions></EtherCATInfo>");

    EsiCatalog badCatalog;
    check(!badCatalog.load(bad.string(), error),
          "Device without ProductCode rejected");

    writeFile(bad, "<EtherCATInfo><Vendor><Id>#xZZ</Id></Vendor></EtherCATInfo>");
    check(!badCatalog.load(bad.string(), error), "invalid vendor id rejected");

    EsiCatalog missing;
    check(!missing.load((root / "missing.xml").string(), error),
          "missing path rejected");

    fs::remove_all(root);

    if (failures == 0)
        std::printf("esi catalog tests passed\n");
    else
        std::printf("esi catalog tests FAILED: %d\n", failures);

    return failures == 0 ? 0 : 1;
}
