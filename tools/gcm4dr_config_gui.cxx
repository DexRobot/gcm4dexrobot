/**
 * Copyright (C) 2025 - 2027 DexRobot CO., LTD. China
 *
 * This software is dual-licensed under GPLv3 and a commercial
 * license. See the file LICENSE.md distributed with this software for
 * full license information.
 *
 * GCM4DR configuration editor.
 *
 * Two tabs:
 *   - gcm4dr.ini: [global], [ipc], [sdo], [esi] as form fields.
 *   - devices.ini: product-wise device groups and their EC-slave inventory.
 *
 * The gcm4dr.ini editor updates known keys in place, preserving the existing
 * comments. The devices.ini editor keeps the file preamble (comments before
 * the first [device...] section) and renders the device sections from the
 * table model.
 **/

#include <QAbstractItemView>
#include <QAction>
#include <QApplication>
#include <QIcon>
#include <QTimer>
#include <QTemporaryDir>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QListWidget>
#include <QListWidgetItem>
#include <QMainWindow>
#include <QMap>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScrollArea>
#include <QSet>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QSplitter>
#include <QStatusBar>
#include <QStringList>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QVBoxLayout>
#include <QWidget>
#include "SystemPage.hxx"

#include <array>
#include <algorithm>

namespace
{
#ifdef _WIN32
constexpr const char *defaultGcmPath = "config/gcm4dr.windows.ini";
constexpr const char *defaultDevicesPath = "config/devices.ini";
constexpr const char *defaultEsiPath = "config/esi";
#else
constexpr const char *defaultGcmPath = "/etc/dexrobot/gcm4dr.ini";
constexpr const char *defaultDevicesPath = "/etc/dexrobot/devices.ini";
constexpr const char *defaultEsiPath = "/etc/dexrobot/esi";
#endif

QString hex32(const quint32 value)
{
    return QString::asprintf("0x%08X", value);
}

bool parseUInt(const QString &text, quint32 &value)
{
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty())
    {
        return false;
    }

    bool ok = false;
    value = trimmed.toUInt(&ok, 0);
    return ok;
}

bool parseBool(const QString &text, bool &value)
{
    const QString trimmed = text.trimmed().toLower();
    if (trimmed == "1" || trimmed == "true" || trimmed == "yes" || trimmed == "on")
    {
        value = true;
        return true;
    }

    if (trimmed == "0" || trimmed == "false" || trimmed == "no" || trimmed == "off")
    {
        value = false;
        return true;
    }

    return false;
}

QString boolText(const bool value)
{
    return value ? "true" : "false";
}

// ---------------------------------------------------------------------------
// Line-preserving INI editor for gcm4dr.ini.
// ---------------------------------------------------------------------------
class IniDocument
{
  public:
    bool load(const QString &path, QString &error)
    {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
        {
            error = QString("cannot open %1: %2").arg(path, file.errorString());
            return false;
        }

        QString text = QString::fromUtf8(file.readAll());
        text.replace("\r\n", "\n");
        text.replace('\r', '\n');
        lines_ = text.split('\n');
        return true;
    }

    bool save(const QString &path, QString &error) const
    {
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Text))
        {
            error = QString("cannot open %1: %2").arg(path, file.errorString());
            return false;
        }

        QString text = lines_.join('\n');
        if (!text.endsWith('\n'))
        {
            text += '\n';
        }

        if (file.write(text.toUtf8()) < 0)
        {
            error = QString("cannot write %1: %2").arg(path, file.errorString());
            return false;
        }

        if (!file.commit())
        {
            error = QString("cannot commit %1: %2").arg(path, file.errorString());
            return false;
        }

        return true;
    }

    QString value(const QString &section, const QString &key, const QString &fallback = {}) const
    {
        int start = 0;
        int end = 0;
        if (!sectionRange(section, start, end))
        {
            return fallback;
        }

        for (int i = start + 1; i < end; ++i)
        {
            QString keyPart;
            QString valuePart;
            if (!splitKeyValue(lines_[i], keyPart, valuePart))
            {
                continue;
            }

            if (keyPart == key)
            {
                return valuePart;
            }

        }

        return fallback;
    }

    void setFirstValue(const QString &section, const QString &key, const QString &value)
    {
        setValue(section, key, value);
        int start = 0, end = 0;
        if (!sectionRange(section, start, end))
        {
            return;
        }

        for (int i = end - 1; i > start; --i)
        {
            QString existingKey, existingValue;
            if (splitKeyValue(lines_[i], existingKey, existingValue) && existingKey == key)
            {
                lines_.removeAt(i);
            }

        }

        lines_.insert(start + 1, key + " = " + value);
    }

    void setValue(const QString &section, const QString &key, const QString &value)
    {
        int start = 0;
        int end = 0;
        if (!sectionRange(section, start, end))
        {
            if (!lines_.isEmpty() && !lines_.last().trimmed().isEmpty())
            {
                lines_.append(QString());
            }

            lines_.append(QString("[%1]").arg(section));
            lines_.append(QString("%1 = %2").arg(key, value));
            return;
        }

        for (int i = start + 1; i < end; ++i)
        {
            QString keyPart;
            QString valuePart;
            if (!splitKeyValue(lines_[i], keyPart, valuePart))
            {
                continue;
            }

            if (keyPart != key)
            {
                continue;
            }

            QString suffix;
            const int hash = lines_[i].indexOf('#');
            const int semi = lines_[i].indexOf(';');
            int comment = -1;
            if (hash >= 0 && semi >= 0)
            {
                comment = std::min(hash, semi);
            }
            else
            {
                comment = std::max(hash, semi);
            }

            if (comment > lines_[i].indexOf('='))
            {
                suffix = " " + lines_[i].mid(comment);
            }

            lines_[i] = QString("%1 = %2%3").arg(key, value, suffix);
            return;
        }

        int pos = end;
        while (pos > start + 1 && lines_[pos - 1].trimmed().isEmpty())
        {
            --pos;
        }

        lines_.insert(pos, QString("%1 = %2").arg(key, value));
    }

  private:
    static bool splitKeyValue(const QString &line, QString &key, QString &value)
    {
        const QString trimmed = line.trimmed();
        if (trimmed.isEmpty() || trimmed.startsWith('#') || trimmed.startsWith(';') ||
            trimmed.startsWith('['))
        {
            return false;
        }

        const int equals = trimmed.indexOf('=');
        if (equals <= 0)
        {
            return false;
        }

        key = trimmed.left(equals).trimmed();
        value = trimmed.mid(equals + 1).trimmed();

        // Strip an inline comment introduced by whitespace, so numeric/value
        // getters do not see "# ...".
        for (int i = 0; i < value.size(); ++i)
        {
            if ((value[i] == '#' || value[i] == ';') && (i == 0 || value[i - 1].isSpace()))
            {
                value = value.left(i).trimmed();
                break;
            }

        }

        return !key.isEmpty();
    }

    bool sectionRange(const QString &section, int &start, int &end) const
    {
        const QString wanted = section.trimmed();
        start = -1;

        for (int i = 0; i < lines_.size(); ++i)
        {
            const QString trimmed = lines_[i].trimmed();
            if (!trimmed.startsWith('['))
            {
                continue;
            }

            const int close = trimmed.indexOf(']');
            if (close < 0)
            {
                continue;
            }

            if (start < 0 && trimmed.mid(1, close - 1).trimmed() == wanted)
            {
                start = i;
            }
            else if (start >= 0)
            {
                end = i;
                return true;
            }

        }

        if (start < 0)
        {
            return false;
        }

        end = lines_.size();
        return true;
    }

    QStringList lines_;
};

