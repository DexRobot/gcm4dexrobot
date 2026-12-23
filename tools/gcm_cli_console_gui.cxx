/**
 * Copyright (C) 2025 - 2027 DexRobot CO., LTD. China
 *
 * This software is dual-licensed under GPLv3 and a commercial
 * license. See the file LICENSE.md distributed with this software for
 * full license information.
 *
 * GCM CLI console: PDO/SDO/CoE and runtime IO map.
 *
 * Attaches to an active product-wise device group, displays the latest PDO
 * input image and per-slave slices, sends output PDO images, and performs
 * synchronous SDO reads/writes. Hex fields accept spaces, newlines, commas,
 * and 0x prefixes.
 **/

#include <QAbstractItemView>
#include <QApplication>
#include <QMenu>
#include "SecureRulesDialog.hxx"
#include <QIcon>
#include <QTimer>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDir>
#include <QDialog>
#include <QDockWidget>
#include <QTextCursor>
#include <QFileDialog>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QMap>
#include <QFont>
#include <QFontDatabase>
#include <QFormLayout>
#include <QGroupBox>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMainWindow>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QSpinBox>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStatusBar>
#include <QStringList>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QThread>
#include <QTime>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>

#include <grcm_ipc.h>
#include "gcm_ipc.pb.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <functional>
#include <utility>
#include <vector>

#include <QByteArray>

namespace
{

struct SlaveInfo
{
    quint16 slave = 0;
    QString type;
    quint32 vendor = 0;
    quint32 product = 0;
    quint32 revision = 0;
    quint16 inOffset = 0;
    quint16 inLength = 0;
    quint16 outOffset = 0;
    quint16 outLength = 0;
};

struct InputMapping
{
    int slave;
    bool output;
    int bitOffset;
    int bitLength;
    uint16_t index;
    uint8_t subindex;
};

struct CoeResult
{
    grcm_result rc = GRCM_ERR_INTERNAL;
    grcm_sdo_response response{};
};

QString resultName(const grcm_result result)
{
    switch (result)
    {
    case GRCM_OK:
        return "OK";
    case GRCM_ERR_ATTACH:
        return "ATTACH";
    case GRCM_ERR_PROTOCOL:
        return "PROTOCOL";
    case GRCM_ERR_QUEUE:
        return "QUEUE";
    case GRCM_ERR_INVALID:
        return "INVALID";
    case GRCM_ERR_NOT_READY:
        return "NOT_READY";
    case GRCM_ERR_INTERNAL:
        return "INTERNAL";
    case GRCM_NO_DATA:
        return "NO_DATA";
    case GRCM_ERR_TIMEOUT:
        return "TIMEOUT";
    default:
        return QString("UNKNOWN(%1)").arg(result);
    }
}

QString hex32(const quint32 value)
{
    return QString::asprintf("0x%08X", value);
}

QString toHex(const uint8_t *data, const int length)
{
    if (data == nullptr || length <= 0)
    {
        return {};
    }

    QString out;
    out.reserve(length * 3 + length / 16);

    for (int i = 0; i < length; ++i)
    {
        out += QString("%1").arg(data[i], 2, 16, QChar('0')).toUpper();
        out += ' ';
        if ((i % 16) == 15 && i + 1 < length)
        {
            out += '\n';
        }
    }

    return out.trimmed();
}

QString toHex(const QByteArray &data)
{
    return toHex(reinterpret_cast<const uint8_t *>(data.constData()),
                 static_cast<int>(data.size()));
}

QString compactHex(const uint8_t *data, const int length, const int maxBytes = 32)
{
    if (data == nullptr || length <= 0)
    {
        return {};
    }

    const int shown = std::min(length, maxBytes);
    QString out = toHex(data, shown);
    if (length > shown)
    {
        out += " ...";
    }

    return out;
}

bool parseHex(const QString &text, QByteArray &out, QString &error)
{
    QString cleaned = text;
    cleaned.remove(QRegularExpression("0[xX]"));
    cleaned.remove(QRegularExpression("[^0-9A-Fa-f]"));

    if ((cleaned.size() % 2) != 0)
    {
        error = "hex input has an odd number of digits";
        return false;
    }

    out = QByteArray::fromHex(cleaned.toLatin1());
    return true;
}

class TaskThread final : public QThread
{
  public:
    explicit TaskThread(std::function<void()> task) : task_(std::move(task))
    {
    }

  protected:
    void run() override
    {
        task_();
    }

  private:
    std::function<void()> task_;
};

class CliConsoleWindow final : public QMainWindow
{
  public:
    CliConsoleWindow()
    {
        setWindowTitle("GCM CLI Console");
        resize(1180, 820);

        setCentralWidget(buildUi());

        pollTimer_ = new QTimer(this);
        pollTimer_->setInterval(50);
        connect(pollTimer_, &QTimer::timeout, this,
                [this]
                {
                    refreshPdo();
                });

        pollTimer_->start();

        refreshGroups();
        setConnectedState(false);
    }

    ~CliConsoleWindow() override
    {
        disconnectGroup();
    }

  private:
    QWidget *buildUi()
    {
        auto *page = new QWidget(this);
        auto *layout = new QVBoxLayout(page);

        auto *top = new QHBoxLayout();
        top->addWidget(new QLabel("Device group:", page));
        groupCombo_ = new QComboBox(page);
        groupCombo_->setMinimumWidth(240);
        top->addWidget(groupCombo_);
        refreshButton_ = new QPushButton("Refresh", page);
        connectButton_ = new QPushButton("Connect", page);
        top->addWidget(refreshButton_);
        top->addWidget(connectButton_);
        top->addStretch(1);
        connectionLabel_ = new QLabel("not connected", page);
        top->addWidget(connectionLabel_);
        layout->addLayout(top);

        connect(refreshButton_, &QPushButton::clicked, this,
                [this]
                {
                    refreshGroups();
                });

        connect(connectButton_, &QPushButton::clicked, this,
                [this]
                {
                    if (client_ != nullptr)
                    {
                        disconnectGroup();
                    }
                    else
                    {
                        connectGroup();
                    }
                });

        tabs_ = new QTabWidget(page);
        tabs_->addTab(buildPdoTab(), "PDO");
        tabs_->addTab(buildSdoTab(), "SDO");
        tabs_->addTab(buildCoeIoMapTab(), "CoE / IO Map");
        tabs_->addTab(buildDescriptorTab(), "Descriptor");
        layout->addWidget(tabs_, 1);

        return page;
    }

    QPlainTextEdit *addMappingWindow(QWidget *parent, QVBoxLayout *layout, const QString &title)
    {
        auto *dialog = new QDialog(this);
        dialog->setWindowTitle(title);
        dialog->resize(800, 500);
        auto *dialogLayout = new QVBoxLayout(dialog);
        auto *view = makeHexView(dialog, true);
        dialogLayout->addWidget(view);
        auto *button = new QPushButton("Show " + title, parent);
        layout->addWidget(button);
        connect(button, &QPushButton::clicked, this,
                [dialog]
                {
                    dialog->show();
                    dialog->raise();
                    dialog->activateWindow();
                });

        return view;
    }

