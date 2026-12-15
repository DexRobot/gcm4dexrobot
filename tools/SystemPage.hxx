/**
* Copyright (C) 2025 - 2027 DexRobot CO., LTD. China
*
* This software is dual-licensed under GPLv3 and a commercial
* license. See the file LICENSE.md distributed with this software for
* full license information.
*
* Date: Dec 2nd, 2026
* Author: Zuo, Ruoyu
*
**/
#pragma once
#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QHBoxLayout>
#include <QGroupBox>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QSplitter>
#include <QTimer>
#include <QTextCursor>
#include <QVBoxLayout>
#include <functional>
#ifdef _WIN32
#include <windows.h>
#include <tlhelp32.h>
#endif

class SystemPage final : public QWidget
{
public:
    std::function<bool(const QStringList &)> saveInterfaces;
    explicit SystemPage(QWidget *parent = nullptr) : QWidget(parent)
    {
        auto *layout = new QVBoxLayout(this);
        serviceGroup_ = new QGroupBox("GCM system service[Checking]", this);
        auto *serviceGroup = serviceGroup_;
        auto *serviceLayout = new QHBoxLayout(serviceGroup);
        serviceInfo_ = new QLabel("Checking service...", serviceGroup);
        serviceInfo_->setTextFormat(Qt::PlainText);
        serviceInfo_->setTextInteractionFlags(Qt::TextSelectableByMouse);
        serviceInfo_->setWordWrap(true);
        serviceLayout->addWidget(serviceInfo_, 1);
        auto *serviceButtons = new QVBoxLayout;
        serviceButton_ = new QPushButton("Start", serviceGroup);
        serviceButtons->addWidget(serviceButton_);
        restartButton_ = new QPushButton("Restart", serviceGroup);
        restartButton_->setObjectName("restartGcmService");
        serviceButtons->addWidget(restartButton_);
        serviceLayout->addLayout(serviceButtons);
        layout->addWidget(serviceGroup);
        connect(serviceButton_, &QPushButton::clicked, this, [this] { controlService(); });
        connect(restartButton_, &QPushButton::clicked, this, [this] { restartService(); });
        connect(&serviceTimer_, &QTimer::timeout, this, [this] { refreshService(); });
        if (!QApplication::arguments().contains("--smoke-test")) {
            QTimer::singleShot(0, this, [this] { refreshService(); });
            serviceTimer_.start(2000);
        }
        auto *split = new QSplitter(this);
        auto *inspectionGroup = new QGroupBox("EtherCAT interface ? ESI and CoE", split);
        auto *inspectionLayout = new QVBoxLayout(inspectionGroup);
        auto *row = new QHBoxLayout;
        interfaces_ = new QComboBox(this);
        interfaces_->setObjectName("systemInterfaces");
        row->addWidget(interfaces_, 1);
        add_ = new QPushButton("Add to GCM Service", this);
        add_->setObjectName("addServiceInterface");
        row->addWidget(add_);
        inspectionLayout->addLayout(row);
        identifier_ = new QLabel(this);
        identifier_->setTextInteractionFlags(Qt::TextSelectableByMouse);
        identifier_->setTextFormat(Qt::PlainText);
        identifier_->setWordWrap(true);
        identifier_->setStyleSheet("QLabel { font-weight: bold; color: #FF8C00; padding: 8px; border: 1px solid palette(mid); border-radius: 4px; }");
        inspectionLayout->addWidget(identifier_);
        status_ = new QLabel("Checking available EtherCAT interfaces...", this);
        status_->setWordWrap(true);
        inspectionLayout->addWidget(status_);
        report_ = new QPlainTextEdit(inspectionGroup);
        report_->setObjectName("systemInspectionReport");
        report_->setReadOnly(true);
        report_->setPlaceholderText("SII/ESI identity and active CoE PDO maps appear here. Inspection does not load vendor ESI XML.");
        inspectionLayout->addWidget(report_, 1);
        auto *right = new QGroupBox("GCM service interfaces", split);
        auto *rightLayout = new QVBoxLayout(right);

        selected_ = new QListWidget(right);
        selected_->setObjectName("serviceInterfaces");
        rightLayout->addWidget(selected_);
        auto *buttons = new QHBoxLayout;
        remove_ = new QPushButton("Remove", right);
        save_ = new QPushButton("Save", right);
        buttons->addWidget(remove_); buttons->addWidget(save_);
        rightLayout->addLayout(buttons);
        layout->addWidget(split, 1);
        connect(add_, &QPushButton::clicked, this, [this] {
            const auto value = interfaces_->currentData().toString();
            if (!value.isEmpty() && selected_->findItems(value, Qt::MatchExactly).isEmpty()) selected_->addItem(value);
        });
        connect(remove_, &QPushButton::clicked, this, [this] {
            const int row = selected_->currentRow();
            if (row < 0) return;
            auto *removed = selected_->takeItem(row);
            QStringList values;
            for (int i = 0; i < selected_->count(); ++i) values << selected_->item(i)->text();
            if (!saveInterfaces || !saveInterfaces(values)) {
                selected_->insertItem(row, removed);
                selected_->setCurrentRow(row);
                return;
            }
            delete removed;
            status_->setText("Interface removed and configuration synchronized. Restart GCM service to apply it.");
        });
        connect(save_, &QPushButton::clicked, this, [this] {
            QStringList values;
            for (int i = 0; i < selected_->count(); ++i) values << selected_->item(i)->text();
            if (saveInterfaces && saveInterfaces(values)) status_->setText("Service interface list saved. Restart GCM service to apply it.");
        });
        connect(interfaces_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
            identifier_->setText("[EtherCAT Interface Identifier]\n" + interfaces_->currentData().toString());
        });
        connect(interfaces_, qOverload<int>(&QComboBox::activated), this, [this] {
            if (initialized_) requestInspection();
        });
        connect(&probe_, &QProcess::readyReadStandardOutput, this, [this] { appendReport(probe_.readAllStandardOutput()); });
        connect(&probe_, &QProcess::readyReadStandardError, this, [this] { appendReport(probe_.readAllStandardError()); });
        connect(&probe_, &QProcess::started, this, [this] {
            setControls(true);
            status_->setText("Temporary GCM inspection active; reading identity and CoE maps (no PDO output commands).");
        });
        connect(&probe_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError) {
            status_->setText("Temporary GCM could not run: " + probe_.errorString()); setControls(false);
        });
        connect(&probe_, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this, [this](int code, QProcess::ExitStatus) {
            setControls(false);
            if (switching_ && !closing_) { switching_ = false; startInspection(); }
            else if (!closing_) status_->setText(QString("Temporary GCM stopped (exit %1). Select an interface to retry; check capture permissions.").arg(code));
        });
        connect(&monitor_, &QTimer::timeout, this, [this] {
            if (!otherProcesses().isEmpty()) {
                switching_ = false;
                if (probe_.state() != QProcess::NotRunning) probe_.write("quit\n");
                setControls(false);
                status_->setText("Another GCM instance is running. Stop it, then select an interface to inspect.");
            }
        });
        setControls(false);
    }
    ~SystemPage() override { shutdown(); }
    void setSavedInterfaces(const QString &value) {
        selected_->clear();
        for (auto item : value.split(',', Qt::SkipEmptyParts)) {
            item = item.trimmed();
            if (!item.isEmpty() && selected_->findItems(item, Qt::MatchExactly).isEmpty()) selected_->addItem(item);
        }
    }
    void initialize() {
        // Startup smoke tests must not interact with NICs or existing services.
        if (QApplication::arguments().contains("--smoke-test")) return;
        executable_ = QDir(QCoreApplication::applicationDirPath()).filePath(
#ifdef _WIN32
            "GCM4DexRobot.exe"
#else
            "GCM4DexRobot"
#endif
        );
#ifndef _WIN32
        if (!QFile::exists(executable_)) executable_ = QDir(QCoreApplication::applicationDirPath()).filePath("gcm4dexrobot");
#endif
        auto *listing = new QProcess(this);
        listing_ = listing;
        connect(listing, qOverload<int,QProcess::ExitStatus>(&QProcess::finished), this, [this, listing](int code, QProcess::ExitStatus) {
            if (closing_) return;
            const auto output = QString::fromLocal8Bit(listing->readAllStandardOutput());
            if (code != 0) status_->setText("Interface enumeration failed: " + QString::fromLocal8Bit(listing->readAllStandardError()));
            for (const auto &line : output.split('\n', Qt::SkipEmptyParts)) {
                const int tab = line.indexOf('\t');
                if (tab < 0) continue;
                const auto name = line.left(tab).trimmed();
                interfaces_->addItem(line.mid(tab+1).trimmed(), name);
            }
            listing_ = nullptr;
            listing->deleteLater();
            initialized_ = true;
            monitor_.start(1000);
            if (interfaces_->count()) requestInspection();
            else status_->setText("No EtherCAT-capable Ethernet interfaces found. Check the network adapters and capture driver.");
        });
        connect(listing, &QProcess::errorOccurred, this, [this, listing](QProcess::ProcessError) {
            status_->setText("Cannot enumerate interfaces: " + listing->errorString());
        });
        listing->start(executable_, {"--list-interfaces"});
    }
    void shutdown() {
        if (closing_) return;
        closing_ = true; monitor_.stop(); serviceTimer_.stop(); switching_ = false;
        if (listing_ && listing_->state() != QProcess::NotRunning) {
            listing_->kill(); listing_->waitForFinished(3000);
        }
        if (probe_.state() != QProcess::NotRunning) {
            probe_.write("quit\n"); probe_.closeWriteChannel();
            if (!probe_.waitForFinished(15000)) { probe_.kill(); probe_.waitForFinished(3000); }
        }
    }