// ---------------------------------------------------------------------------
// devices.ini model
// ---------------------------------------------------------------------------
struct SlaveSpec
{
    QString vendor;
    QString product;
    QString revision;
    QString count;
    QString name;
};

struct DeviceGroup
{
    QString section; // suffix of [device-<section>]; empty = [device]
    QString name;
    bool enabled = true;
    bool strictComplete = false;
    QList<SlaveSpec> slaves;
    QStringList extraLines;
};

struct DeviceModel
{
    QString preamble;
    QList<DeviceGroup> groups;
};

QString defaultDevicePreamble()
{
    return QStringLiteral("# Expected EtherCAT slave inventory for GCM4DexRobot.\n"
                          "# Each [device-<name>] section declares one product-wise device.\n"
                          "#   enable = true|false\n"
                          "#   strict_complete = true|false\n"
                          "#   slaveN = vendor|product|revision|count|SII-name\n");
}

bool parseDevices(const QString &text, DeviceModel &model, QStringList &errors)
{
    model = DeviceModel{};

    QString normalized = text;
    normalized.replace("\r\n", "\n");
    normalized.replace('\r', '\n');
    const QStringList lines = normalized.split('\n');

    int firstGroup = -1;
    for (int i = 0; i < lines.size(); ++i)
    {
        const QString trimmed = lines[i].trimmed();
        if (trimmed.startsWith("[device", Qt::CaseInsensitive))
        {
            firstGroup = i;
            break;
        }

    }

    if (firstGroup < 0)
    {
        model.preamble = normalized.trimmed();
        return true;
    }

    model.preamble = lines.mid(0, firstGroup).join('\n').trimmed();

    DeviceGroup *current = nullptr;

    for (int i = firstGroup; i < lines.size(); ++i)
    {
        const QString trimmed = lines[i].trimmed();
        if (trimmed.isEmpty() || trimmed.startsWith('#') || trimmed.startsWith(';'))
        {
            continue;
        }

        if (trimmed.startsWith('['))
        {
            const int close = trimmed.indexOf(']');
            if (close < 0)
            {
                errors.append(QString("line %1: malformed section header").arg(i + 1));
                current = nullptr;
                continue;
            }

            const QString sectionName = trimmed.mid(1, close - 1).trimmed();

            if (sectionName.compare("device", Qt::CaseInsensitive) == 0)
            {
                DeviceGroup group;
                group.section.clear();
                group.name = "device";
                model.groups.append(group);
                current = &model.groups.last();
            }
            else if (sectionName.startsWith("device-", Qt::CaseInsensitive))
            {
                DeviceGroup group;
                group.section = sectionName.mid(7).trimmed();
                group.name = group.section;
                model.groups.append(group);
                current = &model.groups.last();
            }
            else
            {
                errors.append(
                    QString("line %1: unsupported section [%2]").arg(i + 1).arg(sectionName));
                current = nullptr;
            }

            continue;
        }

        if (current == nullptr)
        {
            continue;
        }

        const int equals = trimmed.indexOf('=');
        if (equals <= 0)
        {
            continue;
        }

        const QString key = trimmed.left(equals).trimmed();
        const QString value = trimmed.mid(equals + 1).trimmed();

        if (key.compare("name", Qt::CaseInsensitive) == 0)
        {
            current->name = value;
            continue;
        }

        if (key.compare("enable", Qt::CaseInsensitive) == 0)
        {
            if (!parseBool(value, current->enabled))
            {
                errors.append(QString("line %1: invalid enable value '%2'").arg(i + 1).arg(value));
            }

            continue;
        }

        if (key.compare("strict_complete", Qt::CaseInsensitive) == 0)
        {
            if (!parseBool(value, current->strictComplete))
            {
                errors.append(
                    QString("line %1: invalid strict_complete value '%2'").arg(i + 1).arg(value));
            }

            continue;
        }

        if (key.startsWith("slave", Qt::CaseInsensitive))
        {
            const QStringList parts = value.split('|', Qt::KeepEmptyParts);
            if (parts.size() < 4)
            {
                errors.append(QString("line %1: slave entry needs at least "
                                      "vendor|product|revision|count")
                                  .arg(i + 1));
                continue;
            }

            SlaveSpec slave;
            slave.vendor = parts[0].trimmed();
            slave.product = parts[1].trimmed();
            slave.revision = parts[2].trimmed();
            slave.count = parts[3].trimmed();
            slave.name = parts.mid(4).join('|').trimmed();
            current->slaves.append(slave);
            continue;
        }

        current->extraLines.append(QString("%1 = %2").arg(key, value));
    }

    return true;
}