    QWidget *buildPdoTab()
    {
        auto *page = new QWidget(this);
        auto *layout = new QVBoxLayout(page);

        auto *infoRow = new QHBoxLayout();
        pdoInfo_ = new QLabel("No frame.", page);
        pausePdo_ = new QCheckBox("Pause input display", page);
        infoRow->addWidget(pdoInfo_, 1);
        auto *showHeader = new QCheckBox("Show frame header", page);
        showHeader->setChecked(true);
        infoRow->addWidget(showHeader);
        connect(showHeader, &QCheckBox::toggled, pdoInfo_, &QWidget::setVisible);
        infoRow->addWidget(pausePdo_);
        layout->addLayout(infoRow);

        pdoNodes_ = new QTableWidget(0, 1, page);
        pdoNodes_->setSelectionBehavior(QAbstractItemView::SelectItems);
        pdoNodes_->setSelectionMode(QAbstractItemView::ExtendedSelection);
        pdoNodes_->setMaximumHeight(180);
        pdoNodes_->verticalHeader()->setVisible(false);
        pdoNodes_->verticalHeader()->setMinimumSectionSize(24);
        pdoNodes_->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
        pdoNodes_->horizontalHeader()->setStretchLastSection(true);
        layout->addWidget(pdoNodes_);
        connect(pdoNodes_, &QTableWidget::itemSelectionChanged, this,
                [this]
                {
                    applyPdoSelection();
                });
        connect(pdoNodes_, &QTableWidget::cellClicked, this,
                [this](int row, int column)
                {
                    if (auto *item = pdoNodes_->item(row, column))
                    {
                        pdoNodes_->setCurrentItem(item);
                        item->setSelected(true);
                    }
                    applyPdoSelection();
                });

        auto *pdoPanels = new QSplitter(Qt::Vertical, page);
        pdoPanels->setChildrenCollapsible(false);
        auto *split = new QSplitter(Qt::Horizontal, pdoPanels);
        split->setChildrenCollapsible(false);
        split->setHandleWidth(8);

        auto *inputGroup = new QGroupBox("PDO input image (server -> client)", split);
        auto *inputLayout = new QVBoxLayout(inputGroup);
        pdoInputTable_ = new QTableWidget(0, 4, inputGroup);
        pdoInputTable_->setHorizontalHeaderLabels({"Object", "Index", "Bytes", "Meaning"});
        pdoInputTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
        pdoInputTable_->verticalHeader()->setVisible(false);
        pdoInputTable_->horizontalHeader()->setStretchLastSection(false);
        pdoInputTable_->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
        pdoInputTable_->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        pdoInputTable_->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
        pdoInputTable_->setWordWrap(false);
        QFont inputHeaderFont = pdoInputTable_->font();
        inputHeaderFont.setBold(true);
        pdoInputTable_->horizontalHeader()->setFont(inputHeaderFont);
        for (int column = 0; column < 4; ++column)
        {
            pdoInputTable_->horizontalHeaderItem(column)->setFont(inputHeaderFont);
        }

        inputLayout->addWidget(pdoInputTable_, 1);
        pdoInputMapping_ = addMappingWindow(inputGroup, inputLayout, "Active TxPDO mapping");

        auto *outputGroup = new QGroupBox("PDO output image (client -> server)", split);
        outputGroup_ = outputGroup;
        auto *outputLayout = new QVBoxLayout(outputGroup);
        pdoOutputTable_ = new QTableWidget(0, 4, outputGroup);
        pdoOutputTable_->setHorizontalHeaderLabels({"Object", "Index", "Value", "Comment"});
        QFont headerFont = pdoOutputTable_->font();
        headerFont.setBold(true);
        pdoOutputTable_->horizontalHeader()->setFont(headerFont);
        pdoOutputTable_->verticalHeader()->setFont(headerFont);
        for (int column = 0; column < 4; ++column)
        {
            pdoOutputTable_->horizontalHeaderItem(column)->setFont(headerFont);
        }

        pdoOutputTable_->horizontalHeader()->setStretchLastSection(false);
        pdoOutputTable_->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
        pdoOutputTable_->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        pdoOutputTable_->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
        pdoOutputTable_->setWordWrap(false);
        pdoOutputTable_->verticalHeader()->setVisible(false);
        auto *outputBody = new QHBoxLayout();
        outputBody->addWidget(pdoOutputTable_, 1);
        auto *controls = new QWidget(outputGroup);
        controls->setMaximumWidth(210);
        auto *controlLayout = new QVBoxLayout(controls);
        controlLayout->setContentsMargins(0, 0, 0, 0);
        outputBody->addWidget(controls);
        outputLayout->addLayout(outputBody, 1);
        pdoOutputMapping_ = addMappingWindow(controls, controlLayout, "Active RxPDO mapping");
        auto *secureRules = new QPushButton("Secure Rules", controls);
        controlLayout->addWidget(secureRules);
        connect(secureRules, &QPushButton::clicked, this,
                [this]
                {
                    openGroupSecureRules();
                });
        split->setStretchFactor(0, 3);
        split->setStretchFactor(1, 7);
        split->setSizes({360, 840});
        connect(pdoOutputTable_, &QTableWidget::cellChanged, this,
                [this](int, int)
                {
                    refreshOutputMappingValues();
                });

        auto *sendRow = new QVBoxLayout();
        auto *slaveChecks = new QGroupBox("Slaves to send", outputGroup);
        slaveChecksLayout_ = new QGridLayout(slaveChecks);
        sendRow->addWidget(slaveChecks);

        auto *sendFull = new QPushButton("Send full image", outputGroup);
        auto *useLatest = new QPushButton("Use latest output", outputGroup);
        useLatest->setToolTip(
            "Load the master output image into the editor. This is not device SDO readback.");
        auto *zero = new QPushButton("Reset", outputGroup);
        sendRow->addWidget(sendFull);
        sendRow->addWidget(useLatest);
        sendRow->addWidget(zero);
        controlLayout->addLayout(sendRow);
        driveReadback_ = new QPlainTextEdit(outputGroup);
        driveReadback_->setReadOnly(true);
        driveReadback_->setMinimumHeight(80);
        driveReadback_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        driveReadback_->setPlaceholderText("Device SDO readback appears here after Read CoE info.");
        controlLayout->addWidget(driveReadback_, 1);

        connect(sendFull, &QPushButton::clicked, this,
                [this]
                {
                    sendFullOutput();
                });

        connect(useLatest, &QPushButton::clicked, this,
                [this]
                {
                    if (!lastFrameValid_)
                    {
                        statusBar()->showMessage("No PDO frame received yet.", 3000);
                        return;
                    }

                    outputImage_ = QByteArray(reinterpret_cast<const char *>(lastFrame_.outputs),
                                              outputLength_);
                    populateOutputTable(outputImage_);
                });

        connect(zero, &QPushButton::clicked, this,
                [this]
                {
                    outputImage_ = QByteArray(outputLength_, '\0');
                    populateOutputTable(outputImage_);
                });

        split->addWidget(inputGroup);
        split->addWidget(outputGroup);
        pdoPanels->addWidget(split);

        auto *slaveGroup = new QGroupBox("Selected slave", pdoPanels);
        auto *slaveLayout = new QVBoxLayout(slaveGroup);
        auto *slaveRow = new QHBoxLayout();
        slaveRow->addWidget(new QLabel("EC slave:", slaveGroup));
        pdoSlaveCombo_ = new QComboBox(slaveGroup);
        slaveRow->addWidget(pdoSlaveCombo_, 1);
        slaveLayout->addLayout(slaveRow);

        auto *slaveSplit = new QSplitter(Qt::Horizontal, slaveGroup);
        auto *slaveInGroup = new QGroupBox("Input slice", slaveSplit);
        auto *slaveInLayout = new QVBoxLayout(slaveInGroup);
        slaveInputView_ = makeHexView(slaveInGroup, true);
        slaveInLayout->addWidget(slaveInputView_);

        auto *slaveOutGroup = new QGroupBox("Output slice", slaveSplit);
        auto *slaveOutLayout = new QVBoxLayout(slaveOutGroup);
        slaveOutputEdit_ = makeHexView(slaveOutGroup, false);
        slaveOutLayout->addWidget(slaveOutputEdit_);

        auto *slaveButtons = new QHBoxLayout();
        auto *loadSlice = new QPushButton("Load from full image", slaveOutGroup);
        auto *sendSlice = new QPushButton("Send selected slave", slaveOutGroup);
        slaveButtons->addWidget(loadSlice);
        slaveButtons->addWidget(sendSlice);
        slaveButtons->addStretch(1);
        slaveOutLayout->addLayout(slaveButtons);

        connect(loadSlice, &QPushButton::clicked, this,
                [this]
                {
                    loadSelectedSlice();
                });

        connect(sendSlice, &QPushButton::clicked, this,
                [this]
                {
                    sendSelectedSlave();
                });

        slaveSplit->addWidget(slaveInGroup);
        slaveSplit->addWidget(slaveOutGroup);
        slaveLayout->addWidget(slaveSplit, 1);
        pdoPanels->addWidget(slaveGroup);
        pdoPanels->setHandleWidth(8);
        pdoPanels->setStretchFactor(0, 3);
        pdoPanels->setStretchFactor(1, 2);
        layout->addWidget(pdoPanels, 1);
        pdoInputTable_->setToolTip(
            "Fields follow the active TxPDO mapping. Drag the divider to resize; "
            "scroll to see additional lines. The frame header reports the byte count.");

        connect(pdoSlaveCombo_,
                static_cast<void (QComboBox::*)(int)>(&QComboBox::currentIndexChanged), this,
                [this](int)
                {
                    updateSelectedSlaveView();
                });

        return page;
    }

    QWidget *buildSdoTab()
    {
        auto *page = new QWidget(this);
        auto *layout = new QVBoxLayout(page);

        auto *formBox = new QGroupBox("SDO transfer", page);
        auto *form = new QFormLayout(formBox);

        sdoSlaveCombo_ = new QComboBox(formBox);
        form->addRow("EC slave", sdoSlaveCombo_);

        auto *indexRow = new QHBoxLayout();
        sdoIndex_ = new QLineEdit("0x1000", formBox);
        sdoSub_ = new QSpinBox(formBox);
        sdoSub_->setRange(0, 255);
        indexRow->addWidget(new QLabel("Index:", formBox));
        indexRow->addWidget(sdoIndex_);
        indexRow->addWidget(new QLabel("Subindex:", formBox));
        indexRow->addWidget(sdoSub_);
        indexRow->addStretch(1);
        form->addRow("Object", indexRow);

        sdoMode_ = new QComboBox(formBox);
        sdoMode_->addItem("Read (upload)", 1);
        sdoMode_->addItem("Write (download)", 0);
        form->addRow("Operation", sdoMode_);

        sdoComplete_ = new QCheckBox("complete access", formBox);
        form->addRow(QString(), sdoComplete_);

        sdoTimeout_ = new QSpinBox(formBox);
        sdoTimeout_->setRange(10, 60000);
        sdoTimeout_->setValue(100);
        sdoTimeout_->setSuffix(" ms");
        form->addRow("Timeout", sdoTimeout_);

        sdoDataEdit_ = makeHexView(formBox, false);
        sdoDataEdit_->setPlaceholderText("Write data in hex. Ignored for reads. Up to 256 bytes.");
        sdoDataEdit_->setMaximumHeight(120);
        form->addRow("Data", sdoDataEdit_);

        sdoGo_ = new QPushButton("Execute", formBox);
        form->addRow(QString(), sdoGo_);
        connect(sdoGo_, &QPushButton::clicked, this,
                [this]
                {
                    startSdo();
                });

        layout->addWidget(formBox);

        auto *schemaBox = new QGroupBox("SDO schema description", page);
        auto *schemaLayout = new QVBoxLayout(schemaBox);
        sdoSchemaView_ = makeHexView(schemaBox, true);
        sdoSchemaView_->setMaximumHeight(200);
        schemaLayout->addWidget(sdoSchemaView_);
        layout->addWidget(schemaBox);
        connect(sdoSlaveCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
                [this](int)
                {
                    updateSdoSchemaDescription();
                });

        connect(sdoIndex_, &QLineEdit::textChanged, this,
                [this](const QString &)
                {
                    updateSdoSchemaDescription();
                });

        connect(sdoSub_, QOverload<int>::of(&QSpinBox::valueChanged), this,
                [this](int)
                {
                    updateSdoSchemaDescription();
                });

        connect(sdoComplete_, &QCheckBox::toggled, this,
                [this](bool)
                {
                    updateSdoSchemaDescription();
                });

        updateSdoSchemaDescription();

        auto *resultBox = new QGroupBox("Result", page);
        auto *resultLayout = new QVBoxLayout(resultBox);
        sdoStatusLabel_ = new QLabel("No transfer yet.", resultBox);
        sdoResultView_ = makeHexView(resultBox, true);
        resultLayout->addWidget(sdoStatusLabel_);
        resultLayout->addWidget(sdoResultView_, 1);
        layout->addWidget(resultBox, 1);

        return page;
    }

