/**
 * Copyright (C) 2025 - 2027 DexRobot CO., LTD. China
 * Dual-licensed under GPL-3.0-only and a commercial license. See LICENSE.md.
 */
#pragma once
#include <QtWidgets>
#include <functional>
#include <cmath>
#include <utility>
#include "PdoOutputLimits.hxx"
#include "grcm_ipc.h"
#include <google/protobuf/util/json_util.h>

class SecureRulesChoiceDelegate final : public QStyledItemDelegate
{
    std::function<QStringList(const QModelIndex &)> choices_;

  public:
    SecureRulesChoiceDelegate(std::function<QStringList(const QModelIndex &)> choices,
                              QObject *parent)
        : QStyledItemDelegate(parent), choices_(std::move(choices))
    {
    }

    QWidget *createEditor(QWidget *parent, const QStyleOptionViewItem &option,
                          const QModelIndex &index) const override
    {
        if (index.column() == 7 || index.column() == 8)
        {
            return nullptr;
        }
        if (index.column() < 1 || index.column() > 5)
        {
            return QStyledItemDelegate::createEditor(parent, option, index);
        }
        if (!index.parent().isValid() && index.sibling(index.row(), 2).data().toString().isEmpty())
        {
            return nullptr;
        }
        const bool group = index.sibling(index.row(), 1).data().toString() == "AND" ||
                           index.sibling(index.row(), 1).data().toString() == "OR";
        if ((group && index.column() != 1) || (!group && index.column() == 1))
        {
            return nullptr;
        }
        auto *combo = new QComboBox(parent);
        combo->addItems(choices_(index));
        connect(combo, QOverload<int>::of(&QComboBox::activated), combo,
                [this, combo](int)
                {
                    emit const_cast<SecureRulesChoiceDelegate *>(this)->commitData(combo);
                });
        return combo;
    }

    void setEditorData(QWidget *editor, const QModelIndex &index) const override
    {
        if (auto *combo = qobject_cast<QComboBox *>(editor))
        {
            combo->setCurrentIndex(combo->findText(index.data().toString()));
            return;
        }
        QStyledItemDelegate::setEditorData(editor, index);
    }

    void setModelData(QWidget *editor, QAbstractItemModel *model,
                      const QModelIndex &index) const override
    {
        if (auto *combo = qobject_cast<QComboBox *>(editor))
        {
            if (combo->currentIndex() >= 0)
            {
                model->setData(index, combo->currentText());
            }
            return;
        }
        QStyledItemDelegate::setModelData(editor, model, index);
    }
};

// Shared structured rule editor, used by the console and schema editor.
class SecureRulesDialog final : public QDialog
{
    QTreeWidget *tree_;
    QLineEdit *path_, *inventory_;
    QLabel *feedback_;
    QPushButton *apply_;
    QString key_, serviceInventory_;
    QJsonObject schema_, generated_;
    std::function<grcm_client_t *()> client_;
    uint16_t slave_ = 0;
    QJsonArray groupOutputs_;
    uint64_t pending_ = 0;
    bool dirty_ = false, loading_ = false;

    void updateObjectSemantic(QTreeWidgetItem *item)
    {
        QString meaning;
        QJsonArray bindings = groupOutputs_;
        if (bindings.isEmpty())
        {
            bindings.append(QJsonObject{
                {"slave", slave_ == 0 ? 1 : slave_},
                {"fields", schema_.value("pdo").toObject().value("output")
                               .toObject().value("fields").toArray()}});
        }
        const auto address = item->text(4).split(':');
        if (address.size() == 2)
        {
            for (const auto &bindingValue : bindings)
            {
                const auto binding = bindingValue.toObject();
                if (binding.value("slave").toInt() != item->text(2).toInt())
                {
                    continue;
                }
                for (const auto &fieldValue : binding.value("fields").toArray())
                {
                    const auto field = fieldValue.toObject();
                    if (field.value("index").toString().toUInt(nullptr, 0) ==
                            address[0].toUInt(nullptr, 0) &&
                        field.value("subindex").toInt() == int(address[1].toUInt(nullptr, 0)))
                    {
                        meaning = field.value("meaning").toString();
                        break;
                    }
                }
            }
        }
        const QSignalBlocker blocker(tree_);
        item->setText(7, meaning);
    }

    void showChoiceEditors()
    {
        QTreeWidgetItemIterator it(tree_);
        while (*it)
        {
            auto *item = *it;
            updateObjectSemantic(item);
            if (!tree_->itemWidget(item, 8))
            {
                auto *remove = new QPushButton("-", tree_);
                remove->setToolTip("Delete this row and all child expressions");
                remove->setAccessibleName("Delete row and child expressions");
                remove->setFixedWidth(28);
                tree_->setItemWidget(item, 8, remove);
                connect(remove, &QPushButton::clicked, this,
                        [this, item]
                        {
                            delete item;
                            dirty_ = true;
                        });
            }
            if (item->parent() || !item->text(2).isEmpty())
            {
                const bool group = item->text(1) == "AND" || item->text(1) == "OR";
                for (int column = 1; column <= 5; ++column)
                {
                    if ((group && column == 1) || (!group && column > 1))
                    {
                        tree_->openPersistentEditor(item, column);
                    }
                }
            }
            ++it;
        }
    }

