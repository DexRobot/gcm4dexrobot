/**
 * Copyright (C) 2025 - 2027 DexRobot CO., LTD. China
 * This software is dual-licensed under GPLv3 and a commercial license.
 * See LICENSE.md for full license information. GPL means GPL-3.0-only.
 */
#include <QtWidgets>
#include "SecureRulesDialog.hxx"
#include <cmath>
#include <algorithm>
#include <functional>

namespace
{
QString validate(const QJsonObject &root)
{
    if (root.contains("output_limits"))
    {
        DexRobot::PdoOutputLimits compiler;
        QString error;
        if (!SecureRulesDialog::validateDocument(root, compiler, error))
        {
            return error;
        }
    }

    if (root.value("schema_version").toDouble() != 1 || root.value("byte_order") != "little" ||
        root.value("name").toString().trimmed().isEmpty())
    {
        return "Require schema_version 1, byte_order little, and a nonempty name.";
    }

    const QRegularExpression hex("^0x[0-9a-fA-F]{1,8}$");
    const auto identity = root.value("identity").toObject();
    for (const auto &key : {"vendor_id", "product_id", "revision"})
    {
        if (!hex.match(identity.value(key).toString()).hasMatch())
        {
            return QString("Invalid identity.%1").arg(key);
        }

    }

    const QMap<QString, int> types{{"int8", 8},   {"uint8", 8},   {"int16", 16}, {"uint16", 16},
                                   {"int32", 32}, {"uint32", 32}, {"int64", 64}, {"uint64", 64}};
    auto integer = [](QJsonValue v, int min, int max)
    {
        return v.isDouble() && v.toDouble() >= min && v.toDouble() <= max &&
               std::floor(v.toDouble()) == v.toDouble();
    };

    for (const QString section : {QString("input"), QString("output"), QString("sdo")})
    {
        const bool sdo = section == "sdo";
        const auto block = root.value("pdo").toObject().value(section).toObject();
        const auto value = sdo ? root.value("sdo") : block.value("fields");
        if (!value.isArray())
        {
            return section + ": fields must be an array.";
        }

        QSet<QString> seen;
        int offset = 0;
        for (const auto &v : value.toArray())
        {
            const auto f = v.toObject();
            bool ok = false;
            const auto index = f.value("index").toString();
            const uint number = index.toUInt(&ok, 0);
            if (!hex.match(index).hasMatch() || !ok || number > 65535 ||
                !integer(f.value("subindex"), 0, 255) ||
                !types.contains(f.value("type").toString()) ||
                f.value("bit_length").toDouble(-1) != types.value(f.value("type").toString()) ||
                f.value("field").toString().trimmed().isEmpty() ||
                f.value("meaning").toString().trimmed().isEmpty())
            {
                return section + ": invalid index, subindex, type, width, field or meaning.";
            }

            const QString key =
                QString::number(number) + ":" + QString::number(f.value("subindex").toInt());
            if (seen.contains(key))
            {
                return section + ": duplicate " + key;
            }

            seen.insert(key);
            if (sdo)
            {
                if (!QStringList{"ro", "rw", "wo"}.contains(f.value("access").toString()) ||
                    f.contains("offset_bytes"))
                {
                    return "SDO requires access ro/rw/wo and no offset_bytes.";
                }

            }
            else
            {
                if (!integer(f.value("offset_bytes"), 0, 1048576) ||
                    f.value("offset_bytes").toInt() != offset)
                {
                    return section +
                           ": offsets must be contiguous and ordered. Use Recalculate offsets.";
                }

                offset += f.value("bit_length").toInt() / 8;
            }

            if (f.contains("scale") && !f.value("scale").isDouble())
            {
                return "scale must be numeric.";
            }

            if (f.contains("unit") && !f.value("unit").isString())
            {
                return "unit must be a string.";
            }

            for (const auto &k : {"enum"})
            {
                if (f.contains(k) && !f.value(k).isObject())
                {
                    return "enum must be an object.";
                }

            }

            for (const auto &k : {"bit_fields", "states"})
            {
                if (f.contains(k) && !f.value(k).isArray())
                {
                    return QString(k) + " must be an array.";
                }

            }

            if (f.contains("deprecated") && !f.value("deprecated").isBool())
            {
                return "deprecated must be boolean.";
            }

        }

        if (!sdo && (!integer(block.value("size_bytes"), 0, 1048576) ||
                     block.value("size_bytes").toInt() != offset))
        {
            return section + ": size_bytes does not match fields.";
        }

    }

    return {};
}

class Editor : public QMainWindow
{
    QPlainTextEdit *raw;
    QTableWidget *tables[3]{};
    QJsonObject root;
    QString path;
    bool dirty = false, loading = false, rawPending = false;
    const QStringList columns{"index",      "subindex", "offset_bytes", "field",     "type",
                              "bit_length", "access",   "meaning",      "extra JSON"};
    const QStringList sections{"input", "output", "sdo"};

