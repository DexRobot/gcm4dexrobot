/**
 * Copyright (C) 2025 - 2027 DexRobot CO., LTD. China
 * Dual-licensed under GPL-3.0-only and a commercial license. See LICENSE.md.
 */
#include "ECAdapter.hxx"
#include "GCMServerRWMem.hxx"
#include "SecureRulesStore.hxx"
#include <iostream>
#include <stdexcept>

namespace
{
void require(bool condition, const char *message)
{
    if (!condition)
    {
        throw std::runtime_error(message);
    }
}

using Object = google::protobuf::Struct;

Object parse(const std::string &text)
{
    Object doc;
    require(google::protobuf::util::JsonStringToMessage(text, &doc).ok(), "parse fixture");
    return doc;
}

const std::string key = "0x00000001:0x00000002:0x00000003";
const std::vector<DexRobot::PdoOutputLimits::Field> fields{{"0x7000", 3, 0, 16, true},
                                                           {"0x7000", 4, 2, 16, true}};

Object document(const std::string &expression)
{
    return parse("{\"schema_version\":1,\"device_key\":\"" + key +
                 "\",\"byte_order\":\"little\",\"pdo\":{\"output\":{\"size_bytes\":4,\"fields\":[{"
                 "\"index\":\"0x7000\",\"subindex\":3,\"offset_bytes\":0,\"bit_length\":16,"
                 "\"type\":\"int16\"},{\"index\":\"0x7000\",\"subindex\":4,\"offset_bytes\":2,"
                 "\"bit_length\":16,\"type\":\"int16\"}]}},\"output_limits\":[{\"id\":\"joint-"
                 "limits\",\"policy\":\"reject\",\"rule\":" +
                 expression + "}]}");
}

std::string json(const Object &doc)
{
    std::string out;
    require(google::protobuf::util::MessageToJsonString(doc, &out).ok(), "serialize");
    return out;
}

void write(const std::filesystem::path &path, const std::string &data)
{
    std::ofstream file(path);
    file << data;
    require(bool(file), "write fixture");
}

const std::string positive =
    R"({"operator":"AND","rules":[{"index":"0x7000:0x03","min":-20,"max":50},{"index":"0x7000:0x04","max":30}]})";

void compilerTests()
{
    using DexRobot::PdoOutputLimits;
    PdoOutputLimits program;
    std::string error;
    {
        auto groupFields = fields;
        groupFields[0].slave = 1;
        groupFields[0].deviceKey = key;
        auto other = groupFields[0];
        other.slave = 2;
        other.offset = 2;
        groupFields = {groupFields[0], other};
        const auto cross = document(
            R"({"operator":"AND","rules":[{"slave":1,"device_key":"0x00000001:0x00000002:0x00000003","index":"0x7000:0x03","max":2},{"slave":2,"device_key":"0x00000001:0x00000002:0x00000003","index":"0x7000:0x03","min":3}]})");
        require(program.compile(cross, groupFields, error),
                "compile cross-slave predicates without false conflict");
        uint8_t groupImage[] = {2, 0, 3, 0};
        require(program.accepts(groupImage, sizeof groupImage), "evaluate cross-slave values");
        groupImage[2] = 2;
        require(!program.accepts(groupImage, sizeof groupImage), "reject cross-slave violation");
        groupFields[1].deviceKey = "0x00000001:0x00000002:0x00000004";
        require(!program.compile(cross, groupFields, error), "reject changed slave identity");
    }
    require(program.compile(document(positive), fields, error), "valid coupled expression");
    uint8_t image[] = {50, 0, 30, 0};
    require(program.accepts(image, 4), "inclusive boundary");
    image[0] = 51;
    uint32_t rule = 99;
    require(!program.accepts(image, 4, &rule) && rule == 0, "reject boundary plus one");
    image[0] = 0xec;
    image[1] = 0xff;
    require(program.accepts(image, 4), "signed -20");
    image[0] = 0xeb;
    require(!program.accepts(image, 4), "signed -21 rejected");
    require(!program.accepts(image, 1), "truncated image rejected");
    const auto contradictory =
        R"({"operator":"AND","rules":[{"index":"0x7000:0x03","max":2},{"index":"0x7000:0x04","min":5},{"index":"0x7000:0x03","min":3}]})";
    require(!program.compile(document(contradictory), fields, error) &&
                program.conflictPaths().size() == 2,
            "nonadjacent conflict");
    require(!program.compile(document(std::string(R"({"operator":"OR","rules":[)") + contradictory +
                                      R"(,{"index":"0x7000:0x04","max":20}]})"),
                             fields, error),
            "impossible nested OR branch rejected");
    const std::string disjunction =
        R"({"operator":"OR","rules":[{"index":"0x7000:0x03","max":2},{"index":"0x7000:0x03","min":3}]})";
    require(program.compile(document(std::string(R"({"operator":"AND","rules":[)") + disjunction +
                                     "," + disjunction + "]}"),
                            fields, error),
            "valid redundant disjunctions are not falsely rejected");
    require(!program.compile(document(std::string(R"({"operator":"AND","rules":[)") + disjunction +
                                      R"(,{"index":"0x7000:0x03","max":2}]})"),
                             fields, error),
            "branch impossible in enclosing context rejected");
    auto multi = document(R"({"index":"0x7000:0x03","max":2})");
    auto second =
        parse(R"({"id":"second","policy":"reject","rule":{"index":"0x7000:0x03","min":3}})");
    auto *v = (*multi.mutable_fields())["output_limits"].mutable_list_value()->add_values();
    *v->mutable_struct_value() = second;
    require(!program.compile(multi, fields, error), "conflict across named rules");
    for (const auto &bad :
         {R"({"index":"0x7000:0x03","min":2.5})", R"({"index":"0x7000:0x03","max":32768})",
          R"({"index":"0x7000:0x03","max":2,"extra":1})", R"({"index":"0x7000:0x99","max":2})",
          R"({"operator":"AND","rules":[{"index":"0x7000:0x03","max":2}]})",
          R"({"index":"0x7000:0x03","min":10,"max":2})",
          R"({"index":"0x7000:0x03","max":9007199254740992})"})
    {
        require(!program.compile(document(bad), fields, error), "invalid expression rejected");
    }

    require(program.compile(document(positive), fields, error), "restore valid program");
    auto unsignedFields = fields;
    unsignedFields[0].signedValue = false;
    require(!program.compile(document(positive), unsignedFields, error),
            "negative unsigned bound rejected");
    image[0] = 50;
    image[1] = 0;
    require(program.accepts(image, 4), "failed compilation retains old program");
    auto ambiguous = fields;
    ambiguous.push_back(fields[0]);
    require(!program.compile(document(positive), ambiguous, error), "ambiguous address rejected");
    std::vector<PdoOutputLimits::Field> typed;
    auto wrong = fields;
    wrong[0].subindex = 7;
    require(!PdoOutputLimits::schemaFields(document(positive), wrong, 4, typed, error),
            "wire mismatch rejected");
    require(PdoOutputLimits::canonicalDeviceKey("0x000000aa:0x000000bb:0x000000cc") ==
                "0x000000AA:0x000000BB:0x000000CC",
            "identity canonicalization");
    std::string deep = R"({"index":"0x7000:0x03","max":50})";
    for (int n = 0; n < 18; ++n)
    {
        deep = std::string(R"({"operator":"AND","rules":[)") + deep +
               R"(,{"index":"0x7000:0x04","max":30}]})";
    }

    require(!program.compile(document(deep), fields, error), "depth budget rejected");
    // Every supported integer width, signed and unsigned, including unsigned 64-bit extremes.
    for (unsigned bits : {8u, 16u, 32u, 64u})
    {
        for (bool signedValue : {false, true})
        {
            std::vector<PdoOutputLimits::Field> field{{"0x7000", 3, 0, bits, signedValue}};
            require(program.compile(document(R"({"index":"0x7000:0x03","max":50})"), field, error),
                    "compile width");
            uint8_t bytes[8]{};
            bytes[0] = 50;
            require(program.accepts(bytes, bits / 8), "width accepts 50");
            std::memset(bytes, 255, sizeof bytes);
            require(program.accepts(bytes, bits / 8) == signedValue,
                    "signed -1 versus unsigned maximum");
        }
    }

    std::cout << "Compiler, semantic reachability, domains and bounds passed\n";
}

} // namespace