    QStringList cellChoices(const QModelIndex &index) const
    {
        if (index.column() == 1)
        {
            return {"AND", "OR"};
        }
        if (index.column() == 5)
        {
            return {"<", "<=", "==", ">=", ">"};
        }
        QJsonArray bindings = groupOutputs_;
        if (bindings.isEmpty())
        {
            bindings.append(QJsonObject{
                {"slave", slave_ == 0 ? 1 : slave_}, {"device_key", key_},
                {"fields", schema_.value("pdo").toObject().value("output")
                               .toObject().value("fields").toArray()}});
        }
        QStringList choices;
        const int slave = index.sibling(index.row(), 2).data().toInt();
        const QString identity = index.sibling(index.row(), 3).data().toString();
        for (const auto &value : bindings)
        {
            const auto binding = value.toObject();
            if (index.column() == 2)
            {
                choices << QString::number(binding.value("slave").toInt());
                continue;
            }
            if (binding.value("slave").toInt() != slave)
            {
                continue;
            }
            if (index.column() == 3)
            {
                choices << binding.value("device_key").toString();
            }
            else if (binding.value("device_key").toString() == identity)
            {
                for (const auto &fieldValue : binding.value("fields").toArray())
                {
                    const auto field = fieldValue.toObject();
                    choices << field.value("index").toString() +
                                   QString(":0x%1").arg(field.value("subindex").toInt(),
                                                       2, 16, QLatin1Char('0'));
                }
            }
        }
        choices.removeDuplicates();
        return choices;
    }

    QJsonObject node(QTreeWidgetItem *item) const
    {
        const auto kind = item->text(1).trimmed();
        const auto slaveText = item->text(2).trimmed();
        const auto identity = item->text(3).trimmed();
        const auto operand = item->text(4).trimmed();
        if (item->parent() && !item->text(0).trimmed().isEmpty())
        {
            throw QString("Expression nodes cannot have a rule name.");
        }
        if (kind == "AND" || kind == "OR")
        {
            if (!slaveText.isEmpty() || !identity.isEmpty() || !operand.isEmpty() ||
                !item->text(5).isEmpty() || !item->text(6).isEmpty())
            {
                throw QString("Groups cannot have an operand or numeric bounds.");
            }

            QJsonArray children;
            for (int i = 0; i < item->childCount(); ++i)
            {
                children.append(node(item->child(i)));
            }

            return {{"operator", kind}, {"rules", children}};
        }

        if (!kind.isEmpty())
        {
            throw QString("Operator must be AND or OR, or empty for a predicate.");
        }
        if (item->childCount())
        {
            throw QString("A predicate cannot have children.");
        }

        QJsonObject result{{"index", operand}};
        if (!slaveText.isEmpty() || !identity.isEmpty())
        {
            bool ok = false;
            const auto slave = slaveText.toUInt(&ok);
            if (!ok || slave == 0 || identity.isEmpty())
            {
                throw QString("Predicate requires a slave ID and device identity.");
            }
            result["slave"] = static_cast<int>(slave);
            result["device_key"] = identity;
        }
        const QString predicate = item->text(5).trimmed();
        if (predicate.isEmpty())
        {
            throw QString("Select a predicate operator.");
        }
        bool ok = false;
        const double n = item->text(6).trimmed().toDouble(&ok);
        if (!ok || std::floor(n) != n)
        {
            throw QString("Enter an integer predicate value.");
        }
        if (predicate == "<")
        {
            result["max"] = n - 1;
        }
        else if (predicate == "<=")
        {
            result["max"] = n;
        }
        else if (predicate == ">")
        {
            result["min"] = n + 1;
        }
        else if (predicate == ">=")
        {
            result["min"] = n;
        }
        else if (predicate == "==")
        {
            result["min"] = n;
            result["max"] = n;
        }
        else
        {
            throw QString("Predicate must be <, <=, ==, >= or >.");
        }

        return result;
    }

    void appendBound(QTreeWidgetItem *parent, const QJsonObject &value, const QString &predicate,
                     double bound)
    {
        auto *item = new QTreeWidgetItem(parent);
        item->setFlags(item->flags() | Qt::ItemIsEditable);
        item->setText(2, QString::number(value.value("slave").toInt(slave_ == 0 ? 1 : slave_)));
        item->setText(3, value.value("device_key").toString(key_));
        item->setText(4, value.value("index").toString());
        item->setText(5, predicate);
        item->setText(6, QString::number(bound, 'g', 17));
    }

    void appendNode(QTreeWidgetItem *parent, const QJsonObject &value)
    {
        if (value.contains("operator"))
        {
            auto *item = new QTreeWidgetItem(parent);
            item->setFlags(item->flags() | Qt::ItemIsEditable);
            item->setText(1, value.value("operator").toString());
            for (const auto &child : value.value("rules").toArray())
            {
                appendNode(item, child.toObject());
            }
            return;
        }

        if (value.contains("min") && value.contains("max"))
        {
            auto *group = new QTreeWidgetItem(parent);
            group->setFlags(group->flags() | Qt::ItemIsEditable);
            group->setText(1, "AND");
            appendBound(group, value, ">=", value.value("min").toDouble());
            appendBound(group, value, "<=", value.value("max").toDouble());
        }
        else if (value.contains("min"))
        {
            appendBound(parent, value, ">=", value.value("min").toDouble());
        }
        else if (value.contains("max"))
        {
            appendBound(parent, value, "<=", value.value("max").toDouble());
        }
    }

