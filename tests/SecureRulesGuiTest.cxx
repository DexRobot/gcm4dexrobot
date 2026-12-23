/**
 * Copyright (C) 2025 - 2027 DexRobot CO., LTD. China
 * Dual-licensed under GPL-3.0-only and a commercial license. See LICENSE.md.
 */
#include "SecureRulesDialog.hxx"
#include <iostream>
#include <stdexcept>

namespace
{
void require(bool ok, const char *message)
{
    if (!ok)
    {
        throw std::runtime_error(message);
    }
}

QPushButton *button(QWidget &widget, const QString &text)
{
    for (auto *b : widget.findChildren<QPushButton *>())
    {
        if (b->text() == text)
        {
            return b;
        }
    }

    throw std::runtime_error("missing button");
}

} // namespace

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    try
    {
        QTemporaryDir temp;
        require(temp.isValid(), "temporary directory");
        auto schema =
            QJsonDocument::fromJson(
                R"({"schema_version":1,"byte_order":"little","pdo":{"output":{"size_bytes":4,"fields":[{"index":"0x7000","subindex":3,"offset_bytes":0,"bit_length":16,"type":"int16"},{"index":"0x7000","subindex":4,"offset_bytes":2,"bit_length":16,"type":"int16"}]}},"output_limits":[{"id":"joint-range","policy":"reject","rule":{"operator":"AND","rules":[{"index":"0x7000:0x03","max":50},{"index":"0x7000:0x04","max":30}]}}]})")
                .object();
        SecureRulesDialog dialog("0x00000001:0x00000002:0x00000003", schema,
                                 temp.path() + "/devices.ini", 0, {}, nullptr);
        require(!button(dialog, "Apply to Service")->isEnabled(), "offline apply disabled");
        auto *tree = dialog.findChild<QTreeWidget *>();
        require(tree && tree->topLevelItemCount() == 1, "existing rule tree loaded");
        button(dialog, "Save")->click();
        QFile saved(temp.path() + "/secure-rules/control-board.json");
        require(saved.open(QIODevice::ReadOnly), "rule JSON saved");
        auto root = QJsonDocument::fromJson(saved.readAll()).object();
        require(root["output_limits"].toArray()[0].toObject()["rule"].toObject()["operator"] ==
                    "AND",
                "tree JSON generated");
        const auto firstPredicate = root["output_limits"]
                                        .toArray()[0]
                                        .toObject()["rule"]
                                        .toObject()["rules"]
                                        .toArray()[0]
                                        .toObject();
        require(firstPredicate["slave"].toInt() == 1 &&
                    firstPredicate["device_key"].toString() == "0x00000001:0x00000002:0x00000003",
                "tree JSON binds every output predicate to a slave and exact identity");
        button(dialog, "Explain")->click();
        auto views = dialog.findChildren<QGraphicsView *>();
        require(views.size() == 1, "explain graph opened");
        int links = 0;
        for (auto *item : views[0]->scene()->items())
        {
            if (item->type() == QGraphicsLineItem::Type)
            {
                ++links;
            }
        }

        require(links == 2, "valid predicates have linkage lines");
        auto *group = tree->topLevelItem(0)->child(0);
        auto *predicateItem = group->child(0);
        for (int column = 1; column <= 5; ++column)
        {
            auto *item = column == 1 ? group : predicateItem;
            const auto index = tree->indexFromItem(item, column);
            auto *editor = tree->itemDelegate()->createEditor(tree, QStyleOptionViewItem{}, index);
            auto *combo = qobject_cast<QComboBox *>(editor);
            require(combo && !combo->isEditable() && combo->count() > 0,
                    "rule operators and operands use populated, fixed-choice dropdowns");
            tree->itemDelegate()->setEditorData(editor, index);
            require(combo->currentText() == item->text(column),
                    "dropdown preserves existing rule value");
            delete editor;
        }
        require(tree->headerItem()->text(1) == "Operator" &&
                    tree->headerItem()->text(2) == "Slave ID" &&
                    tree->headerItem()->text(3) == "Device identity" &&
                    tree->headerItem()->text(4) == "Object:subindex" &&
                    tree->headerItem()->text(5) == "Predicate" &&
                    tree->headerItem()->text(6) == "Value",
                "operator, group-qualified operands, predicate and value have separate labels");
        group->child(0)->setText(6, "2");
        group->child(1)->setText(4, "0x7000:0x03");
        group->child(1)->setText(5, ">=");
        group->child(1)->setText(6, "3");
        button(dialog, "Explain")->click();
        views = dialog.findChildren<QGraphicsView *>();
        require(views.size() == 2, "conflict graph opened");
        links = 0;
        for (auto *item : views.last()->scene()->items())
        {
            if (item->type() == QGraphicsLineItem::Type)
            {
                ++links;
            }
        }

        require(links == 0, "conflicting predicates shown disconnected");
        bool rejected = false;
        for (auto *label : dialog.findChildren<QLabel *>())
        {
            rejected |= label->text().startsWith("REJECTED:");
        }

        require(rejected, "conflict is explicitly marked rejected");
        DexRobot::PdoOutputLimits compiler;
        QString error;
        require(SecureRulesDialog::validateDocument(dialog.generatedDocument(), compiler, error),
                "saved valid document remains available");
        auto groupSchema = schema;
        QJsonArray outputs;
        const QString key1 = "0x00000001:0x00000002:0x00000003";
        const QString key2 = "0x00000001:0x00000004:0x00000005";
        const auto fields =
            schema.value("pdo").toObject().value("output").toObject().value("fields").toArray();
        outputs.append(QJsonObject{{"slave", 3},
                                   {"device_key", key1},
                                   {"group_offset_bytes", 0},
                                   {"size_bytes", 4},
                                   {"fields", fields}});
        outputs.append(QJsonObject{{"slave", 4},
                                   {"device_key", key2},
                                   {"group_offset_bytes", 4},
                                   {"size_bytes", 4},
                                   {"fields", fields}});
        groupSchema["device_key"] = key1;
        groupSchema["group_outputs"] = outputs;
        groupSchema["output_limits"] = QJsonArray{QJsonObject{
            {"id", "coupled"},
            {"policy", "reject"},
            {"rule", QJsonObject{{"operator", "AND"},
                                 {"rules", QJsonArray{QJsonObject{{"slave", 3},
                                                                  {"device_key", key1},
                                                                  {"index", "0x7000:0x03"},
                                                                  {"max", 50}},
                                                      QJsonObject{{"slave", 4},
                                                                  {"device_key", key2},
                                                                  {"index", "0x7000:0x03"},
                                                                  {"min", 3}}}}}}}};
        require(SecureRulesDialog::validateDocument(groupSchema, compiler, error),
                "group schema binds each repeated object to slave and exact identity");
        auto wrongIdentity = groupSchema;
        auto badRules = wrongIdentity["output_limits"].toArray();
        auto badRule = badRules[0].toObject();
        auto expression = badRule["rule"].toObject();
        auto predicates = expression["rules"].toArray();
        auto secondPredicate = predicates[1].toObject();
        secondPredicate["device_key"] = key1;
        predicates[1] = secondPredicate;
        expression["rules"] = predicates;
        badRule["rule"] = expression;
        badRules[0] = badRule;
        wrongIdentity["output_limits"] = badRules;
        require(!SecureRulesDialog::validateDocument(wrongIdentity, compiler, error),
                "group predicate rejects a mismatched expected device identity");
        auto rangeSchema = schema;
        rangeSchema["output_limits"] = QJsonArray{QJsonObject{
            {"id", "range"},
            {"policy", "reject"},
            {"rule", QJsonObject{{"index", "0x7000:0x03"}, {"min", -20}, {"max", 50}}}}};
        SecureRulesDialog rangeDialog("0x00000001:0x00000002:0x00000003", rangeSchema,
                                      temp.path() + "/devices.ini", 0, {}, nullptr);
        auto *rangeTree = rangeDialog.findChild<QTreeWidget *>();
        auto *rangeGroup = rangeTree->topLevelItem(0)->child(0);
        require(rangeGroup->text(1) == "AND" && rangeGroup->childCount() == 2 &&
                    rangeGroup->child(0)->text(5) == ">=" &&
                    rangeGroup->child(0)->text(6) == "-20" &&
                    rangeGroup->child(1)->text(5) == "<=" && rangeGroup->child(1)->text(6) == "50",
                "existing minimum and maximum render as two Predicate/Value rows");
        button(rangeDialog, "Save")->click();
        DexRobot::PdoOutputLimits rangeCompiler;
        QString rangeError;
        require(SecureRulesDialog::validateDocument(rangeDialog.generatedDocument(), rangeCompiler,
                                                    rangeError),
                "range rows serialize to a valid expression tree");
        button(rangeDialog, "Add rule")->click();
        auto *newRule = rangeTree->topLevelItem(rangeTree->topLevelItemCount() - 1);
        auto *newPredicate = newRule;
        require(newRule->childCount() == 0 && newRule->text(1).isEmpty(),
                "Add rule starts with one predicate and no boolean relation");
        require(rangeTree->isColumnHidden(3), "device identity is not a visible column");
        require(rangeTree->headerItem()->text(7) == "Object Semantic" &&
                    rangeTree->header()->visualIndex(7) == rangeTree->header()->visualIndex(4) + 1,
                "Object Semantic is displayed beside Object:subindex");
        require(newPredicate->text(7).isEmpty(), "missing object semantics stay empty");
        auto *semanticEditor = rangeTree->itemDelegate()->createEditor(
            rangeTree, QStyleOptionViewItem{}, rangeTree->indexFromItem(newPredicate, 7));
        require(!semanticEditor, "Object Semantic is read-only");
        auto semanticSchema = schema;
        auto semanticPdo = semanticSchema["pdo"].toObject();
        auto semanticOutput = semanticPdo["output"].toObject();
        auto semanticFields = semanticOutput["fields"].toArray();
        auto semanticField = semanticFields[0].toObject();
        semanticField["meaning"] = "Thumb joint target angle";
        semanticFields[0] = semanticField;
        semanticOutput["fields"] = semanticFields;
        semanticPdo["output"] = semanticOutput;
        semanticSchema["pdo"] = semanticPdo;
        SecureRulesDialog semanticDialog("0x00000001:0x00000002:0x00000003", semanticSchema,
                                        temp.path() + "/devices.ini", 0, {}, nullptr);
        button(semanticDialog, "Add rule")->click();
        auto *semanticTree = semanticDialog.findChild<QTreeWidget *>();
        auto *semanticRule = semanticTree->topLevelItem(semanticTree->topLevelItemCount() - 1);
        require(semanticRule->text(7) == "Thumb joint target angle",
                "loaded schema meaning is displayed");
        semanticRule->setText(4, "0x7000:0x04");
        require(semanticRule->text(7).isEmpty(), "changing object clears stale semantics");
        require(semanticTree->header()->visualIndex(8) == 8,
                "delete button column is last");
        auto *removePredicate = qobject_cast<QPushButton *>(semanticTree->itemWidget(semanticRule, 8));
        require(removePredicate && removePredicate->text() == "-", "predicate has delete button");
        const int previousRules = semanticTree->topLevelItemCount();
        removePredicate->click();
        require(semanticTree->topLevelItemCount() == previousRules - 1,
                "row delete removes a single predicate rule");
        auto *ruleWithChildren = semanticTree->topLevelItem(0);
        require(ruleWithChildren && ruleWithChildren->childCount() > 0,
                "subtree deletion test has child expressions");
        auto *removeRule = qobject_cast<QPushButton *>(semanticTree->itemWidget(ruleWithChildren, 8));
        require(removeRule, "parent rule has delete button");
        removeRule->click();
        require(semanticTree->topLevelItemCount() == 0,
                "parent row delete removes its complete expression subtree");
        for (int column = 2; column <= 5; ++column)
        {
            require(rangeTree->isPersistentEditorOpen(newPredicate, column),
                    "Add rule immediately displays operand and predicate dropdowns");
        }
        require(!newPredicate->text(4).isEmpty() && newPredicate->text(5) == "<=",
                "new rule has an initialized editable predicate");
        button(rangeDialog, "Save")->click();
        require(SecureRulesDialog::validateDocument(rangeDialog.generatedDocument(), rangeCompiler,
                                                    rangeError),
                "single-row predicate serializes to a valid rule");
        button(rangeDialog, "AND")->click();
        require(newRule->childCount() == 1 && newRule->child(0)->text(1) == "AND" &&
                    newRule->child(0)->childCount() == 1,
                "boolean relation is introduced only on explicit request");
        std::cout << "GUI structured JSON save, Predicate/Value ranges and Explain conflict links "
                     "passed\n";
        return 0;
    }
    catch (const std::exception &e)
    {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