namespace DexRobot::EC
{
class SecureRulesServiceTest
{
  public:
    static void run()
    {
        auto adapter = std::make_unique<ECAdapter>("secure-rules-unit-test");
        auto &a = *adapter;
        ECAdapter::GroupRuntime group;
        group.name = "Board";
        const auto root = std::filesystem::temp_directory_path() /
                          ("gcm-secure-test-" + std::to_string(::getpid()));
        std::filesystem::create_directories(root / "secure-rules");

        struct Cleanup
        {
            std::filesystem::path path;

            ~Cleanup()
            {
                std::error_code ec;
                std::filesystem::remove_all(path, ec);
            }

        } cleanup{root};

        a.deviceInventoryPath = (root / "devices.ini").string();
        write(a.deviceInventoryPath, "[device-Board]\nenable=true\nslave0=1|2|3|2|Board\n");
        std::string error;
        require(a.deviceManifest.load(a.deviceInventoryPath, error), "load inventory fixture");
        auto config = GCMServerRWMem::DEFAULT_CONFIG;
        config.pdoOutputQueueDepth = 4;
        group.rwMem = std::make_unique<GCMServerRWMem>(
            static_cast<key_t>(0x61000000 | (::getpid() & 0xffffff)), config);
        require(group.rwMem->open(true), "isolated test segment");
        group.rwMem->setRulesVersion(1);
        GCMServerRWMem client(group.rwMem->key(), config);
        require(client.open(false), "second IPC attachment");
        uint8_t outputs[2][4]{};
        group.outputBytes = 8;
        group.proposedOutputImage.assign(group.outputBytes, 0);
        a.bus.ctx.slavecount = 2;
        for (unsigned n = 0; n < 2; ++n)
        {
            auto &slave = a.bus.ctx.slavelist[n + 1];
            slave.outputs = outputs[n];
            slave.Obytes = 4;
            slave.eep_man = 1;
            slave.eep_id = 2;
            slave.eep_rev = 3;
            ECAdapter::GroupSlave m;
            m.slave = n + 1;
            m.outputOffset = n * 4;
            m.outputMap = fields;
            m.hasRules = true;
            require(m.limits.compile(document(positive), fields, error), "compile service fixture");
            group.members.push_back(std::move(m));
        }

        uint8_t proposed[8] = {40, 0, 20, 0, 51, 0, 20, 0};
        uint64_t token = 0;
        require(client.pushPdoOutput(proposed, 8, 0, &token), "queue tracked output");
        grcm_pdo_write_result result{};
        require(client.pdoOutputResult(token, result) && result.status == 0,
                "initial result pending");
        a.applyPdoOutputs(group);
        require(client.pdoOutputResult(token, result) && result.status == 2 && result.slave == 2 &&
                    result.rule == 0,
                "rule rejection result");
        require(result.output_length == 8 && result.outputs[4] == 51,
                "rejection retains observed proposed values");
        require(outputs[0][0] == 0 && outputs[1][0] == 0,
                "multi-slave command rejected atomically");
        proposed[4] = 40;
        require(client.pushPdoOutput(proposed, 8, 0, &token), "queue valid outputs");
        a.applyPdoOutputs(group);
        require(client.pdoOutputResult(token, result) && result.status == 1 &&
                    outputs[0][0] == 40 && outputs[1][0] == 40,
                "valid command applied");
        proposed[0] = 45;
        proposed[4] = 55;
        client.pushPdoOutput(proposed, 8, 1, &token);
        a.applyPdoOutputs(group);
        require(outputs[0][0] == 45 && outputs[1][0] == 40, "mask selects only first slave");
        client.pushPdoOutput(proposed, 2, 1, &token);
        a.applyPdoOutputs(group);
        require(client.pdoOutputResult(token, result) && result.status == 2 && outputs[0][0] == 45,
                "truncated command rejected");
        const auto ruleFile = root / "secure-rules/control-board.json";
        auto groupDocument = [&](int maximum)
        {
            const std::string expression =
                R"({"operator":"AND","rules":[{"slave":1,"device_key":"0x00000001:0x00000002:0x00000003","index":"0x7000:0x03","max":)" +
                std::to_string(maximum) +
                R"(},{"slave":2,"device_key":"0x00000001:0x00000002:0x00000003","index":"0x7000:0x03","max":)" +
                std::to_string(maximum) + "}]}";
            auto doc = document(expression);
            const auto &schemaFields = doc.fields()
                                           .at("pdo")
                                           .struct_value()
                                           .fields()
                                           .at("output")
                                           .struct_value()
                                           .fields()
                                           .at("fields")
                                           .list_value();
            auto *bindings = (*doc.mutable_fields())["group_outputs"].mutable_list_value();
            for (int n = 0; n < 2; ++n)
            {
                auto *binding = bindings->add_values()->mutable_struct_value();
                (*binding->mutable_fields())["slave"].set_number_value(n + 1);
                (*binding->mutable_fields())["device_key"].set_string_value(key);
                (*binding->mutable_fields())["group_offset_bytes"].set_number_value(n * 4);
                (*binding->mutable_fields())["size_bytes"].set_number_value(4);
                *(*binding->mutable_fields())["fields"].mutable_list_value() = schemaFields;
            }
            return doc;
        };
        write(ruleFile, json(groupDocument(30)));
        uint64_t seq = 0, taken = 0;
        uint16_t slave = 0;
        auto reload = [&]
        {
            require(client.requestRulesReload(1, seq), "queue reload");
            uint64_t other = 0;
            require(!client.requestRulesReload(1, other), "busy reload refused");
            require(group.rwMem->takeRulesReload(slave, taken) && seq == taken && slave == 1,
                    "worker takes reload");
            a.reloadSecureRules(group, slave, taken);
        };

        reload();
        grcm_secure_rules_status status{};
        client.rulesStatus(status);
        require(status.state == 4 && group.rulesVersion == 1,
                "current-output conflict retains active rules");
        write(ruleFile, json(groupDocument(46)));
        outputs[1][0] = 47;
        reload();
        client.rulesStatus(status);
        require(status.state == 4 && group.rulesVersion == 1,
                "a nonselected matching sibling can reject the entire reload");
        outputs[1][0] = 40;
        reload();
        client.rulesStatus(status);
        require(status.state == 3 && status.active_version == 2 && group.rulesVersion == 2,
                "live activation version");
        require(group.groupRules.size() == 1,
                "cross-slave replacement is active as one group-wide program");
        proposed[0] = 47;
        client.pushPdoOutput(proposed, 8, 1, &token);
        a.applyPdoOutputs(group);
        require(client.pdoOutputResult(token, result) && result.status == 2 &&
                    result.rules_version == 2 && outputs[0][0] == 45,
                "new limits enforced without restart");
        write(ruleFile, "{ malformed");
        reload();
        client.rulesStatus(status);
        require(status.state == 4 && group.rulesVersion == 2, "parse failure retains old rules");
        std::filesystem::remove(ruleFile);
        reload();
        client.rulesStatus(status);
        require(status.state == 4, "missing file cannot silently disable active rules");
        auto doc = groupDocument(46);
        (*doc.mutable_fields())["output_limits"].mutable_list_value()->clear_values();
        write(ruleFile, json(doc));
        reload();
        client.rulesStatus(status);
        require(status.state == 3, "explicit empty rule array disables limits");
        proposed[0] = 90;
        client.pushPdoOutput(proposed, 8, 1, &token);
        a.applyPdoOutputs(group);
        require(outputs[0][0] == 90, "explicit disabling effective");

        auto crossDocument = document(
            R"({"operator":"AND","rules":[{"slave":1,"device_key":"0x00000001:0x00000002:0x00000003","index":"0x7000:0x03","max":50},{"slave":2,"device_key":"0x00000001:0x00000002:0x00000003","index":"0x7000:0x03","max":30}]})");
        auto *bindings = (*crossDocument.mutable_fields())["group_outputs"].mutable_list_value();
        const auto schemaFields = crossDocument.fields()
                                      .at("pdo")
                                      .struct_value()
                                      .fields()
                                      .at("output")
                                      .struct_value()
                                      .fields()
                                      .at("fields")
                                      .list_value();
        for (int n = 0; n < 2; ++n)
        {
            auto *binding = bindings->add_values()->mutable_struct_value();
            (*binding->mutable_fields())["slave"].set_number_value(n + 1);
            (*binding->mutable_fields())["device_key"].set_string_value(key);
            (*binding->mutable_fields())["group_offset_bytes"].set_number_value(n * 4);
            (*binding->mutable_fields())["size_bytes"].set_number_value(4);
            *(*binding->mutable_fields())["fields"].mutable_list_value() = schemaFields;
        }
        auto groupFields = std::vector<PdoOutputLimits::Field>{};
        for (unsigned n = 0; n < 2; ++n)
        {
            for (auto field : fields)
            {
                field.slave = n + 1;
                field.deviceKey = key;
                field.offset += n * 4;
                groupFields.push_back(field);
            }
        }
        PdoOutputLimits crossProgram;
        std::vector<PdoOutputLimits::Field> typedGroupFields;
        require(
            PdoOutputLimits::groupSchemaFields(crossDocument, groupFields, typedGroupFields, error),
            "validate service group schema");
        if (!crossProgram.compile(crossDocument, typedGroupFields, error))
        {
            throw std::runtime_error("compile service group rule: " + error);
        }
        auto unqualified = document(R"({"index":"0x7000:0x03","max":50})");
        require(!crossProgram.compile(unqualified, typedGroupFields, error),
                "group predicates require explicit slave and identity");
        group.groupRules = {crossProgram};
        group.members[0].hasRules = false;
        group.members[1].hasRules = false;
        outputs[0][0] = 10;
        outputs[1][0] = 20;
        proposed[0] = 40;
        proposed[4] = 0;
        require(client.pushPdoOutput(proposed, 4, 1, &token), "queue partial group command");
        a.applyPdoOutputs(group);
        require(client.pdoOutputResult(token, result) && result.status == 1 && outputs[0][0] == 40,
                "group predicate accepts selected output with current peer output");
        outputs[1][0] = 31;
        proposed[0] = 41;
        require(client.pushPdoOutput(proposed, 4, 1, &token), "queue coupled violating command");
        a.applyPdoOutputs(group);
        require(client.pdoOutputResult(token, result) && result.status == 2 && result.slave == 2 &&
                    outputs[0][0] == 40 && result.output_length == 8 && result.outputs[4] == 31,
                "group rule sees untouched slave and rejects atomically with merged image");
        group.groupRules.clear();
        PdoOutputLimits compiled;
        bool found = false;
        write(ruleFile, json(document(positive)));
        require(
            !loadSecureRules(root / "secure-rules", key, fields, 4, false, compiled, found, error),
            "exact inventory declaration required");
        require(!loadSecureRules(root / "secure-rules", key, fields, 4, true, compiled, found,
                                 error, nullptr, nullptr, 1),
                "service rejects unqualified active predicates");
        auto wrong = fields;
        wrong[0].offset = 1;
        require(
            !loadSecureRules(root / "secure-rules", key, wrong, 4, true, compiled, found, error),
            "active mapping mismatch rejected");
        write(root / "secure-rules/duplicate.json", json(document(positive)));
        require(
            !loadSecureRules(root / "secure-rules", key, fields, 4, true, compiled, found, error),
            "duplicate identity rejected");
        uint64_t old = 0;
        for (unsigned n = 0; n < 300; ++n)
        {
            client.pushPdoOutput(proposed, 8, 1, &token);
            if (!n)
            {
                old = token;
            }

            a.applyPdoOutputs(group);
        }

        require(client.pdoOutputResult(old, result) && result.status == 3,
                "old completion expires");
        client.close();
        group.rwMem->close();
        std::cout << "Actual service atomic writes, masks, IPC results, live reload and retention "
                     "passed\n";
    }
};

} // namespace DexRobot::EC

int main()
{
    try
    {
        compilerTests();
        DexRobot::EC::SecureRulesServiceTest::run();
        return 0;
    }
    catch (const std::exception &e)
    {
        std::cerr << "FAIL: " << e.what() << '\n';
        return 1;
    }
}