QString renderDevices(const DeviceModel &model)
{
    QString out = model.preamble.trimmed();
    if (out.isEmpty())
    {
        out = defaultDevicePreamble().trimmed();
    }

    out += "\n\n";

    for (const DeviceGroup &group : model.groups)
    {
        if (group.section.isEmpty())
        {
            out += "[device]\n";
        }
        else
        {
            out += QString("[device-%1]\n").arg(group.section);
        }

        out += QString("name = %1\n").arg(group.name.isEmpty() ? group.section : group.name);
        out += QString("enable = %1\n").arg(boolText(group.enabled));
        out += QString("strict_complete = %1\n").arg(boolText(group.strictComplete));

        for (const QString &extra : group.extraLines)
        {
            out += extra + "\n";
        }

        for (int i = 0; i < group.slaves.size(); ++i)
        {
            const SlaveSpec &slave = group.slaves[i];
            quint32 vendor = 0;
            quint32 product = 0;
            quint32 revision = 0;
            quint32 count = 1;
            parseUInt(slave.vendor, vendor);
            parseUInt(slave.product, product);
            parseUInt(slave.revision, revision);
            parseUInt(slave.count, count);

            out += QString("slave%1 = %2|%3|%4|%5|%6\n")
                       .arg(i)
                       .arg(hex32(vendor), hex32(product), hex32(revision))
                       .arg(count)
                       .arg(slave.name);
        }

        out += "\n";
    }

    return out;
}

QStringList validateDevices(const DeviceModel &model)
{
    QStringList errors;

    bool anyEnabled = false;
    QSet<QString> sections;

    for (int gi = 0; gi < model.groups.size(); ++gi)
    {
        const DeviceGroup &group = model.groups[gi];
        const QString label = QString("group %1").arg(gi + 1);

        if (group.section.contains('[') || group.section.contains(']') ||
            group.section.contains('\n'))
        {
            errors.append(label + ": section name contains invalid characters");
        }

        const QString sectionKey =
            group.section.isEmpty() ? QStringLiteral("<legacy>") : group.section;
        if (sections.contains(sectionKey))
        {
            errors.append(label + ": duplicate section '" + group.section + "'");
        }

        sections.insert(sectionKey);

        if (group.name.isEmpty())
        {
            errors.append(label + ": name is empty");
        }

        if (group.enabled)
        {
            anyEnabled = true;
        }

        if (group.enabled && group.slaves.isEmpty())
        {
            errors.append(label + ": enabled group has no slave entries");
        }

        quint32 total = 0;
        for (int si = 0; si < group.slaves.size(); ++si)
        {
            const SlaveSpec &slave = group.slaves[si];
            const QString slaveLabel = QString("%1 slave%2").arg(label).arg(si);

            quint32 vendor = 0;
            quint32 product = 0;
            quint32 revision = 0;
            quint32 count = 0;

            if (!parseUInt(slave.vendor, vendor))
            {
                errors.append(slaveLabel + ": invalid vendor");
            }

            if (!parseUInt(slave.product, product))
            {
                errors.append(slaveLabel + ": invalid product");
            }

            if (!parseUInt(slave.revision, revision))
            {
                errors.append(slaveLabel + ": invalid revision");
            }

            if (!parseUInt(slave.count, count) || count == 0 || count > 16)
            {
                errors.append(slaveLabel + ": count must be 1..16");
            }

            if (slave.name.contains('|'))
            {
                errors.append(slaveLabel + ": SII name may not contain '|'");
            }

            total += count;
        }

        if (total > 16)
        {
            errors.append(label + QString(": %1 EC slaves declared; the "
                                          "server supports at most 16 per group")
                                      .arg(total));
        }

    }

    if (!anyEnabled)
    {
        errors.append("no enabled device group");
    }

    return errors;
}

// ---------------------------------------------------------------------------
// Window
// ---------------------------------------------------------------------------
class ConfigWindow final : public QMainWindow
{
  public:
    ConfigWindow()
    {
        setWindowTitle("GCM4DR Configuration Editor");
        resize(1180, 820);

        buildMenus();
        setCentralWidget(buildTabs());
        statusBar()->showMessage("Ready");

        loadDefaults();
        savedGcmState_ = gcmState();
        QTimer::singleShot(0, systemPage_,
                           [this]
                           {
                               systemPage_->initialize();
                           });

    }

    ~ConfigWindow() override
    {
        systemPage_->shutdown();
    }

  protected:
    void closeEvent(QCloseEvent *event) override
    {
        if (gcmState() != savedGcmState_)
        {
            const auto answer = QMessageBox::warning(
                this, "Unsaved GCM configuration",
                "The GCM configuration has unsaved changes. Save before exiting?",
                QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel, QMessageBox::Save);
            if (answer == QMessageBox::Cancel)
            {
                event->ignore();
                return;
            }

            if (answer == QMessageBox::Save)
            {
                saveGcm();
                if (gcmState() != savedGcmState_)
                {
                    event->ignore();
                    return;
                }

            }

        }

        systemPage_->shutdown();
        event->accept();
    }

  private:
    QTabWidget *buildTabs()
    {
        auto *tabs = new QTabWidget(this);
        tabs_ = tabs;
        systemPage_ = new SystemPage(this);
        systemPage_->saveInterfaces = [this](const QStringList &values)
        {
            if (gcmPath_.isEmpty())
            {
                QMessageBox::warning(this, "No configuration file",
                                     "Open gcm4dr.ini before saving interfaces.");
                return false;
            }

            IniDocument document;
            QString error;
            if (!document.load(gcmPath_, error))
            {
                QMessageBox::warning(this, "Cannot load configuration", error);
                return false;
            }

            document.setFirstValue("global", "interfaces", values.join(", "));
            if (!document.save(gcmPath_, error))
            {
                QMessageBox::warning(this, "Cannot save interfaces", error);
                return false;
            }

            gcmDoc_.setFirstValue("global", "interfaces", values.join(", "));
            interfacesDisplay_->setText(values.join(", "));
            return true;
        };

        tabs->addTab(systemPage_, "System");
#ifdef _WIN32
        tabs->addTab(buildGcmTab(), "gcm4dr.windows.ini");
#else
        tabs->addTab(buildGcmTab(), "gcm4dr.ini");
#endif
        tabs->addTab(buildDevicesTab(), "devices.ini");
        return tabs;
    }