    QWidget *buildCoeIoMapTab()
    {
        auto *page = new QWidget(this);
        auto *layout = new QVBoxLayout(page);

        auto *top = new QHBoxLayout();
        top->addWidget(new QLabel("EC slave:", page));
        coeSlaveCombo_ = new QComboBox(page);
        top->addWidget(coeSlaveCombo_, 1);
        coeReadButton_ = new QPushButton("Read CoE info", page);
        auto *exportButton = new QPushButton("Export ESI XML...", page);
        auto *previewButton = new QPushButton("Preview ESI (selected)", page);
        top->addWidget(coeReadButton_);
        top->addWidget(exportButton);
        top->addWidget(previewButton);
        layout->addLayout(top);

        connect(coeReadButton_, &QPushButton::clicked, this,
                [this]
                {
                    readCoeInfo();
                });

        connect(coeSlaveCombo_, QOverload<int>::of(&QComboBox::activated), this,
                [this](int)
                {
                    readCoeInfo();
                });

        connect(exportButton, &QPushButton::clicked, this,
                [this]
                {
                    exportEsi();
                });

        connect(previewButton, &QPushButton::clicked, this,
                [this]
                {
                    previewEsi();
                });

        auto *vertical = new QSplitter(Qt::Vertical, page);

        auto *ioGroup = new QGroupBox("IO map (runtime group layout)", vertical);
        auto *ioLayout = new QVBoxLayout(ioGroup);
        ioMapTable_ = new QTableWidget(0, 9, ioGroup);
        ioMapTable_->setHorizontalHeaderLabels(QStringList() << "Slave"
                                                             << "Type"
                                                             << "Vendor"
                                                             << "Product"
                                                             << "Revision"
                                                             << "In off/len"
                                                             << "Out off/len"
                                                             << "Input hex"
                                                             << "Output hex");
        ioMapTable_->horizontalHeader()->setStretchLastSection(true);
        ioMapTable_->verticalHeader()->setVisible(false);
        ioMapTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
        ioMapTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
        ioLayout->addWidget(ioMapTable_);
        vertical->addWidget(ioGroup);

        auto *lower = new QSplitter(Qt::Horizontal, vertical);

        auto *coeGroup = new QGroupBox("CoE information", lower);
        auto *coeLayout = new QVBoxLayout(coeGroup);
        coeTable_ = new QTableWidget(0, 2, coeGroup);
        coeTable_->setHorizontalHeaderLabels(QStringList() << "Object"
                                                           << "Value");
        coeTable_->horizontalHeader()->setStretchLastSection(true);
        coeTable_->verticalHeader()->setVisible(false);
        coeTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
        coeLayout->addWidget(coeTable_);
        lower->addWidget(coeGroup);

        auto *logGroup = new QGroupBox("CoE / SDO log", lower);
        auto *logLayout = new QVBoxLayout(logGroup);
        coeLog_ = new QTableWidget(0, 4, logGroup);
        coeLog_->setHorizontalHeaderLabels(QStringList() << "Time"
                                                         << "Slave"
                                                         << "Object"
                                                         << "Result");
        coeLog_->horizontalHeader()->setStretchLastSection(true);
        coeLog_->verticalHeader()->setVisible(false);
        coeLog_->setEditTriggers(QAbstractItemView::NoEditTriggers);
        logLayout->addWidget(coeLog_);
        lower->addWidget(logGroup);

        esiDock_ = new QDockWidget("Generated ESI XML preview", this);
        esiDock_->setObjectName("esiPreviewDock");
        auto *esiGroup = new QWidget(esiDock_);
        auto *esiLayout = new QVBoxLayout(esiGroup);
        esiPreview_ = makeHexView(esiGroup, true);
        esiPreview_->setPlaceholderText("Select an EC slave and press 'Preview ESI (selected)'.");
        esiLayout->addWidget(esiPreview_);
        auto *searchRow = new QHBoxLayout();
        auto *search = new QLineEdit(esiGroup);
        search->setPlaceholderText("Find text or index (for example #x1A00)");
        auto *previous = new QPushButton("Previous", esiGroup);
        auto *next = new QPushButton("Next", esiGroup);
        auto *searchStatus = new QLabel(esiGroup);
        searchRow->addWidget(search, 1);
        searchRow->addWidget(previous);
        searchRow->addWidget(next);
        searchRow->addWidget(searchStatus);
        esiLayout->insertLayout(0, searchRow);
        auto findText = [this, search, searchStatus](bool backwards)
        {
            if (search->text().isEmpty())
            {
                return;
            }

            const auto flags = backwards ? QTextDocument::FindBackward : QTextDocument::FindFlags{};
            bool found = esiPreview_->find(search->text(), flags);
            if (!found)
            {
                auto cursor = esiPreview_->textCursor();
                cursor.movePosition(backwards ? QTextCursor::End : QTextCursor::Start);
                esiPreview_->setTextCursor(cursor);
                found = esiPreview_->find(search->text(), flags);
            }

            searchStatus->setText(found ? "" : "Not found");
        };

        connect(next, &QPushButton::clicked, this,
                [findText]
                {
                    findText(false);
                });

        connect(previous, &QPushButton::clicked, this,
                [findText]
                {
                    findText(true);
                });

        connect(search, &QLineEdit::returnPressed, this,
                [findText]
                {
                    findText(false);
                });

        esiDock_->setWidget(esiGroup);
        addDockWidget(Qt::RightDockWidgetArea, esiDock_);
        esiDock_->hide();

        mappingReport_ = makeHexView(page, true);
        mappingReport_->setPlaceholderText(
            "Read CoE info to retrieve active TxPDO and RxPDO mappings.");
        vertical->addWidget(mappingReport_);
        vertical->addWidget(lower);
        vertical->setStretchFactor(0, 2);
        vertical->setStretchFactor(1, 3);
        layout->addWidget(vertical, 1);

        return page;
    }

    QWidget *buildDescriptorTab()
    {
        auto *page = new QWidget(this);
        auto *layout = new QVBoxLayout(page);

        descriptorView_ = new QPlainTextEdit(page);
        descriptorView_->setReadOnly(true);
        descriptorView_->setFont(monoFont());
        descriptorView_->setMaximumHeight(180);
        layout->addWidget(descriptorView_);

        slaveTable_ = new QTableWidget(0, 8, page);
        slaveTable_->setHorizontalHeaderLabels(QStringList() << "Slave"
                                                             << "Type"
                                                             << "Vendor"
                                                             << "Product"
                                                             << "Revision"
                                                             << "In off"
                                                             << "In len"
                                                             << "Out off/len");
        slaveTable_->horizontalHeader()->setStretchLastSection(true);
        slaveTable_->verticalHeader()->setVisible(false);
        slaveTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
        slaveTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
        layout->addWidget(slaveTable_, 1);

        return page;
    }

    QPlainTextEdit *makeHexView(QWidget *parent, const bool readOnly)
    {
        auto *view = new QPlainTextEdit(parent);
        view->setReadOnly(readOnly);
        view->setFont(monoFont());
        view->setLineWrapMode(QPlainTextEdit::NoWrap);
        return view;
    }

    QFont monoFont() const
    {
        return QFontDatabase::systemFont(QFontDatabase::FixedFont);
    }

    // ---- group connection -------------------------------------------------
    void refreshGroups()
    {
        std::array<grcm_group_info, GRCM_MAX_GROUPS> groups{};
        size_t count = 0;
        const grcm_result rc = grcm_client_list_groups(groups.data(), groups.size(), &count);
        if (rc != GRCM_OK)
        {
            statusBar()->showMessage(QString("Cannot list groups: %1").arg(resultName(rc)), 5000);
            return;
        }

        const QString selected = groupCombo_->currentText();
        groupCombo_->clear();
        for (size_t i = 0; i < count; ++i)
        {
            if (groups[i].state != GRCM_GROUP_ACTIVE || groups[i].name[0] == '\0')
            {
                continue;
            }

            groupCombo_->addItem(QString::fromUtf8(groups[i].name));
        }

        const int index = groupCombo_->findText(selected);
        if (index >= 0)
        {
            groupCombo_->setCurrentIndex(index);
        }
        else if (groupCombo_->count() > 0)
        {
            groupCombo_->setCurrentIndex(0);
        }

        if (groupCombo_->count() == 0)
        {
            statusBar()->showMessage("No active device group.", 4000);
        }
        else
        {
            statusBar()->showMessage(QString("%1 active group(s).").arg(groupCombo_->count()),
                                     3000);
        }
    }

    void connectGroup()
    {
        if (groupCombo_->count() == 0)
        {
            QMessageBox::warning(this, "Connect", "No active device group is published.");
            return;
        }

        const QByteArray group = groupCombo_->currentText().toUtf8();
        grcm_client_t *client = nullptr;
        const grcm_result rc = grcm_client_open_group(&client, group.constData());
        if (rc != GRCM_OK || client == nullptr)
        {
            QMessageBox::critical(this, "Connect failed",
                                  QString("grcm_client_open_group('%1') failed: %2")
                                      .arg(QString::fromUtf8(group), resultName(rc)));
            return;
        }

        uint8_t *descriptorData = nullptr;
        size_t descriptorSize = 0;
        const grcm_result drc =
            grcm_client_get_descriptor(client, &descriptorData, &descriptorSize);
        if (drc != GRCM_OK || descriptorData == nullptr || descriptorSize == 0)
        {
            grcm_client_free(descriptorData);
            grcm_client_close(client);
            QMessageBox::critical(this, "Connect failed",
                                  QString("Cannot read descriptor: %1").arg(resultName(drc)));
            return;
        }

        dexrobot::ipc::SegmentDescriptor descriptor;
        const bool parsed =
            descriptor.ParseFromArray(descriptorData, static_cast<int>(descriptorSize));
        grcm_client_free(descriptorData);
        if (!parsed)
        {
            grcm_client_close(client);
            QMessageBox::critical(this, "Connect failed", "Cannot parse the SegmentDescriptor.");
            return;
        }

        client_ = client;
        groupName_ = groupCombo_->currentText();
        loadDescriptor(descriptor);
        setConnectedState(true);
        statusBar()->showMessage("Connected to " + groupName_, 4000);
        QTimer::singleShot(0, this,
                           [this]
                           {
                               readCoeInfo();
                           });
    }

    void disconnectGroup()
    {
        if (sdoThread_ != nullptr)
        {
            sdoThread_->wait();
            delete sdoThread_;
            sdoThread_ = nullptr;
        }

        if (client_ != nullptr)
        {
            grcm_client_close(client_);
            client_ = nullptr;
        }

        sdoRunning_ = false;
        setConnectedState(false);
        lastFrameValid_ = false;
        inputMappings_.clear();
        slaveSchemas_.clear();
        mappingReport_->clear();
        outputImage_.clear();
        slaves_.clear();
        pdoNodes_->setRowCount(0);
        pdoSlaveCombo_->clear();
        qDeleteAll(slaveChecks_);
        slaveChecks_.clear();
        sdoSlaveCombo_->clear();
        coeSlaveCombo_->clear();
        slaveTable_->setRowCount(0);
        ioMapTable_->setRowCount(0);
        coeTable_->setRowCount(0);
        coeLog_->setRowCount(0);
        esiPreview_->clear();
        descriptorView_->clear();
        pdoInputTable_->setRowCount(0);
        pdoInputMapping_->clear();
        driveReadback_->clear();
        driveReadbacks_.clear();
        slaveInputView_->clear();
        pdoOutputTable_->setRowCount(0);
        slaveOutputEdit_->clear();
        pdoInfo_->setText("No frame.");
        sdoStatusLabel_->setText("No transfer yet.");
        sdoResultView_->clear();
    }

