/**
 * Copyright (C) 2025 - 2027 DexRobot CO., LTD. China
 * Dual-licensed under GPL-3.0-only and a commercial license. See LICENSE.md.
 */
#include "PdoOutputLimits.hxx"
#include <algorithm>
#include <cmath>
#include <cctype>
#include <cstdio>
#include <functional>
#include <map>
#include <set>
#include <regex>
#include <stdexcept>
#include <limits>

namespace DexRobot
{
namespace
{
using Value = google::protobuf::Value;
using Object = google::protobuf::Struct;

const Value &get(const Object &o, const std::string &key)
{
    static const Value missing;
    auto i = o.fields().find(key);
    return i == o.fields().end() ? missing : i->second;
}

std::string address(const PdoOutputLimits::Field &f)
{
    char sub[8];
    std::snprintf(sub, sizeof(sub), ":0x%02X", f.subindex);
    std::string value = f.index + sub;
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c)
                   {
                       return std::tolower(c);
                   });

    return value;
}

std::string normalize(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c)
                   {
                       return std::tolower(c);
                   });

    return s;
}

bool number(const Value &v)
{
    return v.kind_case() == Value::kNumberValue && std::isfinite(v.number_value()) &&
           std::floor(v.number_value()) == v.number_value() &&
           std::abs(v.number_value()) <= 9007199254740991.0;
}

} // namespace

std::string PdoOutputLimits::deviceKey(uint32_t vendor, uint32_t product, uint32_t revision)
{
    char key[40];
    std::snprintf(key, sizeof(key), "0x%08X:0x%08X:0x%08X", vendor, product, revision);
    return key;
}

std::string PdoOutputLimits::canonicalDeviceKey(const std::string &key)
{
    if (!std::regex_match(key, std::regex("0x[0-9a-fA-F]{8}:0x[0-9a-fA-F]{8}:0x[0-9a-fA-F]{8}")))
    {
        return {};
    }

    return deviceKey(static_cast<uint32_t>(std::stoul(key.substr(0, 10), nullptr, 16)),
                     static_cast<uint32_t>(std::stoul(key.substr(11, 10), nullptr, 16)),
                     static_cast<uint32_t>(std::stoul(key.substr(22, 10), nullptr, 16)));
}

bool PdoOutputLimits::schemaFields(const Object &document, const std::vector<Field> &wire,
                                   size_t bytes, std::vector<Field> &typed, std::string &error)
{
    typed.clear();
    if (get(document, "byte_order").string_value() != "little")
    {
        error = "byte_order must be little";
        return false;
    }

    const auto &output = get(get(document, "pdo").struct_value(), "output").struct_value();
    const auto &fields = get(output, "fields");
    if (!number(get(output, "size_bytes")) || get(output, "size_bytes").number_value() != bytes ||
        fields.kind_case() != Value::kListValue ||
        size_t(fields.list_value().values_size()) != wire.size())
    {
        error = "Output schema size/field count differs from active RxPDO mapping";
        return false;
    }

    for (size_t n = 0; n < wire.size(); ++n)
    {
        const auto &f = fields.list_value().values(int(n)).struct_value();
        const auto &w = wire[n];
        const auto type = get(f, "type").string_value();
        const std::string signedType = "int" + std::to_string(w.bits),
                          unsignedType = "uint" + std::to_string(w.bits);
        if (normalize(get(f, "index").string_value()) != normalize(w.index) ||
            !number(get(f, "subindex")) || get(f, "subindex").number_value() != w.subindex ||
            !number(get(f, "offset_bytes")) || get(f, "offset_bytes").number_value() != w.offset ||
            !number(get(f, "bit_length")) || get(f, "bit_length").number_value() != w.bits ||
            (type != signedType && type != unsignedType) ||
            (w.bits != 8 && w.bits != 16 && w.bits != 32 && w.bits != 64))
        {
            error =
                "Output schema type/address/offset differs from RxPDO entry " + std::to_string(n);
            return false;
        }

        auto field = w;
        field.signedValue = type == signedType;
        typed.push_back(field);
    }

    return true;
}