    void buildMenus()
    {
        QMenu *file = menuBar()->addMenu("&File");

        QAction *openGcm = file->addAction("Open gcm4dr.ini...");
        connect(openGcm, &QAction::triggered, this,
                [this]
                {
                    browseGcm();
                });

        QAction *saveGcmAction = file->addAction("Save gcm4dr.ini");
        connect(saveGcmAction, &QAction::triggered, this,
                [this]
                {
                    saveGcm();
                });

        QAction *saveGcmAsAction = file->addAction("Save gcm4dr.ini as...");
        connect(saveGcmAsAction, &QAction::triggered, this,
                [this]
                {
                    saveGcmAs();
                });

        file->addSeparator();

        QAction *openDevices = file->addAction("Open devices.ini...");
        connect(openDevices, &QAction::triggered, this,
                [this]
                {
                    browseDevices();
                });

        QAction *saveDevicesAction = file->addAction("Save devices.ini");
        connect(saveDevicesAction, &QAction::triggered, this,
                [this]
                {
                    saveDevices();
                });

        QAction *saveDevicesAsAction = file->addAction("Save devices.ini as...");
        connect(saveDevicesAsAction, &QAction::triggered, this,
                [this]
                {
                    saveDevicesAs();
                });

        file->addSeparator();
        QAction *quit = file->addAction("Quit");
        connect(quit, &QAction::triggered, this, &QWidget::close);

        QMenu *help = menuBar()->addMenu("&Help");
        QAction *about = help->addAction("About");
        connect(about, &QAction::triggered, this,
                [this]
                {
                    QMessageBox::about(
                        this, "GCM4DR Configuration Editor",
                        "Edit the master configuration and device inventory files.\n\n"
                        "The gcm4dr.ini editor preserves existing comments. "
                        "The devices.ini editor rewrites [device-*] sections from "
                        "the table model.");
                });

    }

    // ---- gcm4dr.ini tab --------------------------------------------------
    QWidget *buildGcmTab()
    {
        auto *page = new QWidget(this);
        auto *layout = new QVBoxLayout(page);

        auto *pathRow = new QHBoxLayout();
        pathRow->addWidget(new QLabel("File:", page));
        gcmPathLabel_ = new QLineEdit(page);
        gcmPathLabel_->setReadOnly(true);
        pathRow->addWidget(gcmPathLabel_, 1);

        auto *open = new QPushButton("Open...", page);
        auto *save = new QPushButton("Save", page);
        auto *saveAs = new QPushButton("Save As...", page);
        auto *reload = new QPushButton("Reload", page);
        pathRow->addWidget(open);
        pathRow->addWidget(save);
        pathRow->addWidget(saveAs);
        pathRow->addWidget(reload);
        layout->addLayout(pathRow);

        connect(open, &QPushButton::clicked, this,
                [this]
                {
                    browseGcm();
                });

        connect(save, &QPushButton::clicked, this,
                [this]
                {
                    saveGcm();
                });

        connect(saveAs, &QPushButton::clicked, this,
                [this]
                {
                    saveGcmAs();
                });

        connect(reload, &QPushButton::clicked, this,
                [this]
                {
                    if (!gcmPath_.isEmpty())
                    {
                        loadGcm(gcmPath_);
                    }

                });

        auto *scroll = new QScrollArea(page);
        scroll->setWidgetResizable(true);
        auto *content = new QWidget(scroll);
        auto *contentLayout = new QVBoxLayout(content);

        auto *global = new QGroupBox("[global]", content);
        auto *globalForm = new QFormLayout(global);
        interfacesDisplay_ = new QLineEdit(global);
        interfacesDisplay_->setObjectName("globalInterfaces");
        interfacesDisplay_->setReadOnly(true);
        interfacesDisplay_->setPlaceholderText("Select and save interfaces on the System tab");
        globalForm->addRow("interfaces", interfacesDisplay_);
        strictMode_ = new QComboBox(global);
        strictMode_->addItem("0 - non-strict / name mapping", 0);
        strictMode_->addItem("1 - strict identity (default)", 1);
        globalForm->addRow("strict_slave_mode", strictMode_);

        auto *deviceRow = new QHBoxLayout();
        deviceConfig_ = new QLineEdit(global);
        auto *deviceBrowse = new QPushButton("Browse...", global);
        deviceRow->addWidget(deviceConfig_, 1);
        deviceRow->addWidget(deviceBrowse);
        auto *deviceEdit = new QPushButton("Edit", global);
        deviceEdit->setToolTip("Open device_config in the devices.ini editor");
        deviceRow->addWidget(deviceEdit);
        connect(deviceEdit, &QPushButton::clicked, this,
                [this]
                {
                    QString path = deviceConfig_->text().trimmed();
                    if (path.isEmpty())
                    {
                        QMessageBox::warning(this, "No inventory selected",
                                             "Select device_config first.");
                        return;
                    }

                    if (QFileInfo(path).isRelative() && !QFileInfo::exists(path))
                    {
                        const QDir directory = QFileInfo(gcmPath_).absoluteDir();
                        auto candidate = directory.filePath(path);
                        if (!QFileInfo::exists(candidate) && QFileInfo(path).path() == "config")
                        {
                            candidate = directory.filePath(QFileInfo(path).fileName());
                        }

                        path = candidate;
                    }

                    path = QFileInfo(path).absoluteFilePath();
                    if (path != QFileInfo(devicesPath_).absoluteFilePath() ||
                        devicesPath_.isEmpty())
                    {
                        if (QMessageBox::question(this, "Open device inventory",
                                                  "Load the selected inventory? Unsaved edits in "
                                                  "devices.ini will be replaced.",
                                                  QMessageBox::Yes | QMessageBox::No) !=
                            QMessageBox::Yes)
                        {
                            return;
                        }

                        loadDevices(path);
                        if (QFileInfo(devicesPath_).absoluteFilePath() != path)
                        {
                            return;
                        }

                    }

                    tabs_->setCurrentIndex(2);
                });

        globalForm->addRow("device_config", deviceRow);
        connect(deviceBrowse, &QPushButton::clicked, this,
                [this]
                {
                    const QString file = QFileDialog::getOpenFileName(
                        this, "Select devices.ini", deviceConfig_->text(),
                        "INI files (*.ini);;All files (*)");
                    if (!file.isEmpty())
                    {
                        deviceConfig_->setText(file);
                    }

                });

        contentLayout->addWidget(global);

        auto *ipc = new QGroupBox("[ipc]", content);
        auto *ipcForm = new QFormLayout(ipc);
        addSpinRow(ipcForm, ipcSpins_, "pdo_queue_depth", 1, 10000000, 30000);
        addSpinRow(ipcForm, ipcSpins_, "pdo_output_queue_depth", 1, 10000000, 1000);
        addSpinRow(ipcForm, ipcSpins_, "sdo_queue_depth", 1, 10000000, 10000);
        addSpinRow(ipcForm, ipcSpins_, "sdo_response_queue_depth", 1, 10000000, 10000);
        addSpinRow(ipcForm, ipcSpins_, "max_slaves", 1, 16, 16);
        addSpinRow(ipcForm, ipcSpins_, "pdo_input_bytes", 1, 1024, 1024);
        addSpinRow(ipcForm, ipcSpins_, "pdo_output_bytes", 1, 512, 512);
        addSpinRow(ipcForm, ipcSpins_, "sdo_data_bytes", 1, 256, 256);
        addSpinRow(ipcForm, ipcSpins_, "pdo_layout_version", 0, 1000000, 1);
        addSpinRow(ipcForm, ipcSpins_, "sdo_layout_version", 0, 1000000, 1);
        addSpinRow(ipcForm, ipcSpins_, "slave_group_edition", 0, 1000000, 0);
        contentLayout->addWidget(ipc);

        auto *sdo = new QGroupBox("[sdo]", content);
        auto *sdoForm = new QFormLayout(sdo);
        cyclicMailbox_ = new QComboBox(sdo);
        cyclicMailbox_->addItem("0 - blocking fallback", 0);
        cyclicMailbox_->addItem("1 - PDO-driven cyclic mailbox (recommended)", 1);
        sdoForm->addRow("cyclic_mailbox", cyclicMailbox_);
        addSpinRow(sdoForm, sdoSpins_, "mailbox_ops_per_cycle", 1, 8, 1);
        addSpinRow(sdoForm, sdoSpins_, "mailbox_guard_us", 0, 5000, 200);
        addSpinRow(sdoForm, sdoSpins_, "cyclic_timeout_us", 1000, 1000000, 20000);
        addSpinRow(sdoForm, sdoSpins_, "blocking_timeout_us", 100, 100000, 1200);
        contentLayout->addWidget(sdo);

        auto *esi = new QGroupBox("[esi] (reserved, currently ignored)", content);
        auto *esiForm = new QFormLayout(esi);
        auto *esiRow = new QHBoxLayout();
        esiPath_ = new QLineEdit(esi);
        auto *esiBrowse = new QPushButton("Browse...", esi);
        esiRow->addWidget(esiPath_, 1);
        esiRow->addWidget(esiBrowse);
        esiForm->addRow("path", esiRow);
        esiRequired_ = new QComboBox(esi);
        esiRequired_->addItem("0 - not required", 0);
        esiRequired_->addItem("1 - required", 1);
        esiForm->addRow("required", esiRequired_);
        contentLayout->addWidget(esi);
        connect(esiBrowse, &QPushButton::clicked, this,
                [this]
                {
                    const QString dir = QFileDialog::getExistingDirectory(
                        this, "Select ESI directory", esiPath_->text());
                    if (!dir.isEmpty())
                    {
                        esiPath_->setText(dir);
                    }

                });

        contentLayout->addStretch(1);
        scroll->setWidget(content);
        layout->addWidget(scroll, 1);
        return page;
    }