    void loadDescriptor(const dexrobot::ipc::SegmentDescriptor &descriptor)
    {
        inventoryPath_ = QString::fromStdString(descriptor.device_inventory_path());
        const auto &config = descriptor.config();
        inputLength_ = static_cast<quint16>(config.pdo_input_bytes());
        outputLength_ = static_cast<quint16>(config.pdo_output_bytes());
        outputImage_ = QByteArray(outputLength_, '\0');
        lastFrameValid_ = false;
        inputMappings_.clear();
        slaveSchemas_.clear();
        mappingReport_->clear();

        slaves_.clear();
        for (int i = 0; i < descriptor.slaves_size(); ++i)
        {
            const auto &entry = descriptor.slaves(i);
            SlaveInfo slave;
            slave.slave = static_cast<quint16>(entry.slave());
            slave.type = QString::fromStdString(entry.device_type());
            slave.vendor = entry.vendor_id();
            slave.product = entry.product_id();
            slave.revision = entry.revision();
            slave.inOffset = static_cast<quint16>(entry.input_offset());
            slave.inLength = static_cast<quint16>(entry.input_length());
            slave.outOffset = static_cast<quint16>(entry.output_offset());
            slave.outLength = static_cast<quint16>(entry.output_length());
            slaves_.push_back(slave);
        }

        pdoNodes_->setRowCount(0);
        pdoSlaveCombo_->clear();
        qDeleteAll(slaveChecks_);
        slaveChecks_.clear();
        sdoSlaveCombo_->clear();
        coeSlaveCombo_->clear();
        QMap<QString, int> typeColumns;
        QVector<int> typeCounts;
        QStringList typeHeaders;
        for (const auto &slave : slaves_)
        {
            QString type = slave.type.trimmed();
            if (type.isEmpty())
            {
                type = "Unknown";
            }
            if (!typeColumns.contains(type))
            {
                typeColumns.insert(type, typeColumns.size());
                typeCounts.push_back(0);
                typeHeaders.push_back(type);
            }
            ++typeCounts[typeColumns.value(type)];
        }
        int rows = 0;
        for (const int count : typeCounts)
        {
            rows = std::max(rows, count);
        }
        pdoNodes_->setColumnCount(typeHeaders.size());
        pdoNodes_->setHorizontalHeaderLabels(typeHeaders);
        pdoNodes_->setRowCount(rows);
        QVector<int> nextRows(typeHeaders.size(), 0);
        int slaveRowHeight = std::max(24, pdoNodes_->fontMetrics().height() + 6);
        for (int i = 0; i < static_cast<int>(slaves_.size()); ++i)
        {
            const SlaveInfo &slave = slaves_[i];
            const QString label = QString("slave %1  %2  %3/%4")
                                      .arg(slave.slave)
                                      .arg(slave.type.isEmpty() ? "?" : slave.type)
                                      .arg(hex32(slave.vendor), hex32(slave.product));
            pdoSlaveCombo_->addItem(label, i);
            QString type = slave.type.trimmed();
            if (type.isEmpty())
            {
                type = "Unknown";
            }
            const int column = typeColumns.value(type);
            const int row = nextRows[column]++;
            // The cell widget paints the label; keep the selection item textless
            // so the delegate does not paint a second copy underneath it.
            auto *item = new QTableWidgetItem;
            item->setData(Qt::UserRole, slave.slave);
            item->setData(Qt::UserRole + 1, label);
            item->setToolTip(label);
            pdoNodes_->setItem(row, column, item);
            auto *cell = new QWidget(pdoNodes_);
            auto *cellLayout = new QHBoxLayout(cell);
            cellLayout->setContentsMargins(2, 1, 2, 1);
            cellLayout->setSpacing(4);
            auto *deviceLabel = new QLabel(label, cell);
            QFont cellFont = pdoNodes_->font();
            cellFont.setBold(false);
            deviceLabel->setFont(cellFont);
            deviceLabel->setTextFormat(Qt::PlainText);
            deviceLabel->setAlignment(Qt::AlignVCenter | Qt::AlignLeft);
            cellLayout->addWidget(deviceLabel, 1);
            auto *loadSchema = new QPushButton("Load Schema", cell);
            const int buttonHeight = std::max(22, loadSchema->fontMetrics().height() + 4);
            loadSchema->setFixedHeight(buttonHeight);
            slaveRowHeight = std::max(slaveRowHeight, buttonHeight + 4);
            cellLayout->addWidget(loadSchema);
            connect(loadSchema, &QPushButton::clicked, this,
                    [this, slaveNumber = slave.slave]
                    {
                        const QString path = QFileDialog::getOpenFileName(
                            this, QString("Load Schema — slave %1").arg(slaveNumber), QString(),
                            "GCM schema (*.json)");
                        if (!path.isEmpty())
                        {
                            loadSlaveSchema(slaveNumber, path);
                        }
                    });
            pdoNodes_->setCellWidget(row, column, cell);
            sdoSlaveCombo_->addItem(label, i);
            coeSlaveCombo_->addItem(label, i);
        }
        if (!pdoNodes_->selectedItems().size() && pdoNodes_->item(0, 0))
        {
            pdoNodes_->item(0, 0)->setSelected(true);
        }
        int slaveTableHeight = pdoNodes_->horizontalHeader()->sizeHint().height() +
                               2 * pdoNodes_->frameWidth();
        for (int row = 0; row < pdoNodes_->rowCount(); ++row)
        {
            pdoNodes_->setRowHeight(row, slaveRowHeight);
            slaveTableHeight += pdoNodes_->rowHeight(row);
        }
        pdoNodes_->setMaximumHeight(std::min(180, slaveTableHeight));
        pdoNodes_->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
        for (int i = 0; i < static_cast<int>(slaves_.size()); ++i)
        {
            const auto &slave = slaves_[i];
            auto *check = new QCheckBox(QString("Slave %1").arg(slave.slave), outputGroup_);
            check->setProperty("slave", slave.slave);
            check->setChecked(i == 0);
            slaveChecks_.push_back(check);
            const int checkRow = (i / 2);
            const int checkColumn = (i % 2);
            slaveChecksLayout_->addWidget(check, checkRow, checkColumn, Qt::AlignLeft);
            connect(check, &QCheckBox::toggled, this,
                    [this](bool)
                    {
                        applyPdoSelection();
                    });
        }

        descriptorView_->setPlainText(
            QString("Group: %1\n"
                    "ABI: %2   data layout: %3\n"
                    "PDO: input %4 B, output %5 B\n"
                    "Queues: pdo %6, pdo out %7, sdo %8, sdo resp %9\n"
                    "FoE: %10 (max %11 B)\n"
                    "EC slaves in group: %12")
                .arg(QString::fromStdString(descriptor.group_name()) + " on " +
                     QString::fromStdString(descriptor.interface_name()))
                .arg(descriptor.abi_version())
                .arg(descriptor.data_layout_version())
                .arg(config.pdo_input_bytes())
                .arg(config.pdo_output_bytes())
                .arg(config.pdo_queue_depth())
                .arg(config.pdo_output_queue_depth())
                .arg(config.sdo_queue_depth())
                .arg(config.sdo_response_queue_depth())
                .arg(descriptor.foe_supported() ? "supported" : "not supported")
                .arg(descriptor.foe_max_image_bytes())
                .arg(slaves_.size()));

        slaveTable_->setRowCount(0);
        for (const SlaveInfo &slave : slaves_)
        {
            const int row = slaveTable_->rowCount();
            slaveTable_->insertRow(row);
            const std::array<QString, 8> values{
                QString::number(slave.slave),
                slave.type,
                hex32(slave.vendor),
                hex32(slave.product),
                hex32(slave.revision),
                QString::number(slave.inOffset),
                QString::number(slave.inLength),
                QString("%1 / %2").arg(slave.outOffset).arg(slave.outLength)};
            for (int column = 0; column < 8; ++column)
            {
                slaveTable_->setItem(row, column, new QTableWidgetItem(values[column]));
            }
        }

        ioMapTable_->setRowCount(0);
        for (const SlaveInfo &slave : slaves_)
        {
            const int row = ioMapTable_->rowCount();
            ioMapTable_->insertRow(row);
            const std::array<QString, 9> values{
                QString::number(slave.slave),
                slave.type,
                hex32(slave.vendor),
                hex32(slave.product),
                hex32(slave.revision),
                QString("%1 / %2").arg(slave.inOffset).arg(slave.inLength),
                QString("%1 / %2").arg(slave.outOffset).arg(slave.outLength),
                QStringLiteral("-"),
                QStringLiteral("-")};
            for (int column = 0; column < 9; ++column)
            {
                ioMapTable_->setItem(row, column, new QTableWidgetItem(values[column]));
            }
        }

        coeTable_->setRowCount(0);
        coeLog_->setRowCount(0);
        esiPreview_->clear();

        populateOutputTable(outputImage_);
        slaveOutputEdit_->clear();
        slaveInputView_->clear();
        if (!slaves_.empty())
        {
            pdoSlaveCombo_->setCurrentIndex(0);
            sdoSlaveCombo_->setCurrentIndex(0);
            coeSlaveCombo_->setCurrentIndex(0);
        }
    }

    void setConnectedState(const bool connected)
    {
        tabs_->setEnabled(connected);
        groupCombo_->setEnabled(!connected);
        refreshButton_->setEnabled(!connected);
        connectButton_->setText(connected ? "Disconnect" : "Connect");
        connectionLabel_->setText(connected ? ("connected: " + groupName_) : "not connected");
        pdoInfo_->setText(connected ? "Waiting for PDO frames..." : "No frame.");
    }

    // ---- PDO -------------------------------------------------------------
    void refreshPdo()
    {
        if (client_ == nullptr || pausePdo_->isChecked())
        {
            return;
        }

        grcm_pdo_frame frame{};
        const grcm_result rc = grcm_client_pdo_latest(client_, &frame);
        if (rc != GRCM_OK)
        {
            pdoInfo_->setText(QString("No PDO frame (%1).").arg(resultName(rc)));
            return;
        }

        lastFrame_ = frame;
        lastFrameValid_ = true;

        pdoInfo_->setText(QString("seq %1   wkc %2   t=%3 us   in %4 B   out %5 B")
                              .arg(frame.sequence)
                              .arg(frame.wkc)
                              .arg(frame.timestamp_us)
                              .arg(frame.input_length)
                              .arg(frame.output_length));

        const int inputLength = std::min<int>(frame.input_length, static_cast<int>(inputLength_));
        updateInputTable(frame.inputs, inputLength);
        pdoInputMapping_->setPlainText(mappedFields(frame.inputs, inputLength, false));
        refreshOutputMappingValues();

        updateSelectedInput();
        updateIoMapLive();
    }

    void updateSdoSchemaDescription()
    {
        if (!sdoSchemaView_)
        {
            return;
        }

        const int selected =
            sdoSlaveCombo_->currentIndex() < 0 ? -1 : sdoSlaveCombo_->currentData().toInt();
        if (selected < 0 || selected >= static_cast<int>(slaves_.size()))
        {
            sdoSchemaView_->setPlainText("Select a connected slave.");
            return;
        }

        const auto schema = slaveSchemas_.value(slaves_[selected].slave);
        if (schema.isEmpty())
        {
            sdoSchemaView_->setPlainText(
                "Load a schema for this slave using Load Schema on the PDO page.");
            return;
        }

        bool ok = false;
        const uint index = sdoIndex_->text().trimmed().toUInt(&ok, 0);
        if (!ok || index > 65535)
        {
            sdoSchemaView_->setPlainText("Enter a valid object index.");
            return;
        }

        for (const auto &value : schema.value("sdo").toArray())
        {
            const auto field = value.toObject();
            if (field.value("index").toString().toUInt(nullptr, 0) != index ||
                field.value("subindex").toInt() != sdoSub_->value())
            {
                continue;
            }

            QString text =
                QString("%1 — %2:%3\nType: %4 (%5 bits)    Access: %6\n%7")
                    .arg(field.value("field").toString(), field.value("index").toString())
                    .arg(sdoSub_->value())
                    .arg(field.value("type").toString())
                    .arg(field.value("bit_length").toInt())
                    .arg(field.value("access").toString(), field.value("meaning").toString());
            if (field.contains("unit"))
            {
                text += "\nUnit: " + field.value("unit").toString();
            }

            if (field.contains("scale"))
            {
                text += QString("\nScale: %1").arg(field.value("scale").toDouble());
            }

            for (const QString key : {QString("enum"), QString("bit_fields"), QString("states")})
            {
                if (field.contains(key))
                {
                    const auto metadata = field.value(key);
                    text +=
                        "\n" + key + ": " +
                        QString::fromUtf8(
                            metadata.isArray()
                                ? QJsonDocument(metadata.toArray()).toJson(QJsonDocument::Indented)
                                : QJsonDocument(metadata.toObject())
                                      .toJson(QJsonDocument::Indented));
                }
            }

            if (sdoComplete_->isChecked())
            {
                text += "\nComplete access selected: this description covers one subentry, not the "
                        "complete record payload.";
            }

            sdoSchemaView_->setPlainText(text);
            return;
        }

        sdoSchemaView_->setPlainText(
            "No SDO description for this index/subindex in the loaded schema.");
    }