bool PdoOutputLimits::groupSchemaFields(const Object &document, const std::vector<Field> &groupWire,
                                        std::vector<Field> &typed, std::string &error)
{
    typed.clear();
    const auto &entries = get(document, "group_outputs");
    if (entries.kind_case() != Value::kListValue || entries.list_value().values_size() == 0)
    {
        error = "group_outputs must be a non-empty array";
        return false;
    }

    std::set<uint16_t> seen;
    for (const auto &entryValue : entries.list_value().values())
    {
        if (entryValue.kind_case() != Value::kStructValue)
        {
            error = "Each group_outputs entry must be an object";
            return false;
        }
        const auto &entry = entryValue.struct_value();
        if (entry.fields_size() != 5)
        {
            error = "group_outputs entry requires slave, device_key, group_offset_bytes, "
                    "size_bytes and fields";
            return false;
        }
        const auto &id = get(entry, "slave");
        const auto deviceKey = canonicalDeviceKey(get(entry, "device_key").string_value());
        const auto &sizeValue = get(entry, "size_bytes");
        const auto &fieldsValue = get(entry, "fields");
        if (!number(id) || id.number_value() < 1 || id.number_value() > 65535 ||
            deviceKey.empty() || !number(sizeValue) || sizeValue.number_value() < 0 ||
            fieldsValue.kind_case() != Value::kListValue)
        {
            error = "Invalid group_outputs binding";
            return false;
        }
        const auto slave = static_cast<uint16_t>(id.number_value());
        if (!seen.insert(slave).second)
        {
            error = "Duplicate slave in group_outputs";
            return false;
        }
        std::vector<Field> actual;
        for (const auto &field : groupWire)
        {
            if (field.slave == slave && canonicalDeviceKey(field.deviceKey) == deviceKey)
            {
                actual.push_back(field);
            }
        }
        if (actual.empty())
        {
            error = "group_outputs binding does not match an active slave and identity";
            return false;
        }
        const size_t base = actual.front().offset;
        const auto &declaredBase = get(entry, "group_offset_bytes");
        if (!number(declaredBase) || declaredBase.number_value() != base)
        {
            error = "group_outputs offset differs from active group layout";
            return false;
        }
        for (auto &field : actual)
        {
            field.offset -= base;
        }
        Object synthetic;
        (*synthetic.mutable_fields())["byte_order"].set_string_value("little");
        auto *pdo = (*synthetic.mutable_fields())["pdo"].mutable_struct_value();
        auto *output = (*pdo->mutable_fields())["output"].mutable_struct_value();
        (*output->mutable_fields())["size_bytes"].set_number_value(sizeValue.number_value());
        auto *list = (*output->mutable_fields())["fields"].mutable_list_value();
        for (const auto &f : fieldsValue.list_value().values())
        {
            *list->add_values() = f;
        }
        std::vector<Field> fieldsTyped;
        if (!schemaFields(synthetic, actual, static_cast<size_t>(sizeValue.number_value()),
                          fieldsTyped, error))
        {
            return false;
        }
        for (auto &field : fieldsTyped)
        {
            field.slave = slave;
            field.deviceKey = deviceKey;
            field.offset += base;
            typed.push_back(std::move(field));
        }
    }
    return true;
}