    void addSpinRow(QFormLayout *form, QMap<QString, QSpinBox *> &map, const QString &key,
                    const int min, const int max, const int value)
    {
        auto *spin = new QSpinBox(form->parentWidget());
        spin->setRange(min, max);
        spin->setValue(value);
        form->addRow(key, spin);
        map.insert(key, spin);
    }

    void loadGcm(const QString &path)
    {
        QString error;
        IniDocument doc;
        if (!doc.load(path, error))
        {
            QMessageBox::critical(this, "Open failed", error);
            return;
        }

        gcmDoc_ = doc;
        gcmPath_ = path;
        systemPage_->setSavedInterfaces(doc.value("global", "interfaces"));
        interfacesDisplay_->setText(doc.value("global", "interfaces"));
        gcmPathLabel_->setText(path);

        strictMode_->setCurrentIndex(
            doc.value("global", "strict_slave_mode", "1").toInt() == 0 ? 0 : 1);
        deviceConfig_->setText(doc.value("global", "device_config", defaultDevicesPath));

        for (auto it = ipcSpins_.begin(); it != ipcSpins_.end(); ++it)
        {
            bool ok = false;
            const int value = doc.value("ipc", it.key()).toInt(&ok);
            if (ok)
            {
                it.value()->setValue(value);
            }

        }

        cyclicMailbox_->setCurrentIndex(doc.value("sdo", "cyclic_mailbox", "1").toInt() == 0 ? 0
                                                                                             : 1);
        for (auto it = sdoSpins_.begin(); it != sdoSpins_.end(); ++it)
        {
            bool ok = false;
            const int value = doc.value("sdo", it.key()).toInt(&ok);
            if (ok)
            {
                it.value()->setValue(value);
            }

        }

        esiPath_->setText(doc.value("esi", "path", defaultEsiPath));
        esiRequired_->setCurrentIndex(doc.value("esi", "required", "0").toInt() == 0 ? 0 : 1);

        savedGcmState_ = gcmState();
        statusBar()->showMessage("Loaded " + path, 4000);
    }

    void saveGcm()
    {
        if (gcmPath_.isEmpty())
        {
            saveGcmAs();
            return;
        }

        storeGcm(gcmPath_);
    }

    void saveGcmAs()
    {
        const QString path = QFileDialog::getSaveFileName(
            this, "Save gcm4dr.ini", gcmPath_.isEmpty() ? defaultGcmPath : gcmPath_,
            "INI files (*.ini);;All files (*)");
        if (!path.isEmpty())
        {
            storeGcm(path);
        }

    }

    QStringList gcmState() const
    {
        QStringList state{deviceConfig_->text(), QString::number(strictMode_->currentIndex()),
                          QString::number(cyclicMailbox_->currentIndex()), esiPath_->text(),
                          QString::number(esiRequired_->currentIndex())};
        for (auto *spin : ipcSpins_)
        {
            state << QString::number(spin->value());
        }

        for (auto *spin : sdoSpins_)
        {
            state << QString::number(spin->value());
        }

        return state;
    }

    void storeGcm(const QString &path)
    {
        IniDocument doc = gcmDoc_;
        doc.setValue("global", "strict_slave_mode",
                     strictMode_->currentData().toInt() == 0 ? "0" : "1");
        doc.setValue("global", "device_config", deviceConfig_->text());

        for (auto it = ipcSpins_.begin(); it != ipcSpins_.end(); ++it)
        {
            doc.setValue("ipc", it.key(), QString::number(it.value()->value()));
        }

        doc.setValue("sdo", "cyclic_mailbox",
                     cyclicMailbox_->currentData().toInt() == 0 ? "0" : "1");
        for (auto it = sdoSpins_.begin(); it != sdoSpins_.end(); ++it)
        {
            doc.setValue("sdo", it.key(), QString::number(it.value()->value()));
        }

        doc.setValue("esi", "path", esiPath_->text());
        doc.setValue("esi", "required", esiRequired_->currentData().toInt() == 0 ? "0" : "1");

        if (deviceConfig_->text().trimmed().isEmpty())
        {
            QMessageBox::warning(this, "Invalid configuration", "device_config must not be empty.");
            return;
        }

        QString error;
        if (!doc.save(path, error))
        {
            QMessageBox::critical(this, "Save failed", error);
            return;
        }

        gcmDoc_ = doc;
        gcmPath_ = path;
        gcmPathLabel_->setText(path);
        savedGcmState_ = gcmState();
        statusBar()->showMessage("Saved " + path, 4000);
    }