    QJsonObject collect()
    {
        if (rawPending)
        {
            throw QString("Apply JSON first or refresh to discard pending JSON edits.");
        }

        auto result = root;
        auto pdo = result.value("pdo").toObject();
        for (int n = 0; n < 3; ++n)
        {
            QJsonArray fields;
            for (int row = 0; row < tables[n]->rowCount(); ++row)
            {
                auto text = [&](int col)
                {
                    auto *i = tables[n]->item(row, col);
                    return i ? i->text() : QString();
                };

                QJsonParseError e;
                const auto extra = QJsonDocument::fromJson(text(8).toUtf8(), &e);
                if (e.error != QJsonParseError::NoError || !extra.isObject())
                {
                    throw QString("Row %1: extra JSON must be an object.").arg(row + 1);
                }

                auto f = extra.object();
                for (int c = 0; c < 8; ++c)
                {
                    const auto key = columns[c];
                    if ((n == 2 && c == 2) || (n != 2 && c == 6))
                    {
                        f.remove(key);
                        continue;
                    }

                    if (c == 1 || c == 2 || c == 5)
                    {
                        bool ok;
                        double v = text(c).toDouble(&ok);
                        if (!ok)
                        {
                            throw QString("Invalid number at row %1").arg(row + 1);
                        }

                        f[key] = v;
                    }
                    else
                    {
                        f[key] = text(c);
                    }

                }

                fields.append(f);
            }

            if (n == 2)
            {
                result["sdo"] = fields;
            }
            else
            {
                auto block = pdo.value(sections[n]).toObject();
                block["fields"] = fields;
                pdo[sections[n]] = block;
            }

        }

        result["pdo"] = pdo;
        return result;
    }

    void display(QJsonObject object)
    {
        loading = true;
        root = object;
        for (int n = 0; n < 3; ++n)
        {
            auto fields = n == 2 ? root.value("sdo").toArray()
                                 : root.value("pdo")
                                       .toObject()
                                       .value(sections[n])
                                       .toObject()
                                       .value("fields")
                                       .toArray();
            tables[n]->setRowCount(0);
            for (auto value : fields)
            {
                auto f = value.toObject();
                int row = tables[n]->rowCount();
                tables[n]->insertRow(row);
                for (int c = 0; c < 8; ++c)
                {
                    auto v = f.take(columns[c]);
                    auto *item = new QTableWidgetItem(v.isDouble() ? QString::number(v.toDouble())
                                                                   : v.toString());
                    if ((n == 2 && c == 2) || (n != 2 && c == 6))
                    {
                        item->setFlags(Qt::ItemIsEnabled);
                    }

                    tables[n]->setItem(row, c, item);
                }

                tables[n]->setItem(row, 8,
                                   new QTableWidgetItem(QString::fromUtf8(
                                       QJsonDocument(f).toJson(QJsonDocument::Compact))));
            }

            tables[n]->resizeColumnsToContents();
        }

        raw->setPlainText(QString::fromUtf8(QJsonDocument(root).toJson()));
        loading = false;
        rawPending = false;
    }

