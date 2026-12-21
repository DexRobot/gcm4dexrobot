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
        group->child(0)->setText(2, "2");
        group->child(1)->setText(0, "0x7000:0x03");
        group->child(1)->setText(1, "3");
        group->child(1)->setText(2, "");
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
        std::cout
            << "GUI structured JSON save, offline controls and Explain conflict links passed\n";
        return 0;
    }
    catch (const std::exception &e)
    {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