    void browseGcm()
    {
        const QString path = QFileDialog::getOpenFileName(
            this, "Open gcm4dr.ini", gcmPath_.isEmpty() ? defaultGcmPath : gcmPath_,
            "INI files (*.ini);;All files (*)");
        if (!path.isEmpty())
        {
            loadGcm(path);
        }

    }

    // ---- devices.ini tab -------------------------------------------------
    QWidget *buildDevicesTab()
    {
        auto *page = new QWidget(this);
        auto *layout = new QVBoxLayout(page);

        auto *pathRow = new QHBoxLayout();
        pathRow->addWidget(new QLabel("File:", page));
        devicesPathLabel_ = new QLineEdit(page);
        devicesPathLabel_->setReadOnly(true);
        pathRow->addWidget(devicesPathLabel_, 1);
        auto *apply = new QPushButton("Apply to GCM", page);
        apply->setToolTip(
            "Copy this inventory path to device_config; save the GCM configuration to persist it");
        pathRow->addWidget(apply);
        connect(apply, &QPushButton::clicked, this,
                [this]
                {
                    if (devicesPath_.isEmpty())
                    {
                        QMessageBox::warning(this, "No inventory loaded",
                                             "Open or save a devices.ini file first.");
                        return;
                    }

                    deviceConfig_->setText(QFileInfo(devicesPath_).absoluteFilePath());
                    tabs_->setCurrentIndex(1);
                    statusBar()->showMessage("Inventory path applied to device_config. Save the "
                                             "GCM configuration to persist it.",
                                             6000);
                });

        auto *open = new QPushButton("Open...", page);
        auto *save = new QPushButton("Save", page);
        auto *saveAs = new QPushButton("Save As...", page);
        auto *reload = new QPushButton("Reload", page);
        pathRow->addWidget(open);
        pathRow->addWidget(save);
        pathRow->addWidget(saveAs);
        pathRow->addWidget(reload);
        layout->addLayout(pathRow);

        connect(open, &QPushButton::clicked, this,
                [this]
                {
                    browseDevices();
                });

        connect(save, &QPushButton::clicked, this,
                [this]
                {
                    saveDevices();
                });

        connect(saveAs, &QPushButton::clicked, this,
                [this]
                {
                    saveDevicesAs();
                });

        connect(reload, &QPushButton::clicked, this,
                [this]
                {
                    if (!devicesPath_.isEmpty())
                    {
                        loadDevices(devicesPath_);
                    }

                });

        auto *splitter = new QSplitter(page);

        auto *left = new QWidget(splitter);
        auto *leftLayout = new QVBoxLayout(left);
        leftLayout->addWidget(new QLabel("Device groups", left));
        groupList_ = new QListWidget(left);
        leftLayout->addWidget(groupList_, 1);

        auto *groupButtons = new QHBoxLayout();
        auto *addGroupButton = new QPushButton("Add", left);
        auto *dupGroup = new QPushButton("Duplicate", left);
        auto *delGroup = new QPushButton("Remove", left);
        groupButtons->addWidget(addGroupButton);
        groupButtons->addWidget(dupGroup);
        groupButtons->addWidget(delGroup);
        leftLayout->addLayout(groupButtons);

        auto *right = new QWidget(splitter);
        auto *rightLayout = new QVBoxLayout(right);

        auto *groupBox = new QGroupBox("Selected group", right);
        auto *groupForm = new QFormLayout(groupBox);
        groupName_ = new QLineEdit(groupBox);
        groupEnabled_ = new QCheckBox("enable", groupBox);
        groupStrict_ = new QCheckBox("strict_complete", groupBox);
        groupForm->addRow("name", groupName_);
        groupForm->addRow(QString(), groupEnabled_);
        groupForm->addRow(QString(), groupStrict_);
        rightLayout->addWidget(groupBox);

        rightLayout->addWidget(new QLabel("EC slaves", right));
        slaveTable_ = new QTableWidget(0, 5, right);
        slaveTable_->setHorizontalHeaderLabels(QStringList() << "Vendor"
                                                             << "Product"
                                                             << "Revision"
                                                             << "Count"
                                                             << "SII name");
        slaveTable_->horizontalHeader()->setStretchLastSection(true);
        slaveTable_->verticalHeader()->setVisible(false);
        slaveTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
        rightLayout->addWidget(slaveTable_, 1);

        auto *slaveButtons = new QHBoxLayout();
        auto *addSlave = new QPushButton("Add slave", right);
        auto *delSlave = new QPushButton("Remove slave", right);
        slaveButtons->addWidget(addSlave);
        slaveButtons->addWidget(delSlave);
        slaveButtons->addStretch(1);
        rightLayout->addLayout(slaveButtons);

        splitter->addWidget(left);
        splitter->addWidget(right);
        splitter->setStretchFactor(0, 0);
        splitter->setStretchFactor(1, 1);
        layout->addWidget(splitter, 1);

        connect(groupList_, &QListWidget::currentRowChanged, this,
                [this](const int row)
                {
                    selectGroup(row);
                });

        connect(groupName_, &QLineEdit::textChanged, this,
                [this]
                {
                    if (updating_ || currentGroup_ < 0 || currentGroup_ >= groups_.size())
                    {
                        return;
                    }

                    groups_[currentGroup_].name = groupName_->text().trimmed();
                    refreshGroupItem(currentGroup_);
                });

        connect(groupEnabled_, &QCheckBox::toggled, this,
                [this](const bool)
                {
                    if (!updating_ && currentGroup_ >= 0)
                    {
                        groups_[currentGroup_].enabled = groupEnabled_->isChecked();
                    }

                });

        connect(groupStrict_, &QCheckBox::toggled, this,
                [this](const bool)
                {
                    if (!updating_ && currentGroup_ >= 0)
                    {
                        groups_[currentGroup_].strictComplete = groupStrict_->isChecked();
                    }

                });

        connect(addGroupButton, &QPushButton::clicked, this,
                [this]
                {
                    addGroup();
                });

        connect(dupGroup, &QPushButton::clicked, this,
                [this]
                {
                    duplicateGroup();
                });

        connect(delGroup, &QPushButton::clicked, this,
                [this]
                {
                    removeGroup();
                });

        connect(
            addSlave, &QPushButton::clicked, this,
            [this]
            {
                addSlaveRow(SlaveSpec{"0x00000001", "0x00000001", "0x00000001", "1", QString()});
            });

        connect(delSlave, &QPushButton::clicked, this,
                [this]
                {
                    const int row = slaveTable_->currentRow();
                    if (row >= 0)
                    {
                        slaveTable_->removeRow(row);
                    }

                });

        return page;
    }

