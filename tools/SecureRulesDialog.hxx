/**
 * Copyright (C) 2025 - 2027 DexRobot CO., LTD. China
 * Dual-licensed under GPL-3.0-only and a commercial license. See LICENSE.md.
 */
#pragma once
#include <QtWidgets>
#include <functional>
#include <utility>
#include "PdoOutputLimits.hxx"
#include "grcm_ipc.h"
#include <google/protobuf/util/json_util.h>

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
    uint64_t pending_ = 0;
    bool dirty_ = false, loading_ = false;

    QJsonObject node(QTreeWidgetItem *item) const
    {
        const auto kind = item->text(0).trimmed();
        if (kind == "AND" || kind == "OR")
        {
            if (!item->text(1).isEmpty() || !item->text(2).isEmpty())
            {
                throw QString("Groups cannot have numeric bounds.");
            }

            QJsonArray children;
            for (int i = 0; i < item->childCount(); ++i)
            {
                children.append(node(item->child(i)));
            }

            return {{"operator", kind}, {"rules", children}};
        }

        if (item->childCount())
        {
            throw QString("A predicate cannot have children.");
        }

        QJsonObject result{{"index", kind}};
        for (int c = 1; c <= 2; ++c)
        {
            const QString text = item->text(c).trimmed();
            if (text.isEmpty())
            {
                continue;
            }

            bool ok = false;
            double n = text.toDouble(&ok);
            if (!ok)
            {
                throw QString("Invalid numeric bound: ") + text;
            }

            result[c == 1 ? "min" : "max"] = n;
        }

        return result;
    }

    void appendNode(QTreeWidgetItem *parent, const QJsonObject &value)
    {
        auto *item = new QTreeWidgetItem(parent);
        item->setFlags(item->flags() | Qt::ItemIsEditable);
        if (value.contains("operator"))
        {
            item->setText(0, value.value("operator").toString());
            for (const auto &child : value.value("rules").toArray())
            {
                appendNode(item, child.toObject());
            }
        }
        else
        {
            item->setText(0, value.value("index").toString());
            if (value.contains("min"))
            {
                item->setText(1, QString::number(value.value("min").toDouble(), 'g', 17));
            }

            if (value.contains("max"))
            {
                item->setText(2, QString::number(value.value("max").toDouble(), 'g', 17));
            }
        }
    }

    void showDocument(const QJsonObject &document)
    {
        loading_ = true;
        schema_ = document;
        tree_->clear();
        for (const auto &value : document.value("output_limits").toArray())
        {
            const auto rule = value.toObject();
            auto *item = new QTreeWidgetItem(tree_, {rule.value("id").toString()});
            item->setFlags(item->flags() | Qt::ItemIsEditable);
            appendNode(item, rule.value("rule").toObject());
        }

        tree_->expandAll();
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
            if (rule->childCount() != 1 || !rule->text(1).isEmpty() || !rule->text(2).isEmpty())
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
        google::protobuf::Struct parsed;
        auto status = google::protobuf::util::JsonStringToMessage(
            QJsonDocument(doc).toJson().toStdString(), &parsed);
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
        bool ok = DexRobot::PdoOutputLimits::schemaFields(parsed, wire, offset, typed, message) &&
                  compiler.compile(parsed, typed, message);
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
                      std::function<grcm_client_t *()> client, QWidget *parent)
        : QDialog(parent), key_(std::move(key)),
          serviceInventory_(inventory.isEmpty() ? "/etc/dexrobot/devices.ini" : inventory),
          client_(std::move(client)), slave_(slave)
    {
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
        tree_->setHeaderLabels(
            {"Rule name / AND / OR / object index:subindex", "Minimum", "Maximum"});
        tree_->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
        layout->addWidget(tree_);
        connect(tree_, &QTreeWidget::itemChanged, this,
                [this]
                {
                    if (!loading_)
                    {
                        dirty_ = true;
                    }
                });

        connect(tree_->model(), &QAbstractItemModel::rowsInserted, this,
                [this]
                {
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
                tree_->setCurrentItem(item);
            });

        auto addExpression = [this](QString kind)
        {
            auto *parent = tree_->currentItem();
            if (!parent)
            {
                throw QString("Select a named rule or group first.");
            }

            if (parent->parent() && parent->text(0) != "AND" && parent->text(0) != "OR")
            {
                parent = parent->parent();
            }

            if (!parent->parent() && parent->childCount())
            {
                throw QString("A named rule already has an expression root; select a group.");
            }

            if (kind == "predicate")
            {
                const auto fields = schema_.value("pdo")
                                        .toObject()
                                        .value("output")
                                        .toObject()
                                        .value("fields")
                                        .toArray();
                QStringList addresses;
                for (const auto &v : fields)
                {
                    const auto f = v.toObject();
                    addresses << f.value("index").toString() +
                                     QString(":0x%1").arg(f.value("subindex").toInt(), 2, 16,
                                                          QLatin1Char('0'));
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

            auto *item = new QTreeWidgetItem(parent, {kind});
            item->setFlags(item->flags() | Qt::ItemIsEditable);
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