    QJsonObject schemaField(const InputMapping &entry) const
    {
        const auto schema = slaveSchemas_.value(entry.slave);
        const auto fields = schema.value("pdo")
                                .toObject()
                                .value(entry.output ? "output" : "input")
                                .toObject()
                                .value("fields")
                                .toArray();
        for (const auto &value : fields)
        {
            const auto field = value.toObject();
            if (field.value("index").toString().toUInt(nullptr, 0) == entry.index &&
                field.value("subindex").toInt() == entry.subindex)
            {
                return field;
            }
        }

        return {};
    }

    void openGroupSecureRules()
    {
        if (slaves_.empty())
        {
            return;
        }
        const auto &owner = slaves_.front();
        const QString key = QString::fromStdString(
            DexRobot::PdoOutputLimits::deviceKey(owner.vendor, owner.product, owner.revision));
        QJsonArray groupOutputs;
        for (const auto &candidate : slaves_)
        {
            const auto schema = slaveSchemas_.value(candidate.slave);
            const auto output = schema.value("pdo").toObject().value("output").toObject();
            auto fields = output.value("fields").toArray();
            for (const auto &mapping : inputMappings_)
            {
                if (!mapping.output || mapping.slave != candidate.slave)
                {
                    continue;
                }
                const QString index = QString("0x%1").arg(mapping.index, 4, 16, QChar('0'));
                bool found = false;
                for (const auto &value : fields)
                {
                    const auto field = value.toObject();
                    found |= field.value("index").toString().toUInt(nullptr, 0) == mapping.index &&
                             field.value("subindex").toInt() == mapping.subindex;
                }
                if (!found)
                {
                    fields.append(QJsonObject{
                        {"index", index}, {"subindex", int(mapping.subindex)},
                        {"offset_bytes", mapping.bitOffset / 8 - int(candidate.outOffset)},
                        {"bit_length", mapping.bitLength}});
                }
            }
            if (fields.isEmpty())
            {
                continue;
            }
            groupOutputs.append(QJsonObject{
                {"slave", int(candidate.slave)},
                {"device_key", QString::fromStdString(DexRobot::PdoOutputLimits::deviceKey(
                                   candidate.vendor, candidate.product, candidate.revision))},
                {"group_offset_bytes", int(candidate.outOffset)},
                {"size_bytes", int(candidate.outLength)},
                {"fields", fields}});
        }
        SecureRulesDialog dialog(
            key, slaveSchemas_.value(owner.slave), inventoryPath_, owner.slave,
            [this]
            {
                return client_;
            },
            this, groupOutputs);
        dialog.exec();
    }

    void loadSlaveSchema(int slaveNumber, const QString &path)
    {
        QFile file(path);
        auto reject = [this](const QString &reason)
        {
            QMessageBox::warning(this, "Invalid schema", reason);
        };

        if (!file.open(QIODevice::ReadOnly))
        {
            reject(file.errorString());
            return;
        }

        if (file.size() > 4 * 1024 * 1024)
        {
            reject("Schema exceeds 4 MiB.");
            return;
        }

        QJsonParseError error;
        const auto doc = QJsonDocument::fromJson(file.readAll(), &error);
        if (error.error != QJsonParseError::NoError || !doc.isObject())
        {
            reject("Invalid JSON: " + error.errorString());
            return;
        }

        const auto root = doc.object();
        if (root.value("schema_version").toInt() != 1 || root.value("byte_order") != "little" ||
            !root.value("pdo").isObject() || !root.value("sdo").isArray())
        {
            reject("Requires schema_version 1, little byte order, pdo object and sdo array.");
            return;
        }

        const SlaveInfo *slave = nullptr;
        for (const auto &candidate : slaves_)
        {
            if (candidate.slave == slaveNumber)
            {
                slave = &candidate;
            }
        }

        if (!slave)
        {
            return;
        }

        const auto identity = root.value("identity").toObject();
        const QStringList keys{"vendor_id", "product_id", "revision"};
        const quint32 expected[]{slave->vendor, slave->product, slave->revision};
        for (int i = 0; i < 3; ++i)
        {
            bool ok = false;
            const auto number = identity.value(keys[i]).toString().toUInt(&ok, 0);
            if (!ok || number != expected[i])
            {
                reject("Device identity mismatch: " + keys[i]);
                return;
            }
        }

        QMap<QString, int> widths{{"int8", 8},   {"uint8", 8},   {"int16", 16}, {"uint16", 16},
                                  {"int32", 32}, {"uint32", 32}, {"int64", 64}, {"uint64", 64}};
        auto validField = [&widths](const QJsonObject &f)
        {
            bool ok = false;
            const auto index = f.value("index").toString().toUInt(&ok, 0);
            const int sub = f.value("subindex").toInt(-1);
            return ok && index <= 65535 && sub >= 0 && sub <= 255 &&
                   f.value("subindex").toDouble() == sub &&
                   !f.value("field").toString().isEmpty() &&
                   !f.value("meaning").toString().isEmpty() &&
                   widths.contains(f.value("type").toString()) &&
                   widths.value(f.value("type").toString()) == f.value("bit_length").toDouble();
        };

        for (const QString direction : {QString("input"), QString("output")})
        {
            const bool output = direction == "output";
            const auto block = root.value("pdo").toObject().value(direction).toObject();
            const int size = output ? slave->outLength : slave->inLength;
            if (block.value("size_bytes").toDouble(-1) != size || !block.value("fields").isArray())
            {
                reject(direction + " size differs from active slave mapping.");
                return;
            }

            int offset = 0, matched = 0, active = 0;
            QMap<QString, bool> seen;
            for (const auto &entry : inputMappings_)
            {
                if (entry.slave == slaveNumber && entry.output == output)
                {
                    ++active;
                }
            }

            for (const auto &value : block.value("fields").toArray())
            {
                const auto f = value.toObject();
                const QString key = f.value("index").toString().toLower() + ":" +
                                    QString::number(f.value("subindex").toInt());
                if (!validField(f) || seen.contains(key) ||
                    f.value("offset_bytes").toDouble(-1) != offset)
                {
                    reject(direction + " contains invalid, duplicate or non-contiguous fields.");
                    return;
                }

                seen[key] = true;
                bool found = false;
                for (const auto &entry : inputMappings_)
                {
                    if (entry.slave == slaveNumber && entry.output == output &&
                        entry.index == f.value("index").toString().toUInt(nullptr, 0) &&
                        entry.subindex == f.value("subindex").toInt() &&
                        entry.bitLength == f.value("bit_length").toInt() &&
                        entry.bitOffset ==
                            (offset + (output ? slave->outOffset : slave->inOffset)) * 8)
                    {
                        found = true;
                    }
                }

                if (!found)
                {
                    reject("Read CoE info first; schema must match active PDO entries exactly.");
                    return;
                }

                ++matched;
                offset += f.value("bit_length").toInt() / 8;
            }

            if (offset != size || matched != active)
            {
                reject("Incomplete PDO schema.");
                return;
            }
        }

        QMap<QString, bool> sdoSeen;
        for (const auto &value : root.value("sdo").toArray())
        {
            const auto f = value.toObject();
            const auto access = f.value("access").toString();
            const QString key = QString::number(f.value("index").toString().toUInt(nullptr, 0)) +
                                ":" + QString::number(f.value("subindex").toInt());
            if (!validField(f) || (access != "ro" && access != "rw" && access != "wo") ||
                sdoSeen.contains(key))
            {
                reject("Invalid or duplicate SDO description.");
                return;
            }

            sdoSeen[key] = true;
        }

        // Preserve edits while replacing only descriptions.
        QByteArray image;
        QString reason;
        if (!readOutputTable(image, reason))
        {
            image = outputImage_;
        }

        slaveSchemas_[slaveNumber] = root;
        updateSdoSchemaDescription();
        populateOutputTable(image);
        if (lastFrameValid_)
        {
            updateInputTable(lastFrame_.inputs, lastFrame_.input_length);
        }

        resizePdoColumns();
        statusBar()->showMessage(QString("Loaded schema for slave %1 (%2 SDO descriptions)")
                                     .arg(slaveNumber)
                                     .arg(root.value("sdo").toArray().size()),
                                 5000);
    }

    bool pdoSlaveSelected(int slave) const
    {
        for (int row = 0; row < pdoNodes_->rowCount(); ++row)
        {
            for (int column = 0; column < pdoNodes_->columnCount(); ++column)
            {
                const auto *item = pdoNodes_->item(row, column);
                if (item && item->data(Qt::UserRole).toInt() == slave)
                {
                    return item->isSelected() && !pdoNodes_->isRowHidden(row);
                }
            }
        }

        return false;
    }

    quint64 selectedPdoMask() const
    {
        quint64 mask = 0;
        for (const auto &slave : slaves_)
        {
            if (slave.slave >= 1 && slave.slave <= 64 && pdoSlaveSelected(slave.slave))
            {
                mask |= quint64{1} << (slave.slave - 1);
            }
        }

        return mask;
    }

    void resizePdoColumns()
    {
        pdoInputTable_->resizeColumnsToContents();
        pdoOutputTable_->resizeColumnsToContents();
    }

    void refreshDriveReadback()
    {
        if (!driveReadback_)
        {
            return;
        }

        QStringList reports;
        for (const auto &slave : slaves_)
        {
            if (pdoSlaveSelected(slave.slave))
            {
                reports << driveReadbacks_.value(
                    slave.slave, QString("Slave %1: no SDO readback yet. Select this slave in CoE "
                                         "/ IO Map and click Read CoE info.")
                                     .arg(slave.slave));
            }
        }

        if (reports.isEmpty())
        {
            reports << "No visible slave selected.";
        }

        const QString text = reports.join("\n\n");
        if (driveReadback_->toPlainText() != text)
        {
            driveReadback_->setPlainText(text);
        }
    }

    void applyPdoSelection()
    {
        if (!pdoInputTable_ || !pdoOutputTable_)
        {
            return;
        }

        refreshDriveReadback();
        int row = 0;
        for (const auto &entry : inputMappings_)
        {
            if (!entry.output)
            {
                if (row < pdoInputTable_->rowCount())
                {
                    pdoInputTable_->setRowHidden(row, !pdoSlaveSelected(entry.slave));
                }

                ++row;
            }
        }

        for (int i = 0; i < static_cast<int>(outputRows_.size()); ++i)
        {
            pdoOutputTable_->setRowHidden(i, !pdoSlaveSelected(outputRows_[i].slave));
        }

        if (lastFrameValid_)
        {
            pdoInputMapping_->setPlainText(
                mappedFields(lastFrame_.inputs, lastFrame_.input_length, false));
        }
    }

    int selectedSlaveIndex() const
    {
        if (pdoSlaveCombo_ == nullptr)
        {
            return -1;
        }

        const int index = pdoSlaveCombo_->currentData().toInt();
        return index >= 0 && index < static_cast<int>(slaves_.size()) ? index : -1;
    }