    void refreshGroupItem(const int index)
    {
        if (index < 0 || index >= groups_.size() || index >= groupList_->count())
        {
            return;
        }

        const DeviceGroup &group = groups_[index];
        QString text = group.name.isEmpty() ? group.section : group.name;
        if (!group.enabled)
        {
            text += " (disabled)";
        }

        if (group.strictComplete)
        {
            text += " [strict]";
        }

        QSignalBlocker blocker(groupList_);
        if (QListWidgetItem *item = groupList_->item(index))
        {
            item->setText(text);
        }

    }

    void refreshGroupList()
    {
        QSignalBlocker blocker(groupList_);
        groupList_->clear();
        for (const DeviceGroup &group : groups_)
        {
            QString text = group.name.isEmpty() ? group.section : group.name;
            if (!group.enabled)
            {
                text += " (disabled)";
            }

            if (group.strictComplete)
            {
                text += " [strict]";
            }

            groupList_->addItem(text);
        }

        updating_ = true;
        if (currentGroup_ >= 0 && currentGroup_ < groupList_->count())
        {
            groupList_->setCurrentRow(currentGroup_);
        }

        updating_ = false;
    }

    void syncCurrentGroup()
    {
        if (currentGroup_ < 0 || currentGroup_ >= groups_.size())
        {
            return;
        }

        DeviceGroup &group = groups_[currentGroup_];
        group.name = groupName_->text().trimmed();
        group.enabled = groupEnabled_->isChecked();
        group.strictComplete = groupStrict_->isChecked();

        group.slaves.clear();
        for (int row = 0; row < slaveTable_->rowCount(); ++row)
        {
            SlaveSpec slave;
            auto item = [&](const int column) -> QString
            {
                const QTableWidgetItem *cell = slaveTable_->item(row, column);
                return cell != nullptr ? cell->text().trimmed() : QString();
            };

            slave.vendor = item(0);
            slave.product = item(1);
            slave.revision = item(2);
            slave.count = item(3);
            slave.name = item(4);
            group.slaves.append(slave);
        }

    }

    void loadGroupToWidgets()
    {
        if (currentGroup_ < 0 || currentGroup_ >= groups_.size())
        {
            updating_ = false;
            return;
        }

        const DeviceGroup &group = groups_[currentGroup_];

        updating_ = true;
        groupName_->setText(group.name);
        groupEnabled_->setChecked(group.enabled);
        groupStrict_->setChecked(group.strictComplete);
        slaveTable_->setRowCount(0);
        for (const SlaveSpec &slave : group.slaves)
        {
            addSlaveRow(slave);
        }

        updating_ = false;
    }

    void selectGroup(const int row)
    {
        if (row == currentGroup_)
        {
            return;
        }

        syncCurrentGroup();
        currentGroup_ = row;
        loadGroupToWidgets();
    }

    void addSlaveRow(const SlaveSpec &slave)
    {
        const int row = slaveTable_->rowCount();
        slaveTable_->insertRow(row);
        const std::array<QString, 5> values{slave.vendor, slave.product, slave.revision,
                                            slave.count, slave.name};
        for (int column = 0; column < 5; ++column)
        {
            slaveTable_->setItem(row, column, new QTableWidgetItem(values[column]));
        }

    }

    void addGroup()
    {
        syncCurrentGroup();

        DeviceGroup group;
        group.section = "NewDevice";
        group.name = "NewDevice";
        group.enabled = true;
        group.strictComplete = false;
        group.slaves.append(SlaveSpec{"0x00000001", "0x00000001", "0x00000001", "1", "NewDevice"});

        groups_.append(group);
        currentGroup_ = groups_.size() - 1;
        refreshGroupList();
        loadGroupToWidgets();
        statusBar()->showMessage("Added device group", 3000);
    }

    void duplicateGroup()
    {
        syncCurrentGroup();
        if (currentGroup_ < 0 || currentGroup_ >= groups_.size())
        {
            return;
        }

        DeviceGroup copy = groups_[currentGroup_];
        copy.section += "Copy";
        copy.name += "Copy";
        groups_.append(copy);
        currentGroup_ = groups_.size() - 1;
        refreshGroupList();
        loadGroupToWidgets();
    }

    void removeGroup()
    {
        if (currentGroup_ < 0 || currentGroup_ >= groups_.size())
        {
            return;
        }

        const auto answer =
            QMessageBox::question(this, "Remove device group",
                                  QString("Remove group '%1'?").arg(groups_[currentGroup_].name));
        if (answer != QMessageBox::Yes)
        {
            return;
        }

        groups_.removeAt(currentGroup_);
        currentGroup_ = groups_.isEmpty() ? -1 : 0;
        refreshGroupList();
        loadGroupToWidgets();
    }

    void loadDevices(const QString &path)
    {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
        {
            QMessageBox::critical(this, "Open failed",
                                  QString("cannot open %1: %2").arg(path, file.errorString()));
            return;
        }

        const QString text = QString::fromUtf8(file.readAll());
        DeviceModel model;
        QStringList errors;
        if (!parseDevices(text, model, errors))
        {
            QMessageBox::critical(this, "Parse failed", errors.join("\n"));
            return;
        }

        deviceModel_ = model;
        groups_ = model.groups;
        devicesPath_ = path;
        devicesPathLabel_->setText(path);
        currentGroup_ = groups_.isEmpty() ? -1 : 0;
        refreshGroupList();
        loadGroupToWidgets();

        if (!errors.isEmpty())
        {
            statusBar()->showMessage(errors.join("; "), 8000);
        }
        else
        {
            statusBar()->showMessage("Loaded " + path, 4000);
        }

    }