    void showDocument(const QJsonObject &document)
    {
        loading_ = true;
        schema_ = document;
        if (document.value("group_outputs").isArray() &&
            !document.value("group_outputs").toArray().isEmpty())
        {
            groupOutputs_ = document.value("group_outputs").toArray();
        }
        else if (!groupOutputs_.isEmpty())
        {
            schema_["group_outputs"] = groupOutputs_;
        }
        tree_->clear();
        for (const auto &value : document.value("output_limits").toArray())
        {
            const auto rule = value.toObject();
            auto *item = new QTreeWidgetItem(tree_, {rule.value("id").toString()});
            item->setFlags(item->flags() | Qt::ItemIsEditable);
            appendNode(item, rule.value("rule").toObject());
        }

        tree_->expandAll();
        showChoiceEditors();
        loading_ = false;
        dirty_ = false;
    }

    QJsonObject document() const
    {
        auto result = schema_;
        result["schema_version"] = 1;
        result["device_key"] = key_;
        QJsonArray limits;
        for (int i = 0; i < tree_->topLevelItemCount(); ++i)
        {
            auto *rule = tree_->topLevelItem(i);
            if (!rule->text(2).isEmpty())
            {
                limits.append(QJsonObject{{"id", rule->text(0)}, {"policy", "reject"},
                                          {"rule", node(rule)}});
                continue;
            }
            if (rule->childCount() != 1 || !rule->text(1).isEmpty() || !rule->text(2).isEmpty() ||
                !rule->text(3).isEmpty() || !rule->text(4).isEmpty() || !rule->text(5).isEmpty() ||
                !rule->text(6).isEmpty())
            {
                throw QString(
                    "Each named rule must have exactly one expression root and no bounds.");
            }

            limits.append(QJsonObject{
                {"id", rule->text(0)}, {"policy", "reject"}, {"rule", node(rule->child(0))}});
        }

        result["output_limits"] = limits;
        return result;
    }

  public:
    static bool validateDocument(const QJsonObject &doc, DexRobot::PdoOutputLimits &compiler,
                                 QString &error)
    {
        QJsonObject validationDoc = doc;
        if (doc.value("group_outputs").toArray().isEmpty())
        {
            std::function<QJsonObject(const QJsonObject &)> bindLocal =
                [&](const QJsonObject &source)
            {
                auto node = source;
                if (node.contains("operator"))
                {
                    QJsonArray children;
                    for (const auto &child : node.value("rules").toArray())
                    {
                        children.append(bindLocal(child.toObject()));
                    }
                    node["rules"] = children;
                }
                else if (node.contains("index") && !node.contains("slave") &&
                         !node.contains("device_key"))
                {
                    node["slave"] = 1;
                    node["device_key"] = doc.value("device_key").toString();
                }
                return node;
            };
            QJsonArray limits;
            for (const auto &ruleValue : doc.value("output_limits").toArray())
            {
                auto rule = ruleValue.toObject();
                rule["rule"] = bindLocal(rule.value("rule").toObject());
                limits.append(rule);
            }
            validationDoc["output_limits"] = limits;
        }
        google::protobuf::Struct parsed;
        auto status = google::protobuf::util::JsonStringToMessage(
            QJsonDocument(validationDoc).toJson().toStdString(), &parsed);
        if (!status.ok())
        {
            error = QString::fromStdString(status.ToString());
            return false;
        }

        const auto identity = doc.value("identity").toObject();
        if (!identity.isEmpty())
        {
            bool a = false, b = false, c = false;
            auto declared = DexRobot::PdoOutputLimits::deviceKey(
                identity.value("vendor_id").toString().toUInt(&a, 0),
                identity.value("product_id").toString().toUInt(&b, 0),
                identity.value("revision").toString().toUInt(&c, 0));
            if (!a || !b || !c ||
                declared != DexRobot::PdoOutputLimits::canonicalDeviceKey(
                                doc.value("device_key").toString().toStdString()))
            {
                error = "Schema identity conflicts with device_key.";
                return false;
            }
        }

        const auto output = doc.value("pdo").toObject().value("output").toObject();
        const auto fields = output.value("fields").toArray();
        if (fields.isEmpty())
        {
            error = "Load a schema containing PDO output fields first.";
            return false;
        }

        std::vector<DexRobot::PdoOutputLimits::Field> wire, typed;
        size_t offset = 0;
        for (const auto &v : fields)
        {
            auto f = v.toObject();
            const int bits = f.value("bit_length").toInt();
            if (bits != 8 && bits != 16 && bits != 32 && bits != 64)
            {
                error = "Only 8/16/32/64-bit integer fields are supported.";
                return false;
            }

            wire.push_back({f.value("index").toString().toStdString(),
                            uint8_t(f.value("subindex").toInt()), offset, unsigned(bits), false});
            offset += bits / 8;
        }

        std::string message;
        const auto group = doc.value("group_outputs").toArray();
        bool ok = true;
        if (group.isEmpty())
        {
            uint16_t boundSlave = 0;
            QString boundKey;
            bool sawQualified = false;
            bool sawUnqualified = false;
            bool invalidBinding = false;
            std::function<void(const QJsonObject &)> inspect = [&](const QJsonObject &node)
            {
                if (node.contains("operator"))
                {
                    for (const auto &child : node.value("rules").toArray())
                    {
                        inspect(child.toObject());
                    }
                    return;
                }
                if (!node.contains("index"))
                {
                    return;
                }
                if (!node.contains("slave") && !node.contains("device_key"))
                {
                    sawUnqualified = true;
                    return;
                }
                bool slaveOk = false;
                const uint32_t nodeSlave = node.value("slave").toVariant().toUInt(&slaveOk);
                const QString nodeKey =
                    QString::fromStdString(DexRobot::PdoOutputLimits::canonicalDeviceKey(
                        node.value("device_key").toString().toStdString()));
                if (!slaveOk || nodeSlave == 0 || nodeSlave > 65535 || nodeKey.isEmpty() ||
                    nodeKey != QString::fromStdString(DexRobot::PdoOutputLimits::canonicalDeviceKey(
                                   doc.value("device_key").toString().toStdString())))
                {
                    invalidBinding = true;
                    return;
                }
                if (sawQualified && (boundSlave != nodeSlave || boundKey != nodeKey))
                {
                    invalidBinding = true;
                    return;
                }
                boundSlave = static_cast<uint16_t>(nodeSlave);
                boundKey = nodeKey;
                sawQualified = true;
            };
            for (const auto &rule : doc.value("output_limits").toArray())
            {
                inspect(rule.toObject().value("rule").toObject());
            }
            if (invalidBinding || (sawQualified && sawUnqualified))
            {
                error = "Predicates without group_outputs must use one consistent slave and "
                        "device_key.";
                return false;
            }
            if (sawQualified || sawUnqualified)
            {
                if (!sawQualified)
                {
                    boundSlave = 1;
                    boundKey = QString::fromStdString(DexRobot::PdoOutputLimits::canonicalDeviceKey(
                        doc.value("device_key").toString().toStdString()));
                }
                for (auto &field : wire)
                {
                    field.slave = boundSlave;
                    field.deviceKey = boundKey.toStdString();
                }
            }
        }
        ok = DexRobot::PdoOutputLimits::schemaFields(parsed, wire, offset, typed, message);
        if (ok && !group.isEmpty())
        {
            std::vector<DexRobot::PdoOutputLimits::Field> groupWire;
            for (const auto &value : group)
            {
                const auto binding = value.toObject();
                const int id = binding.value("slave").toInt();
                const int base = binding.value("group_offset_bytes").toInt(-1);
                const QString identity = binding.value("device_key").toString();
                const auto list = binding.value("fields").toArray();
                if (id <= 0 || base < 0 || identity.isEmpty())
                {
                    ok = false;
                    message = "Invalid group output binding.";
                    break;
                }
                for (const auto &item : list)
                {
                    const auto field = item.toObject();
                    const int bits = field.value("bit_length").toInt();
                    if (bits != 8 && bits != 16 && bits != 32 && bits != 64)
                    {
                        ok = false;
                        message = "Only 8/16/32/64-bit integer fields are supported.";
                        break;
                    }
                    groupWire.push_back({field.value("index").toString().toStdString(),
                                         uint8_t(field.value("subindex").toInt()),
                                         size_t(base + field.value("offset_bytes").toInt()),
                                         unsigned(bits), false, uint16_t(id),
                                         identity.toStdString()});
                }
            }
            if (ok)
            {
                ok =
                    DexRobot::PdoOutputLimits::groupSchemaFields(parsed, groupWire, typed, message);
            }
        }
        if (ok)
        {
            ok = compiler.compile(parsed, typed, message);
        }
        error = QString::fromStdString(message);
        return ok;
    }