    void guard(std::function<void()> fn)
    {
        try
        {
            fn();
        }
        catch (const QString &e)
        {
            QMessageBox::warning(this, "Schema editor", e);
        }

    }

    bool save()
    {
        try
        {
            if (rawPending)
            {
                throw QString(
                    "Apply JSON to tables before saving, or Refresh JSON to discard text edits.");
            }

            auto value = collect();
            auto error = validate(value);
            if (!error.isEmpty())
            {
                throw error;
            }

            QString destination = path;
            if (destination.isEmpty())
            {
                destination =
                    QFileDialog::getSaveFileName(this, "Save schema", {}, "JSON (*.json)");
            }

            if (destination.isEmpty())
            {
                return false;
            }

            QSaveFile file(destination);
            if (!file.open(QIODevice::WriteOnly))
            {
                throw file.errorString();
            }

            const auto bytes = QJsonDocument(value).toJson();
            if (bytes.size() > 4 * 1024 * 1024)
            {
                throw QString("Schema exceeds the console 4 MiB limit.");
            }

            if (file.write(bytes) != bytes.size() || !file.commit())
            {
                throw file.errorString();
            }

            path = destination;
            root = value;
            dirty = false;
            statusBar()->showMessage("Saved " + path);
            return true;
        }
        catch (const QString &e)
        {
            QMessageBox::warning(this, "Cannot save", e);
            return false;
        }

    }

    bool discard()
    {
        if (!dirty)
        {
            return true;
        }

        auto answer =
            QMessageBox::question(this, "Unsaved changes", "Save changes before continuing?",
                                  QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel);
        return answer == QMessageBox::Discard || (answer == QMessageBox::Save && save());
    }

    void closeEvent(QCloseEvent *event) override
    {
        if (discard())
        {
            event->accept();
        }
        else
        {
            event->ignore();
        }

    }

