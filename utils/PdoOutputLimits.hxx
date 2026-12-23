/**
 * Copyright (C) 2025 - 2027 DexRobot CO., LTD. China
 * Dual-licensed under GPL-3.0-only and a commercial license. See LICENSE.md.
 */
#pragma once
#include <cstdint>
#include <cstddef>
#include <string>
#include <vector>
#include <google/protobuf/struct.pb.h>

namespace DexRobot
{
// Preparation/semantic analysis is non-real-time; accepts() is bounded and allocation-free.
class PdoOutputLimits
{
  public:
    struct Field
    {
        std::string index;
        uint8_t subindex = 0;
        size_t offset = 0;
        unsigned bits = 0;
        bool signedValue = false;
        uint16_t slave = 0;
        std::string deviceKey;
    };

    bool compile(const google::protobuf::Struct &document, const std::vector<Field> &fields,
                 std::string &error);
    bool accepts(const uint8_t *bytes, size_t size, uint32_t *failedRule = nullptr,
                 uint16_t *failedSlave = nullptr) const noexcept;

    const std::vector<std::string> &ruleNames() const
    {
        return names_;
    }

    const std::vector<std::string> &conflictPaths() const
    {
        return conflicts_;
    }

    static std::string canonicalDeviceKey(const std::string &key);
    static std::string deviceKey(uint32_t vendor, uint32_t product, uint32_t revision);
    // Full output schema must agree exactly with the active RxPDO wire map.
    static bool schemaFields(const google::protobuf::Struct &document,
                             const std::vector<Field> &wire, size_t bytes,
                             std::vector<Field> &typed, std::string &error);
    static bool groupSchemaFields(const google::protobuf::Struct &document,
                                  const std::vector<Field> &groupWire, std::vector<Field> &typed,
                                  std::string &error);

  private:
    struct Instruction
    {
        int operation = 0; // 0 predicate, 1 AND, 2 OR
        Field field{};
        bool hasMin = false, hasMax = false;
        int64_t minimum = 0, maximum = 0;
    };

    std::vector<Instruction> program_;
    std::vector<size_t> ends_;
    std::vector<std::string> names_, conflicts_;
};

} // namespace DexRobot