private:
    void refreshService() {
#ifdef _WIN32
        SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
        SC_HANDLE service = manager ? OpenServiceW(manager, L"GCM4DexRobot", SERVICE_QUERY_STATUS | SERVICE_QUERY_CONFIG) : nullptr;
        if (!service) {
            const auto error = GetLastError();
            serviceInfo_->setText(error == ERROR_SERVICE_DOES_NOT_EXIST ? "GCM4DexRobot: not installed" : QString("Cannot query service (Windows error %1)").arg(error));
            serviceGroup_->setTitle("GCM system service[Unavailable]");
            serviceButton_->setEnabled(false);
            restartButton_->setEnabled(false);
        } else {
            SERVICE_STATUS_PROCESS state{}; DWORD bytes = 0;
            if (QueryServiceStatusEx(service, SC_STATUS_PROCESS_INFO, reinterpret_cast<BYTE *>(&state), sizeof(state), &bytes)) {
                serviceRunning_ = state.dwCurrentState == SERVICE_RUNNING;
                const bool stopped = state.dwCurrentState == SERVICE_STOPPED;
                QString description = serviceRunning_ ? "Running" : stopped ? "Stopped" : "Changing state";
                serviceGroup_->setTitle("GCM system service[" + description + "]");
                QString info = QString("Name: GCM4DexRobot\nStatus: %1    PID: %2\nLast exit code: %3").arg(description).arg(state.dwProcessId).arg(state.dwWin32ExitCode);
                QueryServiceConfigW(service, nullptr, 0, &bytes);
                QByteArray buffer(static_cast<int>(bytes), 0);
                auto *config = reinterpret_cast<QUERY_SERVICE_CONFIGW *>(buffer.data());
                if (bytes && QueryServiceConfigW(service, config, bytes, &bytes))
                    info += "\nAccount: " + QString::fromWCharArray(config->lpServiceStartName) +
                            "\nCommand: " + QString::fromWCharArray(config->lpBinaryPathName);
                serviceInfo_->setText(info);
                serviceButton_->setText(serviceRunning_ ? "Stop" : "Start");
                serviceButton_->setEnabled(serviceRunning_ || stopped);
                restartButton_->setEnabled(serviceRunning_);
            } else { serviceInfo_->setText("Failed to query service state"); serviceButton_->setEnabled(false); restartButton_->setEnabled(false); }
            CloseServiceHandle(service);
        }
        if (manager) CloseServiceHandle(manager);
#else
        if (serviceQuery_) return;
        serviceQuery_ = new QProcess(this);
        auto *query = serviceQuery_;
        connect(query, qOverload<int,QProcess::ExitStatus>(&QProcess::finished), this, [this, query](int code, QProcess::ExitStatus) {
            const auto info = QString::fromLocal8Bit(query->readAllStandardOutput());
            serviceRunning_ = info.contains("ActiveState=active");
            serviceGroup_->setTitle(serviceRunning_ ? "GCM system service[Running]" : "GCM system service[Stopped]");
            serviceInfo_->setText("Name: gcm4dexrobot.service\n" + info);
            serviceButton_->setText(serviceRunning_ ? "Stop" : "Start");
            serviceButton_->setEnabled(code == 0 && !info.contains("LoadState=not-found"));
            restartButton_->setEnabled(code == 0 && serviceRunning_);
            serviceQuery_ = nullptr; query->deleteLater();
        });
        connect(query, &QProcess::errorOccurred, this, [this, query](QProcess::ProcessError) {
            serviceInfo_->setText("Service query unavailable: " + query->errorString()); serviceButton_->setEnabled(false);
            restartButton_->setEnabled(false);
            serviceQuery_ = nullptr; query->deleteLater();
        });
        query->start("systemctl", {"show", "gcm4dexrobot.service", "--property=LoadState,ActiveState,SubState,MainPID,ExecStart,User"});
#endif
    }
    void controlService() {
        if (!serviceRunning_ && probe_.state() != QProcess::NotRunning) {
            switching_ = false;
            probe_.write("quit\n"); probe_.closeWriteChannel();
            if (!probe_.waitForFinished(15000)) {
                QMessageBox::warning(this, "Inspection active", "Wait for temporary inspection to finish before starting the service."); return;
            }
            setControls(false);
        }
#ifdef _WIN32
        SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
        SC_HANDLE service = manager ? OpenServiceW(manager, L"GCM4DexRobot", SERVICE_START | SERVICE_STOP) : nullptr;
        SERVICE_STATUS status{};
        const bool ok = service && (serviceRunning_ ? ControlService(service, SERVICE_CONTROL_STOP, &status) : StartServiceW(service, 0, nullptr));
        const DWORD error = ok ? 0 : GetLastError();
        if (service) CloseServiceHandle(service);
        if (manager) CloseServiceHandle(manager);
        if (!ok) QMessageBox::warning(this, "Service control failed", QString("Windows error %1. Run the configuration editor as administrator to control this service.").arg(error));
        refreshService();
#else
        auto *command = new QProcess(this);
        serviceButton_->setEnabled(false);
        connect(command, qOverload<int,QProcess::ExitStatus>(&QProcess::finished), this, [this, command](int code, QProcess::ExitStatus) {
            if (code) QMessageBox::warning(this, "Service control failed", QString::fromLocal8Bit(command->readAllStandardError()));
            command->deleteLater(); refreshService();
        });
        connect(command, &QProcess::errorOccurred, this, [this, command](QProcess::ProcessError) {
            QMessageBox::warning(this, "Service control failed", command->errorString()); command->deleteLater(); refreshService();
        });
        command->start("systemctl", {serviceRunning_ ? "stop" : "start", "gcm4dexrobot.service"});
#endif
    }
    void restartService() {
#ifdef _WIN32
        SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
        SC_HANDLE service = manager ? OpenServiceW(manager, L"GCM4DexRobot", SERVICE_STOP | SERVICE_START | SERVICE_QUERY_STATUS) : nullptr;
        SERVICE_STATUS state{};
        bool ok = service && ControlService(service, SERVICE_CONTROL_STOP, &state);
        DWORD error = ok ? 0 : GetLastError();
        if (ok) {
            for (int i = 0; i < 300 && state.dwCurrentState != SERVICE_STOPPED; ++i) {
                Sleep(100);
                if (!QueryServiceStatus(service, &state)) { ok = false; error = GetLastError(); break; }
            }
            if (state.dwCurrentState != SERVICE_STOPPED) { ok = false; error = ERROR_TIMEOUT; }
        }
        if (ok) ok = StartServiceW(service, 0, nullptr);
        if (!ok && error == 0) error = GetLastError();
        if (service) CloseServiceHandle(service);
        if (manager) CloseServiceHandle(manager);
        if (!ok) QMessageBox::warning(this, "Service restart failed", QString("Windows error %1. Run the configuration editor as administrator to restart this service.").arg(error));
        refreshService();
#else
        restartButton_->setEnabled(false);
        auto *command = new QProcess(this);
        connect(command, qOverload<int,QProcess::ExitStatus>(&QProcess::finished), this, [this, command](int code, QProcess::ExitStatus) {
            if (code) QMessageBox::warning(this, "Service restart failed", QString::fromLocal8Bit(command->readAllStandardError()));
            command->deleteLater(); refreshService();
        });
        connect(command, &QProcess::errorOccurred, this, [this, command](QProcess::ProcessError) {
            QMessageBox::warning(this, "Service restart failed", command->errorString()); command->deleteLater(); refreshService();
        });
        command->start("systemctl", {"restart", "gcm4dexrobot.service"});
#endif
    }
    QGroupBox *serviceGroup_ = nullptr;
    QLabel *serviceInfo_ = nullptr;
    QPushButton *serviceButton_ = nullptr;
    QPushButton *restartButton_ = nullptr;
    QTimer serviceTimer_;
    QProcess *serviceQuery_ = nullptr;
    bool serviceRunning_ = false;
    QStringList otherProcesses() const {
        QStringList result;
#ifdef _WIN32
        HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snapshot == INVALID_HANDLE_VALUE) { result << "process enumeration unavailable"; return result; }
        PROCESSENTRY32W entry{}; entry.dwSize = sizeof(entry);
        if (Process32FirstW(snapshot, &entry)) do {
            const auto name = QString::fromWCharArray(entry.szExeFile);
            if (name.compare("GCM4DexRobot.exe", Qt::CaseInsensitive) == 0 && entry.th32ProcessID != probe_.processId())
                result << QString("%1 (PID %2)").arg(name).arg(entry.th32ProcessID);
        } while (Process32NextW(snapshot, &entry));
        CloseHandle(snapshot);