    void updateSelectedInput()
    {
        const int index = selectedSlaveIndex();
        if (index < 0)
        {
            slaveInputView_->clear();
            return;
        }

        const SlaveInfo &slave = slaves_[index];
        if (lastFrameValid_ && slave.inOffset + slave.inLength <= lastFrame_.input_length)
        {
            slaveInputView_->setPlainText(
                toHex(lastFrame_.inputs + slave.inOffset, slave.inLength));
        }
        else
        {
            slaveInputView_->clear();
        }
    }

    void updateSelectedOutput()
    {
        const int index = selectedSlaveIndex();
        if (index < 0)
        {
            slaveOutputEdit_->clear();
            return;
        }

        const SlaveInfo &slave = slaves_[index];
        if (slave.outOffset + slave.outLength <= outputImage_.size())
        {
            slaveOutputEdit_->setPlainText(
                toHex(outputImage_.mid(slave.outOffset, slave.outLength)));
        }
        else
        {
            slaveOutputEdit_->clear();
        }
    }

    void updateSelectedSlaveView()
    {
        updateSelectedInput();
        updateSelectedOutput();
        refreshDriveReadback();
    }

    bool parseFullOutput(QByteArray &out)
    {
        QString error;
        if (!readOutputTable(out, error))
        {
            QMessageBox::warning(this, "Invalid hex", error);
            return false;
        }

        if (out.size() > outputLength_)
        {
            QMessageBox::warning(this, "Invalid output",
                                 QString("Output image is %1 bytes; the group output is %2 bytes.")
                                     .arg(out.size())
                                     .arg(outputLength_));
            return false;
        }

        if (out.size() < outputLength_)
        {
            out.append(QByteArray(outputLength_ - out.size(), '\0'));
        }

        outputImage_ = out;
        return true;
    }

    void sendFullOutput()
    {
        if (client_ == nullptr)
        {
            return;
        }

        QByteArray output;
        if (!parseFullOutput(output))
        {
            return;
        }

        const quint64 mask = selectedPdoMask();
        if (mask == 0)
        {
            statusBar()->showMessage("Check at least one slave to send outputs.", 4000);
            return;
        }

        grcm_pdo_output command{};
        command.slave_mask = mask;
        command.output_length = static_cast<uint16_t>(output.size());
        std::memcpy(command.outputs, output.constData(), output.size());

        uint64_t token = 0;
        const grcm_result rc = grcm_client_pdo_write_tracked(client_, &command, &token);
        if (rc == GRCM_OK)
        {
            watchOutputResult(token);
        }

        if (rc != GRCM_OK)
        {
            statusBar()->showMessage(QString("PDO write failed: %1").arg(resultName(rc)), 5000);
            return;
        }

        populateOutputTable(output);
        statusBar()->showMessage(
            QString("Queued %1 PDO output bytes (mask %2); awaiting service acceptance.")
                .arg(output.size())
                .arg(hex32(static_cast<quint32>(mask))),
            3000);
    }

    void watchOutputResult(uint64_t token)
    {
        auto *timer = new QTimer(this);
        timer->setInterval(20);
        const auto connection = client_;
        auto elapsed = std::make_shared<int>(0);
        connect(
            timer, &QTimer::timeout, this,
            [this, timer, token, connection, elapsed]
            {
                grcm_pdo_write_result result{};
                if (client_ != connection || !client_ ||
                    grcm_client_pdo_write_result(client_, token, &result) != GRCM_OK)
                {
                    timer->stop();
                    timer->deleteLater();
                    return;
                }

                *elapsed += 20;
                if (!result.status && *elapsed < 5000)
                {
                    return;
                }

                timer->stop();
                timer->deleteLater();
                if (result.status == 1)
                {
                    statusBar()->showMessage(QString("PDO command %1 accepted (rules version %2).")
                                                 .arg(token)
                                                 .arg(result.rules_version),
                                             5000);
                }
                else if (result.status == 2)
                {
                    const QString why = result.rule == UINT32_MAX
                                            ? "invalid/incomplete output image or slave mask"
                                            : QString("rule %1 failed").arg(result.rule + 1);
                    QMessageBox::warning(
                        this, "PDO output rejected",
                        QString("Command %1 rejected for slave %2: %3. No bytes from this command "
                                "were applied. Rules version: %4.\nProposed group image: %5")
                            .arg(token)
                            .arg(result.slave)
                            .arg(why)
                            .arg(result.rules_version)
                            .arg(QString::fromLatin1(
                                QByteArray(reinterpret_cast<const char *>(result.outputs),
                                           int(result.output_length))
                                    .toHex(' '))));
                }
                else
                {
                    statusBar()->showMessage("PDO acceptance result expired or timed out; device "
                                             "acceptance is unconfirmed.",
                                             10000);
                }
            });

        timer->start();
    }

    void loadSelectedSlice()
    {
        const int index = selectedSlaveIndex();
        if (index < 0)
        {
            return;
        }

        QByteArray full;
        if (!parseFullOutput(full))
        {
            return;
        }

        const SlaveInfo &slave = slaves_[index];
        if (slave.outOffset + slave.outLength > full.size())
        {
            statusBar()->showMessage("Selected slave slice is out of range.", 4000);
            return;
        }

        slaveOutputEdit_->setPlainText(toHex(full.mid(slave.outOffset, slave.outLength)));
    }

    void sendSelectedSlave()
    {
        if (client_ == nullptr)
        {
            return;
        }

        const int index = selectedSlaveIndex();
        if (index < 0)
        {
            return;
        }

        const SlaveInfo &slave = slaves_[index];
        if (slave.slave == 0)
        {
            statusBar()->showMessage("Selected slave has an invalid index.", 4000);
            return;
        }

        if (slave.outLength == 0)
        {
            statusBar()->showMessage("Selected slave has no output slice.", 4000);
            return;
        }

        QByteArray slice;
        QString error;
        if (!parseHex(slaveOutputEdit_->toPlainText(), slice, error))
        {
            QMessageBox::warning(this, "Invalid hex", error);
            return;
        }

        if (slice.size() > slave.outLength)
        {
            QMessageBox::warning(
                this, "Invalid output",
                QString("Selected slave expects at most %1 bytes.").arg(slave.outLength));
            return;
        }

        if (slice.size() < slave.outLength)
        {
            slice.append(QByteArray(slave.outLength - slice.size(), '\0'));
        }

        QByteArray full;
        if (!parseFullOutput(full))
        {
            return;
        }

        if (slave.outOffset + slave.outLength > full.size())
        {
            statusBar()->showMessage("Selected slave slice is out of range.", 4000);
            return;
        }

        std::memcpy(full.data() + slave.outOffset, slice.constData(), slave.outLength);
        outputImage_ = full;
        populateOutputTable(full);

        grcm_pdo_output command{};
        command.slave_mask = quint64{1} << (slave.slave - 1);
        command.output_length = static_cast<uint16_t>(full.size());
        std::memcpy(command.outputs, full.constData(), full.size());

        uint64_t token = 0;
        const grcm_result rc = grcm_client_pdo_write_tracked(client_, &command, &token);
        if (rc == GRCM_OK)
        {
            watchOutputResult(token);
        }

        if (rc != GRCM_OK)
        {
            statusBar()->showMessage(QString("PDO write failed: %1").arg(resultName(rc)), 5000);
            return;
        }

        statusBar()->showMessage(
            QString("Queued slave %1 output slice (%2 bytes); awaiting service acceptance.")
                .arg(slave.slave)
                .arg(slave.outLength),
            3000);
    }

    // ---- SDO -------------------------------------------------------------
    void startSdo()
    {
        if (client_ == nullptr || sdoRunning_)
        {
            return;
        }

        if (sdoThread_ != nullptr)
        {
            sdoThread_->wait();
            delete sdoThread_;
            sdoThread_ = nullptr;
        }

        const int slaveIndex = sdoSlaveCombo_->currentData().toInt();
        if (slaveIndex < 0 || slaveIndex >= static_cast<int>(slaves_.size()))
        {
            return;
        }

        bool indexOk = false;
        const uint index = sdoIndex_->text().trimmed().toUInt(&indexOk, 0);
        if (!indexOk || index > 0xFFFF)
        {
            QMessageBox::warning(this, "Invalid index", "SDO index must be 0..0xFFFF.");
            return;
        }

        grcm_sdo_request request{};
        request.slave = slaves_[slaveIndex].slave;
        request.index = static_cast<uint16_t>(index);
        request.subindex = static_cast<uint8_t>(sdoSub_->value());
        request.read = static_cast<uint8_t>(sdoMode_->currentData().toInt());
        request.complete_access = sdoComplete_->isChecked() ? 1 : 0;

        if (request.read == 0)
        {
            QByteArray data;
            QString error;
            if (!parseHex(sdoDataEdit_->toPlainText(), data, error))
            {
                QMessageBox::warning(this, "Invalid hex", error);
                return;
            }

            if (data.size() > static_cast<int>(GRCM_MAX_SDO_DATA_BYTES))
            {
                QMessageBox::warning(
                    this, "Invalid data",
                    QString("SDO data is limited to %1 bytes.").arg(GRCM_MAX_SDO_DATA_BYTES));
                return;
            }

            request.data_length = static_cast<uint16_t>(data.size());
            std::memcpy(request.data, data.constData(), data.size());
        }

        const uint32_t timeout = static_cast<uint32_t>(sdoTimeout_->value());

        sdoRunning_ = true;
        sdoGo_->setEnabled(false);
        coeReadButton_->setEnabled(false);
        sdoStatusLabel_->setText("Transfer in progress...");

        sdoThread_ = new TaskThread(
            [this, request, timeout]
            {
                grcm_sdo_response response{};
                const grcm_result rc =
                    grcm_client_sdo_transfer(client_, &request, &response, timeout);

                QTimer::singleShot(0, this,
                                   [this, rc, request, response]
                                   {
                                       onSdoDone(rc, request, response);
                                   });
            });

        sdoThread_->start();
    }

    void onSdoDone(const grcm_result rc, const grcm_sdo_request &request,
                   const grcm_sdo_response &response)
    {
        sdoRunning_ = false;
        sdoGo_->setEnabled(true);
        coeReadButton_->setEnabled(true);

        const QString object = QString("0x%1:%2")
                                   .arg(static_cast<uint>(request.index), 4, 16, QChar('0'))
                                   .arg(request.subindex);

        if (rc != GRCM_OK)
        {
            sdoStatusLabel_->setText(QString("Transfer failed: %1").arg(resultName(rc)));
            sdoResultView_->clear();
            appendCoeLog(request.slave, object, resultName(rc));
            return;
        }

        sdoStatusLabel_->setText(QString("status=%1  native=%2  slave=%3  index=0x%4:%5  "
                                         "length=%6")
                                     .arg(response.status)
                                     .arg(response.native_code)
                                     .arg(response.slave)
                                     .arg(static_cast<uint>(response.index), 4, 16, QChar('0'))
                                     .arg(response.subindex)
                                     .arg(response.data_length));

        sdoResultView_->setPlainText(toHex(response.data, response.data_length));

        if (response.status == 1)
        {
            appendCoeLog(request.slave, object, toHex(response.data, response.data_length));
        }
        else
        {
            appendCoeLog(request.slave, object,
                         QString("abort native=%1").arg(response.native_code));
        }
    }