  private:
    QString rulesDirectory() const
    {
        return QFileInfo(inventory_->text()).absoluteDir().filePath("secure-rules");
    }

    void openFile()
    {
        if (dirty_)
        {
            const auto answer = QMessageBox::question(
                this, "Unsaved secure rules", "Save changes before opening another file?",
                QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel);
            if (answer == QMessageBox::Cancel || (answer == QMessageBox::Save && !save(false)))
            {
                return;
            }
        }

        const QString file = QFileDialog::getOpenFileName(this, "Open schema or secure rules",
                                                          rulesDirectory(), "JSON (*.json)");
        if (file.isEmpty())
        {
            return;
        }

        QFile input(file);
        if (!input.open(QIODevice::ReadOnly) || input.size() > 1024 * 1024)
        {
            throw QString("Cannot read file or file exceeds 1 MiB.");
        }

        QJsonParseError error;
        auto parsed = QJsonDocument::fromJson(input.readAll(), &error);
        if (error.error != QJsonParseError::NoError || !parsed.isObject())
        {
            throw error.errorString();
        }

        auto doc = parsed.object();
        if (doc.contains("device_key") &&
            QString::fromStdString(DexRobot::PdoOutputLimits::canonicalDeviceKey(
                doc.value("device_key").toString().toStdString())) != key_)
        {
            throw QString("Device key differs from selected slave.");
        }

        const auto id = doc.value("identity").toObject();
        if (!id.isEmpty())
        {
            bool a = false, b = false, c = false;
            auto actual = DexRobot::PdoOutputLimits::deviceKey(
                id.value("vendor_id").toString().toUInt(&a, 0),
                id.value("product_id").toString().toUInt(&b, 0),
                id.value("revision").toString().toUInt(&c, 0));
            if (!a || !b || !c || QString::fromStdString(actual) != key_)
            {
                throw QString("Schema identity differs from selected slave.");
            }
        }

        auto checked = doc;
        checked["device_key"] = key_;
        if (!checked.contains("output_limits"))
        {
            checked["output_limits"] = QJsonArray{};
        }

        DexRobot::PdoOutputLimits compiler;
        QString validationError;
        if (!validateDocument(checked, compiler, validationError))
        {
            throw validationError;
        }

        showDocument(doc);
        if (doc.contains("output_limits"))
        {
            path_->setText(file);
        }

        feedback_->setText("Loaded locally. Save and Apply to Service to activate.");
    }