  public:
    Editor()
    {
        setWindowTitle("GCM Schema JSON Editor");
        resize(1200, 800);
        auto *tabs = new QTabWidget(this);
        setCentralWidget(tabs);
        auto *bar = addToolBar("File");
        auto action = [&](QString name, std::function<void()> fn)
        {
            connect(bar->addAction(name), &QAction::triggered, this,
                    [this, fn]
                    {
                        guard(fn);
                    });

        };

        action("Secure Rules",
               [this]
               {
                   auto doc = collect();
                   auto id = doc.value("identity").toObject();
                   bool a = false, b = false, c = false;
                   auto key = DexRobot::PdoOutputLimits::deviceKey(
                       id.value("vendor_id").toString().toUInt(&a, 0),
                       id.value("product_id").toString().toUInt(&b, 0),
                       id.value("revision").toString().toUInt(&c, 0));
                   if (!a || !b || !c)
                   {
                       throw QString("Set a valid device identity first.");
                   }

                   SecureRulesDialog dialog(QString::fromStdString(key), doc,
                                            "/etc/dexrobot/devices.ini", 0, {}, this);
                   dialog.exec();
                   if (!dialog.generatedDocument().isEmpty())
                   {
                       doc["device_key"] = QString::fromStdString(key);
                       doc["output_limits"] = dialog.generatedDocument().value("output_limits");
                       display(doc);
                       dirty = true;
                   }
               });

        action("New",
               [this]
               {
                   if (!discard())
                   {
                       return;
                   }

                   path.clear();
                   display(QJsonObject{
                       {"schema_version", 1},
                       {"name", "New device"},
                       {"byte_order", "little"},
                       {"identity", QJsonObject{{"vendor_id", "0x00000000"},
                                                {"product_id", "0x00000000"},
                                                {"revision", "0x00000000"}}},
                       {"pdo",
                        QJsonObject{
                            {"input", QJsonObject{{"size_bytes", 0}, {"fields", QJsonArray{}}}},
                            {"output", QJsonObject{{"size_bytes", 0}, {"fields", QJsonArray{}}}}}},
                       {"sdo", QJsonArray{}}});
                   dirty = false;
               });

        action("Open",
               [this]
               {
                   if (!discard())
                   {
                       return;
                   }

                   auto name =
                       QFileDialog::getOpenFileName(this, "Open schema", {}, "JSON (*.json)");
                   if (name.isEmpty())
                   {
                       return;
                   }

                   QFile file(name);
                   if (!file.open(QIODevice::ReadOnly))
                   {
                       throw file.errorString();
                   }

                   if (file.size() > 4 * 1024 * 1024)
                   {
                       throw QString("File exceeds 4 MiB.");
                   }

                   QJsonParseError e;
                   auto d = QJsonDocument::fromJson(file.readAll(), &e);
                   if (e.error != QJsonParseError::NoError || !d.isObject())
                   {
                       throw QString("Invalid JSON: ") + e.errorString();
                   }

                   display(d.object());
                   path = name;
                   dirty = false;
                   auto error = validate(root);
                   statusBar()->showMessage(error.isEmpty() ? "Loaded " + name
                                                            : "Loaded for repair: " + error);
               });

        action("Save",
               [this]
               {
                   save();
               });

        action("Save As",
               [this]
               {
                   auto old = path;
                   path.clear();
                   if (!save())
                   {
                       path = old;
                   }

               });

        action("Validate",
               [this]
               {
                   auto error = validate(collect());
                   QMessageBox::information(
                       this, "Validation",
                       error.isEmpty() ? "Valid convention v1 schema. Device identity and active "
                                         "mapping must still be checked in the console."
                                       : error);
               });

        for (int n = 0; n < 3; ++n)
        {
            auto *page = new QWidget;
            auto *layout = new QVBoxLayout(page);
            auto *buttons = new QHBoxLayout;
            layout->addLayout(buttons);
            tables[n] = new QTableWidget(0, 9, page);
            tables[n]->setHorizontalHeaderLabels(columns);
            tables[n]->setSelectionBehavior(QAbstractItemView::SelectRows);
            layout->addWidget(tables[n]);
            tabs->addTab(page, n == 2   ? "SDO"
                               : n == 0 ? "PDO input (TxPDO)"
                                        : "PDO output (RxPDO)");
            auto button = [&](QString label, std::function<void()> fn)
            {
                auto *b = new QPushButton(label, page);
                buttons->addWidget(b);
                connect(b, &QPushButton::clicked, this,
                        [this, fn]
                        {
                            guard(fn);
                        });

            };

            button("Add field",
                   [this, n]
                   {
                       auto value = collect();
                       auto field =
                           QJsonObject{{"index", "0x0000"},    {"subindex", 0},
                                       {"field", "New field"}, {"type", "uint16"},
                                       {"bit_length", 16},     {"meaning", "Describe this field"}};
                       if (n == 2)
                       {
                           field["access"] = "ro";
                           auto list = value.value("sdo").toArray();
                           list.append(field);
                           value["sdo"] = list;
                       }
                       else
                       {
                           auto pdo = value.value("pdo").toObject();
                           auto b = pdo.value(sections[n]).toObject();
                           field["offset_bytes"] = b.value("size_bytes").toInt();
                           auto list = b.value("fields").toArray();
                           list.append(field);
                           b["fields"] = list;
                           b["size_bytes"] = b.value("size_bytes").toInt() + 2;
                           pdo[sections[n]] = b;
                           value["pdo"] = pdo;
                       }

                       display(value);
                       dirty = true;
                   });

            button("Remove selected",
                   [this, n]
                   {
                       auto rows = tables[n]->selectionModel()->selectedRows();
                       std::sort(rows.begin(), rows.end(),
                                 [](auto a, auto b)
                                 {
                                     return a.row() > b.row();
                                 });

                       for (auto row : rows)
                       {
                           tables[n]->removeRow(row.row());
                       }

                       dirty = true;
                   });

            button("Move up",
                   [this, n]
                   {
                       int row = tables[n]->currentRow();
                       if (row <= 0)
                       {
                           return;
                       }

                       for (int c = 0; c < 9; ++c)
                       {
                           auto *a = tables[n]->takeItem(row, c);
                           auto *b = tables[n]->takeItem(row - 1, c);
                           tables[n]->setItem(row, c, b);
                           tables[n]->setItem(row - 1, c, a);
                       }

                       tables[n]->setCurrentCell(row - 1, 0);
                       dirty = true;
                   });

            button("Move down",
                   [this, n]
                   {
                       int row = tables[n]->currentRow();
                       if (row < 0 || row + 1 >= tables[n]->rowCount())
                       {
                           return;
                       }

                       for (int c = 0; c < 9; ++c)
                       {
                           auto *a = tables[n]->takeItem(row, c);
                           auto *b = tables[n]->takeItem(row + 1, c);
                           tables[n]->setItem(row, c, b);
                           tables[n]->setItem(row + 1, c, a);
                       }

                       tables[n]->setCurrentCell(row + 1, 0);
                       dirty = true;
                   });

            if (n < 2)
            {
                button("Recalculate offsets / size",
                       [this, n]
                       {
                           auto value = collect();
                           auto pdo = value.value("pdo").toObject();
                           auto b = pdo.value(sections[n]).toObject();
                           auto fields = b.value("fields").toArray();
                           int offset = 0;
                           for (int i = 0; i < fields.size(); ++i)
                           {
                               auto f = fields[i].toObject();
                               f["offset_bytes"] = offset;
                               offset += f.value("bit_length").toInt() / 8;
                               fields[i] = f;
                           }

                           b["fields"] = fields;
                           b["size_bytes"] = offset;
                           pdo[sections[n]] = b;
                           value["pdo"] = pdo;
                           display(value);
                           dirty = true;
                       });

            }

            connect(tables[n], &QTableWidget::cellChanged, this,
                    [this]
                    {
                        if (!loading)
                        {
                            dirty = true;
                        }

                    });

        }

        auto *page = new QWidget;
        auto *layout = new QVBoxLayout(page);
        layout->addWidget(
            new QLabel("Edit identity, name, sizes and optional metadata here. Apply JSON before "
                       "saving; Refresh replaces unapplied JSON with table data."));
        raw = new QPlainTextEdit;
        layout->addWidget(raw);
        auto *apply = new QPushButton("Apply JSON to tables");
        layout->addWidget(apply);
        connect(apply, &QPushButton::clicked, this,
                [this]
                {
                    guard(
                        [this]
                        {
                            QJsonParseError e;
                            auto d = QJsonDocument::fromJson(raw->toPlainText().toUtf8(), &e);
                            if (e.error != QJsonParseError::NoError || !d.isObject())
                            {
                                throw QString("Invalid JSON: ") + e.errorString();
                            }

                            display(d.object());
                            dirty = true;
                        });

                });

        auto *refresh = new QPushButton("Refresh JSON from tables");
        layout->addWidget(refresh);
        connect(refresh, &QPushButton::clicked, this,
                [this]
                {
                    guard(
                        [this]
                        {
                            rawPending = false;
                            display(collect());
                        });

                });

        tabs->addTab(page, "Identity / complete JSON");
        connect(raw, &QPlainTextEdit::textChanged, this,
                [this]
                {
                    if (!loading)
                    {
                        dirty = true;
                        rawPending = true;
                    }

                });

        bar->actions().first()->trigger();
    }

};

} // namespace

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    if (app.arguments().contains("--validate"))
    {
        for (int i = 2; i < app.arguments().size(); ++i)
        {
            QFile f(app.arguments()[i]);
            if (!f.open(QIODevice::ReadOnly))
            {
                return 2;
            }

            QJsonParseError e;
            auto d = QJsonDocument::fromJson(f.readAll(), &e);
            if (e.error != QJsonParseError::NoError || !d.isObject() ||
                !validate(d.object()).isEmpty())
            {
                return 1;
            }

        }

        return 0;
    }

    Editor editor;
    editor.show();
    if (app.arguments().contains("--smoke-test"))
    {
        QTimer::singleShot(100, &app, &QApplication::quit);
    }

    return app.exec();
}