    void appendCoeLog(const quint16 slave, const QString &object, const QString &result)
    {
        if (coeLog_ == nullptr)
        {
            return;
        }

        const int row = coeLog_->rowCount();
        coeLog_->insertRow(row);
        coeLog_->setItem(row, 0,
                         new QTableWidgetItem(QTime::currentTime().toString("HH:mm:ss.zzz")));
        coeLog_->setItem(row, 1, new QTableWidgetItem(QString::number(slave)));
        coeLog_->setItem(row, 2, new QTableWidgetItem(object));
        coeLog_->setItem(row, 3, new QTableWidgetItem(result));

        while (coeLog_->rowCount() > 1000)
        {
            coeLog_->removeRow(0);
        }

        coeLog_->scrollToBottom();
    }

    void readCoeInfo()
    {
        if (client_ == nullptr || sdoRunning_)
        {
            return;
        }

        const int slaveIndex = coeSlaveCombo_->currentData().toInt();
        if (slaveIndex < 0 || slaveIndex >= static_cast<int>(slaves_.size()))
        {
            return;
        }

        if (sdoThread_ != nullptr)
        {
            sdoThread_->wait();
            delete sdoThread_;
            sdoThread_ = nullptr;
        }

        const quint16 slave = slaves_[slaveIndex].slave;
        const uint32_t timeout = static_cast<uint32_t>(sdoTimeout_->value());

        std::vector<grcm_sdo_request> requests;
        QStringList labels;
        for (const auto &value : slaveSchemas_.value(slave).value("sdo").toArray())
        {
            grcm_sdo_request request{};
            request.slave = slave;
            const auto field = value.toObject();
            if (field.value("access").toString() == "wo" || field.value("deprecated").toBool())
            {
                continue;
            }

            request.index = field.value("index").toString().toUInt(nullptr, 0);
            request.subindex = field.value("subindex").toInt();
            labels << QString("%1:%2 %3")
                          .arg(field.value("index").toString())
                          .arg(request.subindex)
                          .arg(field.value("field").toString());
            request.read = 1;
            requests.push_back(request);
        }

        sdoRunning_ = true;
        coeReadButton_->setEnabled(false);
        sdoGo_->setEnabled(false);
        sdoStatusLabel_->setText("Reading CoE information...");
        coeSlaveCombo_->setEnabled(false);

        const auto mappingSlaves = slaves_;
        sdoThread_ = new TaskThread(
            [this, requests, labels, slave, timeout, mappingSlaves]
            {
                std::vector<CoeResult> results;
                results.reserve(requests.size());
                for (const grcm_sdo_request &request : requests)
                {
                    CoeResult result;
                    result.rc =
                        grcm_client_sdo_transfer(client_, &request, &result.response, timeout);
                    results.push_back(result);
                }

                std::vector<InputMapping> mappings;
                for (const auto &device : mappingSlaves)
                {
                    auto read = [this, timeout, &device](uint16_t index, uint8_t sub, int bytes,
                                                         uint32_t &value)
                    {
                        grcm_sdo_request request{};
                        request.slave = device.slave;
                        request.index = index;
                        request.subindex = sub;
                        request.read = 1;
                        grcm_sdo_response response{};
                        if (grcm_client_sdo_transfer(client_, &request, &response, timeout) !=
                                GRCM_OK ||
                            response.status != 1 || response.data_length < bytes)
                        {
                            return false;
                        }

                        value = 0;
                        for (int i = 0; i < bytes; ++i)
                        {
                            value |= uint32_t(response.data[i]) << (8 * i);
                        }

                        return true;
                    };

                    for (bool output : {false, true})
                    {
                        const uint16_t assignmentIndex = output ? 0x1C12 : 0x1C13;
                        uint32_t assignments = 0;
                        bool valid = read(assignmentIndex, 0, 1, assignments);
                        int bit = (output ? device.outOffset : device.inOffset) * 8;
                        std::vector<InputMapping> deviceMap;
                        for (uint32_t a = 1; valid && a <= assignments; ++a)
                        {
                            uint32_t object = 0, entries = 0;
                            valid =
                                read(assignmentIndex, a, 2, object) && read(object, 0, 1, entries);
                            for (uint32_t e = 1; valid && e <= entries; ++e)
                            {
                                uint32_t entry = 0;
                                valid = read(object, e, 4, entry);
                                if (!valid)
                                {
                                    break;
                                }

                                const int bits = entry & 0xff;
                                deviceMap.push_back({device.slave, output, bit, bits,
                                                     uint16_t(entry >> 16), uint8_t(entry >> 8)});
                                bit += bits;
                            }
                        }

                        if (valid && bit == (output ? device.outOffset + device.outLength
                                                    : device.inOffset + device.inLength) *
                                                8)
                        {
                            mappings.insert(mappings.end(), deviceMap.begin(), deviceMap.end());
                        }
                    }
                }

                QTimer::singleShot(
                    0, this,
                    [this, slave, labels, results, mappings]
                    {
                        inputMappings_ = mappings;
                        updateOutputMapping();
                        QString report = "Active PDO mapping read from device (SDO)\n";
                        for (const auto &entry : mappings)
                        {
                            report += QString("Slave %1 %2 0x%3:%4 [%5 bits] group bit offset %6\n")
                                          .arg(entry.slave)
                                          .arg(entry.output ? "RxPDO" : "TxPDO")
                                          .arg(entry.index, 4, 16, QChar('0'))
                                          .arg(entry.subindex, 2, 16, QChar('0'))
                                          .arg(entry.bitLength)
                                          .arg(entry.bitOffset);
                        }

                        mappingReport_->setPlainText(report);
                        onCoeDone(slave, labels, results);
                    });
            });

        sdoThread_->start();
    }

    void onCoeDone(const quint16 slave, const QStringList &labels,
                   const std::vector<CoeResult> &results)
    {
        coeSlaveCombo_->setEnabled(true);
        sdoRunning_ = false;
        coeReadButton_->setEnabled(true);
        sdoGo_->setEnabled(true);

        QString diagnostics = QString("Device SDO readback — slave %1 — %2\n")
                                  .arg(slave)
                                  .arg(QTime::currentTime().toString("HH:mm:ss"));
        const int count =
            std::min<int>(static_cast<int>(results.size()), static_cast<int>(labels.size()));

        coeTable_->setRowCount(count);
        if (count == 0)
        {
            diagnostics += "No readable SDO entries in loaded schema. PDO mapping discovery "
                           "completed independently.\n";
        }

        for (int row = 0; row < count; ++row)
        {
            const CoeResult &result = results[row];
            QString value;

            if (result.rc != GRCM_OK)
            {
                value = resultName(result.rc);
            }
            else if (result.response.status != 1)
            {
                value = QString("SDO abort native=%1").arg(result.response.native_code);
            }
            else
            {
                value = toHex(result.response.data, result.response.data_length);
                if (value.isEmpty())
                {
                    value = "(empty)";
                }
            }

            coeTable_->setItem(row, 0, new QTableWidgetItem(labels[row]));
            coeTable_->setItem(row, 1, new QTableWidgetItem(value));
            appendCoeLog(slave, labels[row], value);
            diagnostics += QString("%1: %2\n").arg(labels[row], value);
        }

        driveReadbacks_[slave] = diagnostics;
        refreshDriveReadback();
        sdoStatusLabel_->setText(
            QString("Read %1 CoE object(s) from slave %2.").arg(count).arg(slave));
    }

    void exportEsi()
    {
        if (client_ == nullptr)
        {
            return;
        }

        const QString directory =
            QFileDialog::getExistingDirectory(this, "Export ESI XML from IO map", QDir::homePath());
        if (directory.isEmpty())
        {
            return;
        }

        size_t fileCount = 0;
        const grcm_result rc =
            grcm_client_export_esi_xml(client_, directory.toUtf8().constData(), &fileCount);

        if (rc != GRCM_OK)
        {
            QMessageBox::warning(
                this, "ESI export failed",
                QString("grcm_client_export_esi_xml failed: %1").arg(resultName(rc)));
            return;
        }

        statusBar()->showMessage(
            QString("Wrote %1 ESI XML file(s) to %2").arg(fileCount).arg(directory), 8000);
    }

    void previewEsi()
    {
        if (client_ == nullptr)
        {
            return;
        }

        const int slaveIndex = coeSlaveCombo_->currentData().toInt();
        if (slaveIndex < 0 || slaveIndex >= static_cast<int>(slaves_.size()))
        {
            return;
        }

        char *xml = nullptr;
        size_t size = 0;
        const grcm_result rc =
            grcm_client_export_slave_esi_xml(client_, slaves_[slaveIndex].slave, &xml, &size);

        if (rc != GRCM_OK || xml == nullptr)
        {
            QMessageBox::warning(
                this, "ESI preview failed",
                QString("grcm_client_export_slave_esi_xml failed: %1").arg(resultName(rc)));
            grcm_client_free(xml);
            return;
        }

        esiDock_->show();
        esiDock_->raise();
        esiPreview_->setPlainText(QString::fromUtf8(xml, static_cast<int>(size)));
        grcm_client_free(xml);
    }

    void updateInputTable(const uint8_t *data, int length)
    {
        int row = 0;
        for (const auto &entry : inputMappings_)
        {
            if (entry.output)
            {
                continue;
            }

            if (row >= pdoInputTable_->rowCount())
            {
                pdoInputTable_->insertRow(row);
            }

            const auto definition = schemaField(entry);
            const QString name =
                definition.value("field").toString(QString("0x%1:%2")
                                                       .arg(entry.index, 4, 16, QChar('0'))
                                                       .arg(entry.subindex, 2, 16, QChar('0')));
            const QString meaning = definition.value("meaning").toString();
            QString bytes = "Unavailable";
            if (entry.bitOffset + entry.bitLength <= length * 8)
            {
                QByteArray field((entry.bitLength + 7) / 8, '\0');
                for (int bit = 0; bit < entry.bitLength; ++bit)
                {
                    if (data[(entry.bitOffset + bit) / 8] & (1u << ((entry.bitOffset + bit) % 8)))
                    {
                        field[bit / 8] = char(uint8_t(field[bit / 8]) | (1u << (bit % 8)));
                    }
                }

                bytes = toHex(field);
            }

            const QStringList cells{name,
                                    QString("0x%1:%2")
                                        .arg(entry.index, 4, 16, QChar('0'))
                                        .arg(entry.subindex, 2, 16, QChar('0')),
                                    bytes, meaning};
            for (int column = 0; column < 4; ++column)
            {
                auto *item = pdoInputTable_->item(row, column);
                if (!item)
                {
                    item = new QTableWidgetItem;
                    pdoInputTable_->setItem(row, column, item);
                }

                if (item->text() != cells[column])
                {
                    item->setText(cells[column]);
                }

                item->setToolTip(
                    QString("Slave %1; %2 bits").arg(entry.slave).arg(entry.bitLength));
                if (column < 2)
                {
                    QFont font = item->font();
                    font.setBold(true);
                    item->setFont(font);
                }
            }

            ++row;
        }

        pdoInputTable_->setRowCount(row);
        applyPdoSelection();
    }