    void checkInventory() const
    {
        if (!QFileInfo::exists(inventory_->text()))
        {
            if (client_)
            {
                throw QString("Cannot read the selected device inventory.");
            }

            return; // Offline authoring may precede deployment of devices.ini.
        }

        QSettings ini(inventory_->text(), QSettings::IniFormat);
        bool declared = false;
        for (const auto &group : ini.childGroups())
        {
            if (group != "device" && !group.startsWith("device-"))
            {
                continue;
            }

            ini.beginGroup(group);
            const auto enabled = ini.value("enable", "true").toString().trimmed().toLower();
            if (enabled == "true" || enabled == "1" || enabled == "yes" || enabled == "on")
            {
                for (const auto &name : ini.childKeys())
                {
                    if (!QRegularExpression("^slave[0-9]+$").match(name).hasMatch())
                    {
                        continue;
                    }

                    const auto raw = ini.value(name);
                    const auto parts =
                        (raw.userType() == QMetaType::QStringList ? raw.toStringList().join(",")
                                                                  : raw.toString())
                            .split('|');
                    if (parts.size() < 3)
                    {
                        continue;
                    }

                    bool a = false, b = false, c = false;
                    auto key = DexRobot::PdoOutputLimits::deviceKey(
                        parts[0].trimmed().toUInt(&a, 0), parts[1].trimmed().toUInt(&b, 0),
                        parts[2].trimmed().toUInt(&c, 0));
                    if (a && b && c && QString::fromStdString(key) == key_)
                    {
                        declared = true;
                    }
                }
            }

            ini.endGroup();
        }

        if (!declared)
        {
            throw QString("The exact vendor/product/revision tuple is not enabled in the selected "
                          "inventory.");
        }
    }

    bool save(bool choose)
    {
        checkInventory();
        auto doc = document();
        DexRobot::PdoOutputLimits compiler;
        QString error;
        if (!validateDocument(doc, compiler, error))
        {
            throw error;
        }

        QString destination = path_->text();
        if (choose || destination.isEmpty())
        {
            destination = QFileDialog::getSaveFileName(this, "Save secure rules",
                                                       rulesDirectory() + "/control-board.json",
                                                       "JSON (*.json)");
        }

        if (destination.isEmpty())
        {
            return false;
        }

        if (QFile::exists(destination))
        {
            QFile old(destination);
            if (!old.open(QIODevice::ReadOnly))
            {
                throw old.errorString();
            }

            const auto oldKey =
                QJsonDocument::fromJson(old.readAll()).object().value("device_key").toString();
            if (!oldKey.isEmpty() &&
                QString::fromStdString(
                    DexRobot::PdoOutputLimits::canonicalDeviceKey(oldKey.toStdString())) != key_)
            {
                throw QString(
                    "This file belongs to another device identity; choose another filename.");
            }
        }

        if (!QDir().mkpath(QFileInfo(destination).absolutePath()))
        {
            throw QString("Cannot create rule directory.");
        }

        const auto bytes = QJsonDocument(doc).toJson();
        if (bytes.size() > 1024 * 1024)
        {
            throw QString("Rule file exceeds 1 MiB.");
        }

        QSaveFile file(destination);
        if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit())
        {
            throw file.errorString();
        }