bool PdoOutputLimits::compile(const Object &document, const std::vector<Field> &fields,
                              std::string &error)
{
    conflicts_.clear();
    error.clear();

    struct Range
    {
        long double lo, hi;
        std::string loPath, hiPath;
    };

    struct Clause
    {
        std::map<std::string, Range> ranges;
        std::set<std::string> paths;
    };

    using Choices = std::vector<Clause>;
    std::set<std::string> explicitPaths;
    std::set<std::string> incompatiblePaths;
    std::vector<Instruction> next;
    std::vector<size_t> ends;
    std::vector<std::string> names;
    size_t nodes = 0, work = 0;
    auto fail = [&](const std::string &message, const std::string &path) -> void
    {
        conflicts_.push_back(path);
        throw std::runtime_error(path + ": " + message);
    };

    auto merge = [&](const Choices &a, const Choices &b) -> Choices
    {
        Choices result;
        for (const auto &x : a)
        {
            for (const auto &y : b)
            {
                if (++work > 16384 || result.size() >= 1024)
                {
                    throw std::runtime_error("Semantic analysis complexity limit exceeded");
                }

                auto z = x;
                bool possible = true;
                for (const auto &[key, r] : y.ranges)
                {
                    if (!z.ranges.count(key))
                    {
                        z.ranges[key] = r;
                        continue;
                    }

                    auto &q = z.ranges[key];
                    if (r.lo > q.lo)
                    {
                        q.lo = r.lo;
                        q.loPath = r.loPath;
                    }

                    if (r.hi < q.hi)
                    {
                        q.hi = r.hi;
                        q.hiPath = r.hiPath;
                    }

                    if (q.lo > q.hi)
                    {
                        incompatiblePaths.insert(q.loPath);
                        incompatiblePaths.insert(q.hiPath);
                        possible = false;
                        break;
                    }
                }

                if (!possible)
                {
                    continue;
                }

                z.paths.insert(y.paths.begin(), y.paths.end());
                result.push_back(std::move(z));
            }
        }

        return result;
    };

    std::function<Choices(const Object &, const std::string &, unsigned)> visit;
    visit = [&](const Object &o, const std::string &path, unsigned depth) -> Choices
    {
        explicitPaths.insert(path);
        if (++nodes > 255 || depth > 16)
        {
            fail("Maximum 255 nodes / depth 16", path);
        }

        if (o.fields().count("operator"))
        {
            if (o.fields_size() != 2 || !o.fields().count("rules"))
            {
                fail("Group requires only operator and rules", path);
            }

            auto op = get(o, "operator").string_value();
            auto &children = get(o, "rules");
            if ((op != "AND" && op != "OR") || children.kind_case() != Value::kListValue ||
                children.list_value().values_size() < 2)
            {
                fail("AND/OR requires at least two children", path);
            }

            Choices result;
            bool first = true;
            for (int i = 0; i < children.list_value().values_size(); ++i)
            {
                const auto &child = children.list_value().values(i);
                if (child.kind_case() != Value::kStructValue)
                {
                    fail("Child must be an object", path);
                }

                auto choices =
                    visit(child.struct_value(), path + "/rules/" + std::to_string(i), depth + 1);
                if (first)
                {
                    result = std::move(choices);
                    first = false;
                }
                else
                {
                    if (op == "AND")
                    {
                        result = merge(result, choices);
                    }
                    else
                    {
                        if (result.size() + choices.size() > 1024)
                        {
                            fail("Too many alternatives", path);
                        }

                        result.insert(result.end(), choices.begin(), choices.end());
                    }

                    Instruction instruction;
                    instruction.operation = op == "AND" ? 1 : 2;
                    next.push_back(instruction);
                }
            }

            if (result.empty())
            {
                conflicts_.assign(incompatiblePaths.begin(), incompatiblePaths.end());
                throw std::runtime_error("Unsatisfiable expression at " + path);
            }

            for (auto &clause : result)
            {
                clause.paths.insert(path);
            }

            return result;
        }

        for (const auto &[key, v] : o.fields())
        {
            if (key != "index" && key != "min" && key != "max" && key != "slave" &&
                key != "device_key")
            {
                fail("Unknown predicate key: " + key, path);
            }
        }

        auto key = get(o, "index").string_value();
        if (!std::regex_match(key, std::regex("0x[0-9a-fA-F]{4}:0x[0-9a-fA-F]{2}")))
        {
            fail("Expected 0xIIII:0xSS", path);
        }

        const bool explicitSlave = o.fields().count("slave") || o.fields().count("device_key");
        const bool groupBound = std::any_of(fields.begin(), fields.end(),
                                            [](const Field &field)
                                            {
                                                return field.slave != 0 || !field.deviceKey.empty();
                                            });
        if (groupBound && !explicitSlave)
        {
            fail("Group predicate requires slave ID and expected device_key", path);
        }
        uint16_t slave = 0;
        std::string identity;
        if (explicitSlave)
        {
            const auto &id = get(o, "slave");
            identity = canonicalDeviceKey(get(o, "device_key").string_value());
            if (!number(id) || id.number_value() < 1 || id.number_value() > 65535 ||
                identity.empty())
            {
                fail("Predicate requires slave ID and expected device_key", path);
            }
            slave = static_cast<uint16_t>(id.number_value());
        }

        auto found = fields.end();
        for (auto i = fields.begin(); i != fields.end(); ++i)
        {
            if (address(*i) == normalize(key) &&
                (!explicitSlave ||
                 (i->slave == slave && canonicalDeviceKey(i->deviceKey) == identity)))
            {
                if (found != fields.end())
                {
                    fail("Ambiguous mapped object", path);
                }

                found = i;
            }
        }

        if (found == fields.end() ||
            (found->bits != 8 && found->bits != 16 && found->bits != 32 && found->bits != 64))
        {
            fail("Unknown/unsupported mapped object " + key, path);
        }

        Instruction instruction;
        instruction.field = *found;
        instruction.hasMin = o.fields().count("min");
        instruction.hasMax = o.fields().count("max");
        if (!instruction.hasMin && !instruction.hasMax)
        {
            fail("At least one bound required", path);
        }

        const long double lo = found->signedValue ? -std::ldexp(1.0L, found->bits - 1) : 0;
        const long double hi = found->signedValue ? std::ldexp(1.0L, found->bits - 1) - 1
                                                  : std::ldexp(1.0L, found->bits) - 1;
        Range range{lo, hi, path, path};
        if (instruction.hasMin)
        {
            auto &v = get(o, "min");
            if (!number(v) || v.number_value() < lo || v.number_value() > hi)
            {
                fail("min outside exact integer/type domain", path);
            }

            instruction.minimum = int64_t(v.number_value());
            range.lo = instruction.minimum;
        }

        if (instruction.hasMax)
        {
            auto &v = get(o, "max");
            if (!number(v) || v.number_value() < lo || v.number_value() > hi)
            {
                fail("max outside exact integer/type domain", path);
            }

            instruction.maximum = int64_t(v.number_value());
            range.hi = instruction.maximum;
        }

        if (range.lo > range.hi)
        {
            fail("min exceeds max", path);
        }

        next.push_back(instruction);
        return {Clause{{{std::to_string(found->slave) + ":" + normalize(key), range}}, {path}}};
    };

    try
    {
        if (!number(get(document, "schema_version")) ||
            get(document, "schema_version").number_value() != 1)
        {
            throw std::runtime_error("schema_version must be 1");
        }

        if (canonicalDeviceKey(get(document, "device_key").string_value()).empty())
        {
            throw std::runtime_error("Invalid device_key");
        }

        const auto &rules = get(document, "output_limits");
        if (rules.kind_case() != Value::kListValue || rules.list_value().values_size() > 32)
        {
            throw std::runtime_error("output_limits must be an array of at most 32 rules");
        }

        Choices all{Clause{}};
        std::set<std::string> ids;
        for (int i = 0; i < rules.list_value().values_size(); ++i)
        {
            auto &value = rules.list_value().values(i);
            auto &r = value.struct_value();
            std::string path = "/output_limits/" + std::to_string(i);
            auto id = get(r, "id").string_value();
            if (r.fields_size() != 3 || id.empty() || id.size() > 63 || !ids.insert(id).second ||
                get(r, "policy").string_value() != "reject" ||
                get(r, "rule").kind_case() != Value::kStructValue)
            {
                fail("Rule requires unique id, policy reject and rule", path);
            }

            all = merge(all, visit(get(r, "rule").struct_value(), path + "/rule", 0));
            if (all.empty())
            {
                conflicts_.assign(incompatiblePaths.begin(), incompatiblePaths.end());
                throw std::runtime_error("Named rules cannot be satisfied together");
            }

            ends.push_back(next.size());
            names.push_back(id);
        }

        std::set<std::string> reachable;
        for (const auto &clause : all)
        {
            reachable.insert(clause.paths.begin(), clause.paths.end());
        }

        for (const auto &path : explicitPaths)
        {
            if (!reachable.count(path))
            {
                conflicts_.push_back(path);
            }
        }

        if (!conflicts_.empty())
        {
            throw std::runtime_error(
                "An explicit expression branch is impossible in its enclosing rule set: " +
                conflicts_.front());
        }
    }
    catch (const std::exception &e)
    {
        error = e.what();
        return false;
    }

    program_ = std::move(next);
    ends_ = std::move(ends);
    names_ = std::move(names);
    return true;
}