    void updateOutputMapping()
    {
        populateOutputTable(outputImage_);
        if (lastFrameValid_)
        {
            updateInputTable(lastFrame_.inputs, lastFrame_.input_length);
        }

        resizePdoColumns();
    }

    void populateOutputTable(const QByteArray &bytes)
    {
        const QSignalBlocker blocker(pdoOutputTable_);
        pdoOutputTable_->setRowCount(0);
        outputRows_.clear();
        for (const auto &entry : inputMappings_)
        {
            if (!entry.output)
            {
                continue;
            }

            const int row = pdoOutputTable_->rowCount();
            pdoOutputTable_->insertRow(row);
            outputRows_.push_back(entry);
            auto *header = new QTableWidgetItem(QString("Slave %1 0x%2:%3")
                                                    .arg(entry.slave)
                                                    .arg(entry.index, 4, 16, QChar('0'))
                                                    .arg(entry.subindex, 2, 16, QChar('0')));
            QFont rowFont = pdoOutputTable_->font();
            rowFont.setBold(true);
            header->setFont(rowFont);
            header->setFlags(Qt::ItemIsEnabled);
            pdoOutputTable_->setVerticalHeaderItem(row, header);
            QByteArray field((entry.bitLength + 7) / 8, '\0');
            for (int bit = 0; bit < entry.bitLength; ++bit)
            {
                const int source = entry.bitOffset + bit;
                if (source / 8 < bytes.size() &&
                    (uint8_t(bytes[source / 8]) & (1u << (source % 8))))
                {
                    field[bit / 8] = char(uint8_t(field[bit / 8]) | (1u << (bit % 8)));
                }
            }

            pdoOutputTable_->setItem(row, 2, new QTableWidgetItem(toHex(field)));
            const auto definition = schemaField(entry);
            const QString name =
                definition.value("field").toString(QString("0x%1:%2")
                                                       .arg(entry.index, 4, 16, QChar('0'))
                                                       .arg(entry.subindex, 2, 16, QChar('0')));
            auto *comment = new QTableWidgetItem(definition.value("meaning").toString());
            comment->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
            pdoOutputTable_->setItem(row, 3, comment);
            auto *object = new QTableWidgetItem(name);
            auto *index = new QTableWidgetItem(QString("0x%1:%2")
                                                   .arg(entry.index, 4, 16, QChar('0'))
                                                   .arg(entry.subindex, 2, 16, QChar('0')));
            index->setFont(rowFont);
            index->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
            index->setToolTip(QString("Slave %1").arg(entry.slave));
            object->setToolTip(QString("Slave %1").arg(entry.slave));
            pdoOutputTable_->setItem(row, 1, index);
            object->setFont(rowFont);
            object->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
            pdoOutputTable_->setItem(row, 0, object);
            pdoOutputTable_->item(row, 2)->setToolTip(
                QString("%1 bits; little-endian hexadecimal bytes").arg(entry.bitLength));
        }

        resizePdoColumns();
        applyPdoSelection();
        refreshOutputMappingValues();
    }

    void refreshOutputMappingValues()
    {
        QByteArray bytes;
        QString error;
        QString text = readOutputTable(bytes, error)
                           ? mappedFields(reinterpret_cast<const uint8_t *>(bytes.constData()),
                                          bytes.size(), true)
                           : error;
        if (lastFrameValid_)
        {
            QString latest = mappedFields(lastFrame_.outputs, lastFrame_.output_length, true);
            latest.replace("editor values", "master applied image; not device SDO readback");
            text += "\n" + latest;
        }

        pdoOutputMapping_->setPlainText(text);
    }

    bool readOutputTable(QByteArray &bytes, QString &error)
    {
        if (outputRows_.empty())
        {
            error = "Active RxPDO mapping unavailable. Read CoE info first.";
            return false;
        }

        bytes = outputImage_;
        bytes.resize(outputLength_);
        for (int row = 0; row < static_cast<int>(outputRows_.size()); ++row)
        {
            const auto &entry = outputRows_[row];
            QByteArray field;
            if (!parseHex(pdoOutputTable_->item(row, 2)->text(), field, error))
            {
                return false;
            }

            if (field.size() != (entry.bitLength + 7) / 8 ||
                entry.bitOffset + entry.bitLength > bytes.size() * 8 ||
                (entry.bitLength % 8 && (uint8_t(field.back()) >> (entry.bitLength % 8))))
            {
                error = QString("Row %1 requires exactly %2 bits of hex bytes.")
                            .arg(row + 1)
                            .arg(entry.bitLength);
                return false;
            }

            for (int bit = 0; bit < entry.bitLength; ++bit)
            {
                const int target = entry.bitOffset + bit;
                unsigned value = uint8_t(bytes[target / 8]);
                value &= ~(1u << (target % 8));
                if (uint8_t(field[bit / 8]) & (1u << (bit % 8)))
                {
                    value |= 1u << (target % 8);
                }

                bytes[target / 8] = char(value);
            }
        }

        return true;
    }

    QString mappedFields(const uint8_t *data, int length, bool output) const
    {
        QString text = output ? "Active RxPDO mapping (editor values, hexadecimal):\n"
                              : "Active TxPDO mapping (raw field values, hexadecimal):\n";
        if (inputMappings_.empty())
        {
            return text + "Mapping unavailable; use Read CoE info to retry.";
        }

        for (const auto &entry : inputMappings_)
        {
            if (!pdoSlaveSelected(entry.slave) || entry.output != output)
            {
                continue;
            }

            if (entry.bitOffset + entry.bitLength > length * 8)
            {
                continue;
            }

            QByteArray value((entry.bitLength + 7) / 8, '\0');
            for (int b = 0; b < entry.bitLength; ++b)
            {
                if (data[(entry.bitOffset + b) / 8] & (1u << ((entry.bitOffset + b) % 8)))
                {
                    value[b / 8] = char(uint8_t(value[b / 8]) | (1u << (b % 8)));
                }
            }

            text += QString("Slave %1  0x%2:%3  [%4 bits]  %5\n")
                        .arg(entry.slave)
                        .arg(entry.index, 4, 16, QChar('0'))
                        .arg(entry.subindex, 2, 16, QChar('0'))
                        .arg(entry.bitLength)
                        .arg(entry.index == 0 ? "(padding)" : toHex(value));
        }

        return text;
    }

    void updateIoMapLive()
    {
        if (ioMapTable_ == nullptr || !lastFrameValid_)
        {
            return;
        }

        const int rows = std::min<int>(static_cast<int>(slaves_.size()), ioMapTable_->rowCount());

        for (int row = 0; row < rows; ++row)
        {
            const SlaveInfo &slave = slaves_[row];

            QString input = slave.inLength == 0 ? "(no PDO data)" : "(unavailable)";
            if (slave.inLength > 0 && slave.inOffset + slave.inLength <= lastFrame_.input_length)
            {
                input = compactHex(lastFrame_.inputs + slave.inOffset, slave.inLength);
            }

            QString output = slave.outLength == 0 ? "(no PDO data)" : "(unavailable)";
            if (slave.outLength > 0 &&
                slave.outOffset + slave.outLength <= lastFrame_.output_length)
            {
                output = compactHex(lastFrame_.outputs + slave.outOffset, slave.outLength);
            }

            if (ioMapTable_->item(row, 7) != nullptr)
            {
                ioMapTable_->item(row, 7)->setText(input);
            }

            if (ioMapTable_->item(row, 8) != nullptr)
            {
                ioMapTable_->item(row, 8)->setText(output);
            }
        }
    }

    // ---- lifecycle -------------------------------------------------------
    void closeEvent(QCloseEvent *event) override
    {
        if (pollTimer_ != nullptr)
        {
            pollTimer_->stop();
        }

        disconnectGroup();
        QMainWindow::closeEvent(event);
    }

    grcm_client_t *client_ = nullptr;
    QString groupName_;

    QComboBox *groupCombo_ = nullptr;
    QPushButton *refreshButton_ = nullptr;
    QPushButton *connectButton_ = nullptr;
    QLabel *connectionLabel_ = nullptr;
    QTabWidget *tabs_ = nullptr;

    QLabel *pdoInfo_ = nullptr;
    QCheckBox *pausePdo_ = nullptr;
    QTableWidget *pdoInputTable_ = nullptr;
    QPlainTextEdit *pdoInputMapping_ = nullptr;
    QPlainTextEdit *driveReadback_ = nullptr;
    QMap<int, QString> driveReadbacks_;
    QPlainTextEdit *pdoOutputMapping_ = nullptr;
    QTableWidget *pdoOutputTable_ = nullptr;
    std::vector<InputMapping> outputRows_;
    QString inventoryPath_;
    QMap<int, QJsonObject> slaveSchemas_;
    QTableWidget *pdoNodes_ = nullptr;
    QGridLayout *slaveChecksLayout_ = nullptr;
    QList<QCheckBox *> slaveChecks_;
    QGroupBox *outputGroup_ = nullptr;
    QComboBox *pdoSlaveCombo_ = nullptr;
    QPlainTextEdit *slaveInputView_ = nullptr;
    QPlainTextEdit *slaveOutputEdit_ = nullptr;
    QTimer *pollTimer_ = nullptr;

    QPlainTextEdit *sdoSchemaView_ = nullptr;
    QComboBox *sdoSlaveCombo_ = nullptr;
    QLineEdit *sdoIndex_ = nullptr;
    QSpinBox *sdoSub_ = nullptr;
    QComboBox *sdoMode_ = nullptr;
    QCheckBox *sdoComplete_ = nullptr;
    QSpinBox *sdoTimeout_ = nullptr;
    QPlainTextEdit *sdoDataEdit_ = nullptr;
    QPushButton *sdoGo_ = nullptr;
    QLabel *sdoStatusLabel_ = nullptr;
    QPlainTextEdit *sdoResultView_ = nullptr;

    QComboBox *coeSlaveCombo_ = nullptr;
    QPushButton *coeReadButton_ = nullptr;
    QTableWidget *ioMapTable_ = nullptr;
    QTableWidget *coeTable_ = nullptr;
    QTableWidget *coeLog_ = nullptr;
    QPlainTextEdit *mappingReport_ = nullptr;
    std::vector<InputMapping> inputMappings_;
    QDockWidget *esiDock_ = nullptr;
    QPlainTextEdit *esiPreview_ = nullptr;

    QPlainTextEdit *descriptorView_ = nullptr;
    QTableWidget *slaveTable_ = nullptr;

    std::vector<SlaveInfo> slaves_;
    grcm_pdo_frame lastFrame_{};
    bool lastFrameValid_ = false;
    quint16 inputLength_ = 0;
    quint16 outputLength_ = 0;
    QByteArray outputImage_;

    QThread *sdoThread_ = nullptr;
    bool sdoRunning_ = false;
};

} // namespace

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    app.setWindowIcon(QIcon(":/dexrobot/icon.png"));
    app.setApplicationName("GCM CLI Console");

    CliConsoleWindow window;
    window.show();
    if (app.arguments().contains("--smoke-test"))
    {
        QTimer::singleShot(250, &app, &QApplication::quit);
    }

    return app.exec();
}