    void saveDevices()
    {
        if (devicesPath_.isEmpty())
        {
            saveDevicesAs();
            return;
        }

        storeDevices(devicesPath_);
    }

    void saveDevicesAs()
    {
        const QString path = QFileDialog::getSaveFileName(
            this, "Save devices.ini", devicesPath_.isEmpty() ? defaultDevicesPath : devicesPath_,
            "INI files (*.ini);;All files (*)");
        if (!path.isEmpty())
        {
            storeDevices(path);
        }

    }

    void storeDevices(const QString &path)
    {
        syncCurrentGroup();

        DeviceModel model = deviceModel_;
        model.groups = groups_;

        const QStringList errors = validateDevices(model);
        if (!errors.isEmpty())
        {
            QMessageBox::warning(this, "Invalid device inventory", errors.join("\n"));
            return;
        }

        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Text))
        {
            QMessageBox::critical(this, "Save failed",
                                  QString("cannot open %1: %2").arg(path, file.errorString()));
            return;
        }

        const QByteArray data = renderDevices(model).toUtf8();
        if (file.write(data) != data.size() || !file.commit())
        {
            QMessageBox::critical(this, "Save failed",
                                  QString("cannot write %1: %2").arg(path, file.errorString()));
            return;
        }

        deviceModel_ = model;
        groups_ = model.groups;
        devicesPath_ = path;
        devicesPathLabel_->setText(path);
        statusBar()->showMessage("Saved " + path, 4000);
    }

    void browseDevices()
    {
        const QString path = QFileDialog::getOpenFileName(
            this, "Open devices.ini", devicesPath_.isEmpty() ? defaultDevicesPath : devicesPath_,
            "INI files (*.ini);;All files (*)");
        if (!path.isEmpty())
        {
            loadDevices(path);
        }

    }

    void loadDefaults()
    {
        QStringList roots;
#ifdef _WIN32
        roots << QDir(qEnvironmentVariable("ProgramData", "C:/ProgramData"))
                     .filePath("DexRobot/GCM/config");
#else
        roots << "/etc/dexrobot";
#endif
        // Resolve repository configs relative to the executable too, so
        // double-clicking a build output works regardless of its launch CWD.
        QDir directory(QCoreApplication::applicationDirPath());
        for (int level = 0; level < 8; ++level)
        {
            roots << directory.filePath("config");
            if (!directory.cdUp())
            {
                break;
            }

        }

        roots << QDir::current().filePath("config");
        roots.removeDuplicates();
        for (const auto &root : roots)
        {
#ifdef _WIN32
            const auto candidate = QDir(root).filePath("gcm4dr.windows.ini");
#else
            const auto candidate = QDir(root).filePath("gcm4dr.ini");
#endif
            if (!QFileInfo(candidate).isFile())
            {
                continue;
            }

            loadGcm(QFileInfo(candidate).absoluteFilePath());
            // Keep the inventory from the same configuration directory.
            const auto devices = QDir(root).filePath("devices.ini");
            if (QFileInfo(devices).isFile())
            {
                loadDevices(QFileInfo(devices).absoluteFilePath());
            }

            return;
        }

        gcmPathLabel_->setPlaceholderText(
            "No configuration found ? use Open to select an existing INI file");
    }

    QStringList savedGcmState_;
    QTabWidget *tabs_ = nullptr;
    SystemPage *systemPage_ = nullptr;
    IniDocument gcmDoc_;
    QString gcmPath_;
    QLineEdit *gcmPathLabel_ = nullptr;
    QLineEdit *interfacesDisplay_ = nullptr;
    QComboBox *strictMode_ = nullptr;
    QLineEdit *deviceConfig_ = nullptr;
    QMap<QString, QSpinBox *> ipcSpins_;
    QComboBox *cyclicMailbox_ = nullptr;
    QMap<QString, QSpinBox *> sdoSpins_;
    QLineEdit *esiPath_ = nullptr;
    QComboBox *esiRequired_ = nullptr;

    DeviceModel deviceModel_;
    QList<DeviceGroup> groups_;
    QString devicesPath_;
    QLineEdit *devicesPathLabel_ = nullptr;
    QListWidget *groupList_ = nullptr;
    QLineEdit *groupName_ = nullptr;
    QCheckBox *groupEnabled_ = nullptr;
    QCheckBox *groupStrict_ = nullptr;
    QTableWidget *slaveTable_ = nullptr;
    int currentGroup_ = -1;
    bool updating_ = false;
};

} // namespace

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    app.setWindowIcon(QIcon(":/dexrobot/icon.png"));
    app.setApplicationName("GCM4DR Configuration Editor");

    if (app.arguments().contains("--system-self-test"))
    {
        QTemporaryDir temporary;
        const QString path = temporary.filePath("gcm4dr.ini");
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly))
        {
            return 10;
        }

        file.write("# "
                   "preserved\n[global]\nstrict_slave_mode=1\ninterfaces=old\ninterfaces="
                   "duplicate\n[ipc]\npdo_queue_depth=8\n");
        file.close();
        IniDocument document;
        QString error;
        if (!document.load(path, error))
        {
            return 11;
        }

        const QString value = "eth0, \\Device\\NPF_{TEST}";
        document.setFirstValue("global", "interfaces", value);
        if (!document.save(path, error))
        {
            return 12;
        }

        if (!file.open(QIODevice::ReadOnly))
        {
            return 13;
        }

        auto saved = file.readAll();
        file.close();
        saved.replace("\r\n", "\n");
        if (!saved.contains("[global]\ninterfaces = ") || saved.count("interfaces") != 1 ||
            !saved.contains("# preserved") || !saved.contains("strict_slave_mode=1") ||
            !saved.contains("pdo_queue_depth=8"))
        {
            return 14;
        }

        SystemPage page;
        page.setSavedInterfaces("eth0, eth0, eth1");
        auto *list = page.findChild<QListWidget *>("serviceInterfaces");
        auto *combo = page.findChild<QComboBox *>("systemInterfaces");
        if (!list || list->count() != 2 || list->isEnabled() || !combo || !combo->isEnabled())
        {
            return 15;
        }

        return 0;
    }

    ConfigWindow window;
    window.show();
    if (app.arguments().contains("--smoke-test"))
    {
        QTimer::singleShot(250, &app, &QApplication::quit);
    }

    if (app.arguments().contains("--system-lifecycle-test"))
    {
        QTimer::singleShot(2500, &app, &QApplication::quit);
    }

    return app.exec();
}