        path_->setText(destination);
        schema_ = doc;
        generated_ = doc;
        dirty_ = false;
        feedback_->setText(
            "Saved locally. Active service rules are unchanged until Apply to Service.");
        return true;
    }

    void explain()
    {
        auto doc = document();
        DexRobot::PdoOutputLimits compiler;
        QString error;
        const bool valid = validateDocument(doc, compiler, error);
        auto *dialog = new QDialog(this);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->setWindowTitle("Explain Secure Rules");
        dialog->resize(1050, 650);
        auto *layout = new QVBoxLayout(dialog);
        auto *message = new QLabel(
            valid ? "All branches are satisfiable. All named rules are combined with AND."
                  : "REJECTED: " + error,
            dialog);
        message->setWordWrap(true);
        message->setTextInteractionFlags(Qt::TextSelectableByMouse);
        if (!valid)
        {
            message->setStyleSheet("color: #c03030");
        }

        layout->addWidget(message);
        auto *view = new QGraphicsView(dialog);
        auto *scene = new QGraphicsScene(view);
        view->setScene(scene);
        view->setDragMode(QGraphicsView::ScrollHandDrag);
        layout->addWidget(view);
        QSet<QString> conflicts;
        auto conflictPaths = compiler.conflictPaths();
        std::sort(conflictPaths.begin(), conflictPaths.end(),
                  [](const auto &a, const auto &b)
                  {
                      return a.size() < b.size();
                  });

        for (const auto &path : conflictPaths)
        {
            const auto candidate = QString::fromStdString(path);
            bool descendant = false;
            for (const auto &ancestor : conflicts)
            {
                descendant |= candidate.startsWith(ancestor + "/");
            }

            if (!descendant)
            {
                conflicts.insert(candidate);
            }
        }

        qreal nextX = 0;
        std::function<QPointF(const QJsonObject &, QString, int, QString)> draw;
        draw = [&](const QJsonObject &n, QString path, int depth, QString prefix)
        {
            QList<QPair<QPointF, QString>> children;
            const auto array = n.value("rules").toArray();
            for (int i = 0; i < array.size(); ++i)
            {
                const auto childPath = path + "/rules/" + QString::number(i);
                children.append({draw(array[i].toObject(), childPath, depth + 1, {}), childPath});
            }

            const qreal x = children.isEmpty()
                                ? std::exchange(nextX, nextX + 250)
                                : (children.first().first.x() + children.last().first.x()) / 2;
            const QPointF point(x, depth * 115);
            QString text = prefix + (n.contains("operator") ? n.value("operator").toString()
                                                            : n.value("index").toString());
            if (n.contains("min"))
            {
                text += "\nmin: " + QString::number(n["min"].toDouble(), 'g', 16);
            }

            if (n.contains("max"))
            {
                text += "  max: " + QString::number(n["max"].toDouble(), 'g', 16);
            }

            const bool isolated = conflicts.contains(path);
            if (isolated)
            {
                text += "\nCONFLICT (disconnected)";
            }

            scene->addRect(x - 115, point.y(), 230, 78, QPen(isolated ? Qt::red : Qt::gray),
                           QBrush(isolated ? QColor("#ffe0e0") : QColor("#f0f4fa")));
            auto *label = scene->addText(text);
            label->setTextWidth(220);
            label->setPos(x - 110, point.y());
            for (const auto &child : children)
            {
                if (!conflicts.contains(child.second))
                {
                    scene->addLine(x, point.y() + 78, child.first.x(), child.first.y(),
                                   QPen(Qt::darkGray));
                }
            }

            return point;
        };

        const auto rules = doc.value("output_limits").toArray();
        for (int i = 0; i < rules.size(); ++i)
        {
            const auto rule = rules[i].toObject();
            draw(rule.value("rule").toObject(), "/output_limits/" + QString::number(i) + "/rule", 0,
                 rule.value("id").toString() + "\n");
            nextX += 100;
        }

        dialog->show();
    }

  protected:
    void reject() override
    {
        if (dirty_)
        {
            const auto answer = QMessageBox::question(
                this, "Unsaved secure rules", "Save changes before closing?",
                QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel);
            if (answer == QMessageBox::Cancel)
            {
                return;
            }

            if (answer == QMessageBox::Save)
            {
                try
                {
                    if (!save(false))
                    {
                        return;
                    }
                }
                catch (const QString &error)
                {
                    QMessageBox::warning(this, "Secure Rules", error);
                    return;
                }
            }
        }

        QDialog::reject();
    }

  public:
    const QJsonObject &generatedDocument() const
    {
        return generated_;
    }

    SecureRulesDialog(QString key, QJsonObject schema, QString inventory, uint16_t slave,
                      std::function<grcm_client_t *()> client, QWidget *parent,
                      QJsonArray groupOutputs = {})
        : QDialog(parent), key_(std::move(key)),
          serviceInventory_(inventory.isEmpty() ? "/etc/dexrobot/devices.ini" : inventory),
          client_(std::move(client)), slave_(slave)
    {
        groupOutputs_ = std::move(groupOutputs);
        if (!groupOutputs_.isEmpty())
        {
            schema["group_outputs"] = groupOutputs_;
        }
        setWindowTitle("Secure Rules - " + key_);
        resize(1000, 650);
        auto *layout = new QVBoxLayout(this);
        layout->addWidget(new QLabel("Device identity (vendor : product : revision): " + key_));
        auto *form = new QFormLayout;
        inventory_ = new QLineEdit(serviceInventory_, this);
        auto *inventoryRow = new QWidget(this);
        auto *inventoryLayout = new QHBoxLayout(inventoryRow);
        inventoryLayout->setContentsMargins(0, 0, 0, 0);
        inventoryLayout->addWidget(inventory_);
        auto *browse = new QPushButton("Browse…", this);
        inventoryLayout->addWidget(browse);
        connect(browse, &QPushButton::clicked, this,
                [this]
                {
                    auto path = QFileDialog::getOpenFileName(this, "Select devices.ini",
                                                             inventory_->text(), "INI (*.ini)");
                    if (!path.isEmpty())
                    {
                        inventory_->setText(path);
                    }
                });

        form->addRow("Device inventory", inventoryRow);
        path_ = new QLineEdit(
            QFileInfo(serviceInventory_).absoluteDir().filePath("secure-rules/control-board.json"),
            this);
        form->addRow("Rule file", path_);
        layout->addLayout(form);
        feedback_ = new QLabel("Bounds are inclusive raw integers. Save persists; Apply explicitly "
                               "activates. Empty rule list disables limits.",
                               this);
        feedback_->setWordWrap(true);
        layout->addWidget(feedback_);
        tree_ = new QTreeWidget(this);
        tree_->setHeaderLabels({"Rule name", "Operator", "Slave ID", "Device identity",
                                "Object:subindex", "Predicate", "Value", "Object Semantic", ""});
        tree_->setColumnHidden(3, true);
        tree_->header()->moveSection(7, 5);
        tree_->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
        tree_->setItemDelegate(new SecureRulesChoiceDelegate(
            [this](const QModelIndex &index) { return cellChoices(index); }, tree_));
        tree_->setEditTriggers(QAbstractItemView::DoubleClicked |
                               QAbstractItemView::SelectedClicked |
                               QAbstractItemView::EditKeyPressed);
        layout->addWidget(tree_);
        connect(tree_, &QTreeWidget::itemChanged, this,
                [this](QTreeWidgetItem *item, int column)
                {
                    if (!loading_ && (column == 2 || column == 3))
                    {
                        const QSignalBlocker blocker(tree_);
                        if (column == 2)
                        {
                            const auto identities = cellChoices(tree_->indexFromItem(item, 3));
                            item->setText(3, identities.value(0));
                        }
                        const auto objects = cellChoices(tree_->indexFromItem(item, 4));
                        if (!objects.contains(item->text(4)))
                        {
                            item->setText(4, objects.value(0));
                        }
                        for (int dependent = column + 1; dependent <= 4; ++dependent)
                        {
                            tree_->closePersistentEditor(item, dependent);
                            tree_->openPersistentEditor(item, dependent);
                        }
                    }
                    if (column == 2 || column == 3 || column == 4)
                    {
                        updateObjectSemantic(item);
                    }
                    if (!loading_)
                    {
                        dirty_ = true;
                    }
                });

        connect(tree_->model(), &QAbstractItemModel::rowsInserted, this,
                [this]
                {
                    QTimer::singleShot(0, this, [this] { showChoiceEditors(); });
                    if (!loading_)
                    {
                        dirty_ = true;
                    }
                });

        connect(tree_->model(), &QAbstractItemModel::rowsRemoved, this,
                [this]
                {
                    if (!loading_)
                    {
                        dirty_ = true;
                    }
                });

        auto *buttons = new QHBoxLayout;
        layout->addLayout(buttons);
        auto add = [&](QString title, std::function<void()> fn)
        {
            auto *button = new QPushButton(title, this);
            buttons->addWidget(button);
            connect(button, &QPushButton::clicked, this,
                    [this, fn]
                    {
                        try
                        {
                            fn();
                        }
                        catch (const QString &e)
                        {
                            feedback_->setText("REJECTED: " + e);
                            QMessageBox::warning(this, "Secure Rules", e);
                        }
                    });

            return button;
        };

        add("Open…",
            [this]
            {
                openFile();
            });

        add("Add rule",
            [this]
            {
                auto *item = new QTreeWidgetItem(
                    tree_, {"rule-" + QString::number(tree_->topLevelItemCount() + 1)});
                item->setFlags(item->flags() | Qt::ItemIsEditable);
                auto *predicate = item;
                const auto slaves = cellChoices(tree_->indexFromItem(predicate, 2));
                predicate->setText(2, slaves.value(0));
                const auto identities = cellChoices(tree_->indexFromItem(predicate, 3));
                predicate->setText(3, identities.value(0));
                const auto objects = cellChoices(tree_->indexFromItem(predicate, 4));
                predicate->setText(4, objects.value(0));
                predicate->setText(5, "<=");
                predicate->setText(6, "0");
                item->setExpanded(true);
                tree_->setCurrentItem(predicate);
                showChoiceEditors();
            });

        auto addExpression = [this](QString kind)
        {
            auto *parent = tree_->currentItem();
            if (!parent)
            {
                throw QString("Select a named rule or group first.");
            }

            if (!parent->parent() && !parent->text(2).isEmpty())
            {
                if (kind != "AND" && kind != "OR")
                {
                    throw QString("Choose AND or OR to relate another expression to this rule.");
                }
                const QSignalBlocker blocker(tree_);
                QStringList values;
                for (int column = 1; column <= 6; ++column)
                {
                    values << parent->text(column);
                    tree_->closePersistentEditor(parent, column);
                    parent->setText(column, QString());
                }
                auto *group = new QTreeWidgetItem(parent);
                group->setFlags(group->flags() | Qt::ItemIsEditable);
                group->setText(1, kind);
                auto *predicate = new QTreeWidgetItem(group);
                predicate->setFlags(predicate->flags() | Qt::ItemIsEditable);
                for (int column = 1; column <= 6; ++column)
                {
                    predicate->setText(column, values[column - 1]);
                }
                parent->setExpanded(true);
                group->setExpanded(true);
                tree_->setCurrentItem(group);
                showChoiceEditors();
                dirty_ = true;
                return;
            }

            if (parent->parent() && parent->text(1) != "AND" && parent->text(1) != "OR")
            {
                parent = parent->parent();
            }

            if (!parent->parent() && parent->childCount())
            {
                throw QString("A named rule already has an expression root; select a group.");
            }

            if (kind == "predicate")
            {
                QStringList addresses;
                if (!groupOutputs_.isEmpty())
                {
                    for (const auto &bindingValue : groupOutputs_)
                    {
                        const auto binding = bindingValue.toObject();
                        for (const auto &fieldValue : binding.value("fields").toArray())
                        {
                            const auto field = fieldValue.toObject();
                            addresses << QString("slave %1 | %2 | %3:0x%4")
                                             .arg(binding.value("slave").toInt())
                                             .arg(binding.value("device_key").toString())
                                             .arg(field.value("index").toString())
                                             .arg(field.value("subindex").toInt(), 2, 16,
                                                  QLatin1Char('0'));
                        }
                    }
                }
                else
                {
                    const auto fields = schema_.value("pdo")
                                            .toObject()
                                            .value("output")
                                            .toObject()
                                            .value("fields")
                                            .toArray();
                    for (const auto &v : fields)
                    {
                        const auto f = v.toObject();
                        addresses << f.value("index").toString() +
                                         QString(":0x%1").arg(f.value("subindex").toInt(), 2, 16,
                                                              QLatin1Char('0'));
                    }
                }

                if (addresses.isEmpty())
                {
                    throw QString("Open a PDO output schema first.");
                }

                bool ok = false;
                kind = QInputDialog::getItem(this, "Add predicate", "Mapped output object",
                                             addresses, 0, false, &ok);
                if (!ok)
                {
                    return;
                }
            }

            auto *item = new QTreeWidgetItem(parent);
            if (kind == "AND" || kind == "OR")
            {
                item->setText(1, kind);
            }
            else if (!groupOutputs_.isEmpty())
            {
                const auto parts = kind.split(" | ");
                if (parts.size() != 3)
                {
                    throw QString("Invalid selected group output field.");
                }
                item->setText(2, parts[0].mid(QString("slave ").size()));
                item->setText(3, parts[1]);
                item->setText(4, parts[2]);
            }
            else
            {
                item->setText(2, QString::number(slave_ == 0 ? 1 : slave_));
                item->setText(3, key_);
                item->setText(4, kind);
            }
            item->setFlags(item->flags() | Qt::ItemIsEditable);
            if (kind != "AND" && kind != "OR")
            {
                item->setText(5, "<=");
                item->setText(6, "0");
            }
            parent->setExpanded(true);
            tree_->setCurrentItem(item);
        };

        add("Predicate",
            [addExpression]
            {
                addExpression("predicate");
            });

        add("AND",
            [addExpression]
            {
                addExpression("AND");
            });

        add("OR",
            [addExpression]
            {
                addExpression("OR");
            });

        add("Remove",
            [this]
            {
                delete tree_->currentItem();
            });

        add("Explain",
            [this]
            {
                explain();
            });

        add("Save",
            [this]
            {
                save(false);
            });

        add("Save as…",
            [this]
            {
                save(true);
            });

        apply_ =
            add("Apply to Service",
                [this]
                {
                    if (pending_)
                    {
                        throw QString("A reload request is already in progress.");
                    }

                    auto *client = client_ ? client_() : nullptr;
                    if (!client)
                    {
                        throw QString(
                            "No active service connection. Save the file for later activation.");
                    }

                    checkInventory();
                    if (QFileInfo(inventory_->text()).absoluteFilePath() !=
                        QFileInfo(serviceInventory_).absoluteFilePath())
                    {
                        throw QString("Selected inventory differs from this service's inventory. "
                                      "Configure the service to use it first.");
                    }

                    if (QFileInfo(path_->text()).absolutePath() !=
                        QDir(rulesDirectory()).absolutePath())
                    {
                        throw QString("Save the rule file inside the selected inventory's "
                                      "secure-rules directory first.");
                    }

                    if (!save(false))
                    {
                        return;
                    }

                    uint64_t sequence = 0;
                    if (grcm_client_secure_rules_reload(client, slave_, &sequence) != GRCM_OK)
                    {
                        throw QString("Cannot queue reload; another request may be running.");
                    }

                    pending_ = sequence;
                    apply_->setEnabled(false);
                    feedback_->setText("Service is validating and compiling the saved rule file…");
                });

        apply_->setEnabled(bool(client_));
        auto *timer = new QTimer(this);
        timer->setInterval(100);
        connect(
            timer, &QTimer::timeout, this,
            [this]
            {
                if (!pending_)
                {
                    return;
                }

                auto *client = client_ ? client_() : nullptr;
                grcm_secure_rules_status status{};
                if (!client || grcm_client_secure_rules_status(client, &status) != GRCM_OK)
                {
                    pending_ = 0;
                    apply_->setEnabled(true);
                    feedback_->setText("Service disconnected; activation outcome is unknown. "
                                       "Reconnect and apply again.");
                    return;
                }

                if (status.sequence != pending_)
                {
                    pending_ = 0;
                    apply_->setEnabled(true);
                    feedback_->setText(
                        "Reload result was superseded by another client. Apply again to confirm.");
                    return;
                }

                if (status.state == 3 || status.state == 4)
                {
                    pending_ = 0;
                    apply_->setEnabled(true);
                    feedback_->setText(
                        QString(status.state == 3
                                    ? "ACTIVE (reload version %1): %2"
                                    : "REJECTED (active rules retained, reload version %1): %2")
                            .arg(status.active_version)
                            .arg(QString::fromUtf8(status.detail)));
                }
            });

        timer->start();
        showDocument(schema);
        // Reopen the registered file for this identity rather than starting with an empty list.
        const auto files = QDir(rulesDirectory()).entryList({"*.json"}, QDir::Files);
        for (const auto &file : (client_ ? files.mid(0, 64) : QStringList{}))
        {
            QFile input(QDir(rulesDirectory()).filePath(file));
            if (!input.open(QIODevice::ReadOnly) || input.size() > 1024 * 1024)
            {
                continue;
            }

            auto doc = QJsonDocument::fromJson(input.readAll()).object();
            if (QString::fromStdString(DexRobot::PdoOutputLimits::canonicalDeviceKey(
                    doc.value("device_key").toString().toStdString())) == key_)
            {
                DexRobot::PdoOutputLimits compiler;
                QString validationError;
                if (!validateDocument(doc, compiler, validationError))
                {
                    feedback_->setText("REJECTED registered file: " + validationError);
                    break;
                }

                showDocument(doc);
                path_->setText(input.fileName());
                break;
            }
        }

        connect(inventory_, &QLineEdit::editingFinished, this,
                [this]
                {
                    path_->setText(rulesDirectory() + "/control-board.json");
                });
    }
};