#else
        for (const auto &pid : QDir("/proc").entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
            bool valid = false; const auto number = pid.toLongLong(&valid);
            if (!valid || number == probe_.processId()) continue;
            QFile file("/proc/" + pid + "/comm");
            if (!file.open(QIODevice::ReadOnly)) continue;
            const auto name = QString::fromLocal8Bit(file.readAll()).trimmed();
            if (name.compare("gcm4dexrobot", Qt::CaseInsensitive) == 0) result << name + " (PID " + pid + ")";
        }
#endif
        return result;
    }
    bool stopServiceForInspection() {
#ifdef _WIN32
        SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
        SC_HANDLE service = manager ? OpenServiceW(manager, L"GCM4DexRobot", SERVICE_STOP | SERVICE_QUERY_STATUS) : nullptr;
        SERVICE_STATUS state{};
        bool ok = service && QueryServiceStatus(service, &state);
        if (ok && state.dwCurrentState != SERVICE_STOPPED && state.dwCurrentState != SERVICE_STOP_PENDING)
            ok = ControlService(service, SERVICE_CONTROL_STOP, &state);
        DWORD error = ok ? 0 : GetLastError();
        refreshService();
        if (ok) {
            for (int i = 0; i < 300 && state.dwCurrentState != SERVICE_STOPPED; ++i) {
                Sleep(100);
                if (!QueryServiceStatus(service, &state)) { ok = false; error = GetLastError(); break; }
            }
            if (state.dwCurrentState != SERVICE_STOPPED) { ok = false; error = ERROR_TIMEOUT; }
        }
        if (service) CloseServiceHandle(service);
        if (manager) CloseServiceHandle(manager);
        if (!ok) {
            QMessageBox::warning(this, "Cannot stop GCM service", QString("Windows error %1. Run this editor as administrator, or stop a console instance manually.").arg(error));
            return false;
        }
#else
        QProcess command;
        command.start("systemctl", {"stop", "gcm4dexrobot.service"});
        if (!command.waitForFinished(30000) || command.exitCode() != 0) {
            QMessageBox::warning(this, "Cannot stop GCM service", QString::fromLocal8Bit(command.readAllStandardError()));
            return false;
        }
#endif
        refreshService();
        if (!otherProcesses().isEmpty()) {
            QMessageBox::warning(this, "GCM still running", "Another GCM console process remains. Stop it manually before inspection.");
            return false;
        }
        return true;
    }
    bool checkExclusive() {
        auto others = otherProcesses();
        while (!others.isEmpty()) {
            refreshService();
            setControls(false);
            QMessageBox prompt(QMessageBox::Question, "GCM is already running",
                "Stop the GCM system service before temporary inspection:\n" + others.join('\n') +
                "\n\nStop requests an orderly service shutdown. Console instances must be stopped in their own console.",
                QMessageBox::Cancel, this);
            auto *stop = prompt.addButton("Stop", QMessageBox::AcceptRole);
            auto updatePrompt = [this, &prompt, stop] {
                prompt.setText(serviceGroup_->title() + "\n\n" +
                    "Other GCM instances:\n" + otherProcesses().join('\n') +
                    "\n\nStop requests an orderly service shutdown. Console instances must be stopped in their own console.");
                stop->setEnabled(serviceRunning_);
                if (otherProcesses().isEmpty()) prompt.accept();
            };
            QTimer promptTimer;
            connect(&promptTimer, &QTimer::timeout, &prompt, updatePrompt);
            updatePrompt();
            promptTimer.start(250);
            prompt.exec();
            promptTimer.stop();
            refreshService();
            if (otherProcesses().isEmpty()) return true;
            if (prompt.clickedButton() != stop) {
                status_->setText("Inspection disabled while another GCM instance runs.");
                return false;
            }
            if (!stopServiceForInspection()) return false;
            others = otherProcesses();
        }
        return true;
    }
    void requestInspection() {
        if (closing_ || !checkExclusive()) return;
        setControls(false);
        if (probe_.state() != QProcess::NotRunning) {
            switching_ = true; probe_.write("quit\n"); return;
        }
        startInspection();
    }
    void startInspection() {
        const auto name = interfaces_->currentData().toString();
        if (name.isEmpty() || closing_ || !otherProcesses().isEmpty()) return;
        report_->clear();
        status_->setText("Starting temporary GCM on " + name);
        probe_.start(executable_, {"--inspect", "-i", name});
    }
    void appendReport(const QByteArray &bytes) {
        if (report_->toPlainText().size() > 1024 * 1024) report_->clear();
        report_->moveCursor(QTextCursor::End);
        report_->insertPlainText(QString::fromLocal8Bit(bytes));
    }
    void setControls(bool enabled) {
        add_->setEnabled(enabled); selected_->setEnabled(enabled);
        remove_->setEnabled(enabled); save_->setEnabled(enabled);
        report_->setEnabled(enabled); identifier_->setEnabled(enabled); status_->setEnabled(enabled);
        interfaces_->setEnabled(true);
    }
    QComboBox *interfaces_ = nullptr;
    QPushButton *add_ = nullptr, *remove_ = nullptr, *save_ = nullptr;
    QLabel *identifier_ = nullptr, *status_ = nullptr;
    QListWidget *selected_ = nullptr;
    QPlainTextEdit *report_ = nullptr;
    QProcess *listing_ = nullptr;
    QProcess probe_;
    QTimer monitor_;
    QString executable_;
    bool initialized_ = false, closing_ = false, switching_ = false;
};