bool PdoOutputLimits::accepts(const uint8_t *bytes, size_t size, uint32_t *failedRule,
                              uint16_t *failedSlave) const noexcept
{
    size_t begin = 0;
    for (size_t rule = 0; rule < ends_.size(); ++rule)
    {
        bool stack[256]{};
        uint16_t failedOwner[256]{};
        size_t count = 0;
        for (size_t n = begin; n < ends_[rule]; ++n)
        {
            const auto &i = program_[n];
            if (i.operation)
            {
                if (count < 2)
                {
                    return false;
                }

                bool rhs = stack[--count];
                const bool lhs = stack[count - 1];
                stack[count - 1] = i.operation == 1 ? lhs && rhs : lhs || rhs;
                failedOwner[count - 1] = !lhs ? failedOwner[count - 1] : failedOwner[count];
            }
            else
            {
                size_t width = i.field.bits / 8;
                if (!bytes || i.field.offset > size || width > size - i.field.offset)
                {
                    return false;
                }

                uint64_t raw = 0;
                for (size_t b = 0; b < width; ++b)
                {
                    raw |= uint64_t(bytes[i.field.offset + b]) << (8 * b);
                }

                if (i.field.signedValue && i.field.bits < 64 &&
                    (raw & (uint64_t(1) << (i.field.bits - 1))))
                {
                    raw |= ~uint64_t(0) << i.field.bits;
                }

                long double value = i.field.signedValue
                                        ? static_cast<long double>(static_cast<int64_t>(raw))
                                        : static_cast<long double>(raw);
                const bool accepted =
                    (!i.hasMin || value >= i.minimum) && (!i.hasMax || value <= i.maximum);
                stack[count] = accepted;
                failedOwner[count++] = accepted ? 0 : i.field.slave;
            }
        }

        if (count != 1 || !stack[0])
        {
            if (failedRule)
            {
                *failedRule = uint32_t(rule);
            }

            if (failedSlave)
            {
                *failedSlave = failedOwner[0];
            }

            return false;
        }

        begin = ends_[rule];
    }

    return true;
}

} // namespace DexRobot
