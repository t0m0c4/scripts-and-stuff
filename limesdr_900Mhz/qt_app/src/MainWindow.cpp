#include "MainWindow.h"

#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QDoubleSpinBox>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QMimeData>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QSettings>
#include <QSlider>
#include <QSpinBox>
#include <QStatusBar>
#include <QStyle>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace tv900 {

namespace {
constexpr double kDevStepsMHz[] = {1.0, 1.5, 2.0, 2.5, 3.0, 4.0, 5.0, 6.0};
constexpr double kAudioFreqOptionsMHz[] = {5.5, 6.0, 4.5, 0.0};
} // namespace

MainWindow::MainWindow(QWidget* parent) : QMainWindow(parent) {
    engine_ = new LimeTxEngine(this);

    setWindowTitle("LimeTV 900 — Analog WBFM CRT Transmitter");
    setMinimumSize(980, 680);
    setAcceptDrops(true);

    buildUi();
    applyDarkTheme();

    connect(engine_, &LimeTxEngine::previewFrameReady, this, &MainWindow::onPreviewFrame);
    connect(engine_, &LimeTxEngine::statsUpdated, this, &MainWindow::onStatsUpdated);
    connect(engine_, &LimeTxEngine::logMessage, this, &MainWindow::onLogMessage);
    connect(engine_, &LimeTxEngine::errorOccurred, this, &MainWindow::onErrorOccurred);
    connect(engine_, &LimeTxEngine::txStopped, this, &MainWindow::onTxStopped);

    loadSettings();
    syncUiFromParams();
    refreshDevices();
}

MainWindow::~MainWindow() {
    if (engine_) {
        engine_->stop();
    }
}

void MainWindow::buildUi() {
    auto* central = new QWidget(this);
    auto* root = new QVBoxLayout(central);
    root->setContentsMargins(12, 12, 12, 8);
    root->setSpacing(10);

    // -------------------------------------------------------------------------
    // Top Hardware & TX Control Bar
    // -------------------------------------------------------------------------
    auto* hwBox = new QGroupBox("LimeSDR Hardware", central);
    auto* hwLay = new QHBoxLayout(hwBox);
    hwLay->setSpacing(8);

    deviceCombo_ = new QComboBox(hwBox);
    deviceCombo_->setMinimumWidth(300);
    deviceCombo_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

    refreshBtn_ = new QPushButton("Refresh", hwBox);
    connect(refreshBtn_, &QPushButton::clicked, this, &MainWindow::refreshDevices);

    antennaCombo_ = new QComboBox(hwBox);
    antennaCombo_->addItems({"BAND2", "BAND1", "NONE"});
    antennaCombo_->setCurrentText("BAND2");
    antennaCombo_->setFixedWidth(96);
    connect(antennaCombo_, &QComboBox::currentTextChanged, this, &MainWindow::onAntennaChanged);

    onAirBadge_ = new QLabel("STANDBY", hwBox);
    onAirBadge_->setAlignment(Qt::AlignCenter);
    onAirBadge_->setFixedSize(92, 32);
    onAirBadge_->setObjectName("standbyBadge");

    txButton_ = new QPushButton("Start TX", hwBox);
    txButton_->setFixedSize(128, 36);
    txButton_->setObjectName("startTxBtn");
    connect(txButton_, &QPushButton::clicked, this, &MainWindow::toggleTx);

    hwLay->addWidget(new QLabel("Device:", hwBox));
    hwLay->addWidget(deviceCombo_, 1);
    hwLay->addWidget(refreshBtn_);
    hwLay->addSpacing(8);
    hwLay->addWidget(new QLabel("TX Ant:", hwBox));
    hwLay->addWidget(antennaCombo_);
    hwLay->addSpacing(8);
    hwLay->addWidget(onAirBadge_);
    hwLay->addWidget(txButton_);
    root->addWidget(hwBox);

    // -------------------------------------------------------------------------
    // Main Two-Column Body
    // -------------------------------------------------------------------------
    auto* body = new QHBoxLayout();
    body->setSpacing(12);

    // --- Left Column: Preview + MP4 Source ---
    auto* leftCol = new QVBoxLayout();
    leftCol->setSpacing(10);

    auto* monitorBox = new QGroupBox("CRT Broadcast Monitor & Source", central);
    auto* monLay = new QVBoxLayout(monitorBox);
    monLay->setSpacing(8);

    // Mode + Pattern row
    auto* modeRow = new QHBoxLayout();
    modeCombo_ = new QComboBox(monitorBox);
    modeCombo_->addItem("MP4 Video + Audio", static_cast<int>(TxMode::Video));
    modeCombo_->addItem("Sync / Test Pattern", static_cast<int>(TxMode::TestPattern));
    modeCombo_->addItem("Quiet Carrier (Mute Static)", static_cast<int>(TxMode::QuietCarrier));
    connect(modeCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &MainWindow::onParamsChanged);

    patternCombo_ = new QComboBox(monitorBox);
    patternCombo_->addItem("Asymmetric Polarity", static_cast<int>(TestPattern::Asym));
    patternCombo_->addItem("4-Level Grayscale Bars", static_cast<int>(TestPattern::Bars));
    connect(patternCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &MainWindow::onParamsChanged);

    modeRow->addWidget(new QLabel("Mode:", monitorBox));
    modeRow->addWidget(modeCombo_, 1);
    modeRow->addWidget(new QLabel("Pattern:", monitorBox));
    modeRow->addWidget(patternCombo_);
    monLay->addLayout(modeRow);

    // CRT Preview canvas
    previewLabel_ = new QLabel("Drop an MP4 file here\nor click Select MP4", monitorBox);
    previewLabel_->setAlignment(Qt::AlignCenter);
    previewLabel_->setMinimumSize(420, 315);
    previewLabel_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    previewLabel_->setObjectName("crtPreview");
    monLay->addWidget(previewLabel_, 1);

    // File chooser row
    auto* fileRow = new QHBoxLayout();
    filePathEdit_ = new QLineEdit(monitorBox);
    filePathEdit_->setReadOnly(true);
    filePathEdit_->setPlaceholderText("No MP4 selected (drag & drop supported)...");

    browseBtn_ = new QPushButton("Select MP4...", monitorBox);
    connect(browseBtn_, &QPushButton::clicked, this, &MainWindow::browseVideoFile);

    fileRow->addWidget(filePathEdit_, 1);
    fileRow->addWidget(browseBtn_);
    monLay->addLayout(fileRow);

    // Playback controls row
    auto* playRow = new QHBoxLayout();
    pauseBtn_ = new QPushButton("Pause", monitorBox);
    pauseBtn_->setFixedWidth(78);
    connect(pauseBtn_, &QPushButton::clicked, this, &MainWindow::togglePause);

    loopCheck_ = new QCheckBox("Loop", monitorBox);
    loopCheck_->setChecked(true);
    connect(loopCheck_, &QCheckBox::toggled, this, &MainWindow::onParamsChanged);

    seekSlider_ = new QSlider(Qt::Horizontal, monitorBox);
    seekSlider_->setRange(0, 1000);
    connect(seekSlider_, &QSlider::sliderPressed, this, [this]() { userDraggingSeek_ = true; });
    connect(seekSlider_, &QSlider::sliderReleased, this, &MainWindow::onSeekSliderReleased);

    timeLabel_ = new QLabel("00:00 / 00:00", monitorBox);
    timeLabel_->setMinimumWidth(92);
    timeLabel_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);

    playRow->addWidget(pauseBtn_);
    playRow->addWidget(loopCheck_);
    playRow->addWidget(seekSlider_, 1);
    playRow->addWidget(timeLabel_);
    monLay->addLayout(playRow);

    leftCol->addWidget(monitorBox, 1);
    body->addLayout(leftCol, 5);

    // --- Right Column: RF Frequency + CRT Sync & Audio ---
    auto* rightCol = new QVBoxLayout();
    rightCol->setSpacing(10);

    // RF Tuning Card
    auto* rfBox = new QGroupBox("RF Frequency & Modulation", central);
    auto* rfLay = new QVBoxLayout(rfBox);
    rfLay->setSpacing(8);

    freqReadout_ = new QLabel("910.500 MHz", rfBox);
    freqReadout_->setAlignment(Qt::AlignCenter);
    freqReadout_->setObjectName("freqReadout");
    rfLay->addWidget(freqReadout_);

    auto* freqSpinRow = new QHBoxLayout();
    freqSpin_ = new QDoubleSpinBox(rfBox);
    freqSpin_->setRange(700.0, 1200.0);
    freqSpin_->setDecimals(3);
    freqSpin_->setSingleStep(0.1);
    freqSpin_->setSuffix(" MHz");
    freqSpin_->setValue(910.500);
    connect(freqSpin_, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double mhz) {
        if (updatingUi_) return;
        updatingUi_ = true;
        freqSlider_->setValue(static_cast<int>(std::lround(std::clamp(mhz, 900.0, 928.0) * 100.0)));
        updatingUi_ = false;
        onParamsChanged();
    });

    auto makeNudgeBtn = [&](const QString& text, double deltaMHz) {
        auto* btn = new QPushButton(text, rfBox);
        btn->setFixedWidth(54);
        connect(btn, &QPushButton::clicked, this, [this, deltaMHz]() {
            freqSpin_->setValue(freqSpin_->value() + deltaMHz);
        });
        return btn;
    };

    freqSpinRow->addWidget(makeNudgeBtn("-0.5", -0.5));
    freqSpinRow->addWidget(makeNudgeBtn("-0.1", -0.1));
    freqSpinRow->addWidget(freqSpin_, 1);
    freqSpinRow->addWidget(makeNudgeBtn("+0.1", +0.1));
    freqSpinRow->addWidget(makeNudgeBtn("+0.5", +0.5));
    rfLay->addLayout(freqSpinRow);

    freqSlider_ = new QSlider(Qt::Horizontal, rfBox);
    freqSlider_->setRange(90000, 92800); // 900.00 to 928.00 MHz in 0.01 MHz steps
    freqSlider_->setValue(91050);
    connect(freqSlider_, &QSlider::valueChanged, this, [this](int val) {
        if (updatingUi_) return;
        updatingUi_ = true;
        freqSpin_->setValue(static_cast<double>(val) / 100.0);
        updatingUi_ = false;
        onParamsChanged();
    });
    rfLay->addWidget(freqSlider_);

    auto* rfForm = new QGridLayout();
    rfForm->setHorizontalSpacing(8);
    rfForm->setVerticalSpacing(6);

    gainSlider_ = new QSlider(Qt::Horizontal, rfBox);
    gainSlider_->setRange(10, 65);
    gainSlider_->setValue(55);
    gainSpin_ = new QSpinBox(rfBox);
    gainSpin_->setRange(10, 65);
    gainSpin_->setSuffix(" dB");
    gainSpin_->setValue(55);
    connect(gainSlider_, &QSlider::valueChanged, this, [this](int v) {
        if (updatingUi_) return;
        updatingUi_ = true;
        gainSpin_->setValue(v);
        updatingUi_ = false;
        onParamsChanged();
    });
    connect(gainSpin_, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int v) {
        if (updatingUi_) return;
        updatingUi_ = true;
        gainSlider_->setValue(v);
        updatingUi_ = false;
        onParamsChanged();
    });

    devCombo_ = new QComboBox(rfBox);
    for (double d : kDevStepsMHz) {
        devCombo_->addItem(QString("%1 MHz").arg(d, 0, 'f', 1), d * 1e6);
    }
    connect(devCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &MainWindow::onParamsChanged);

    polarityBtn_ = new QPushButton("Negative (-)", rfBox);
    polarityBtn_->setCheckable(true);
    polarityBtn_->setChecked(true); // checked = negative FM (-1)
    polarityBtn_->setFixedWidth(112);
    connect(polarityBtn_, &QPushButton::toggled, this, [this](bool neg) {
        polarityBtn_->setText(neg ? "Negative (-)" : "Positive (+)");
        if (!updatingUi_) onParamsChanged();
    });

    rfForm->addWidget(new QLabel("TX Gain:", rfBox), 0, 0);
    rfForm->addWidget(gainSlider_, 0, 1);
    rfForm->addWidget(gainSpin_, 0, 2);

    rfForm->addWidget(new QLabel("FM Dev / Pol:", rfBox), 1, 0);
    rfForm->addWidget(devCombo_, 1, 1);
    rfForm->addWidget(polarityBtn_, 1, 2);
    rfLay->addLayout(rfForm);

    rightCol->addWidget(rfBox);

    // CRT Sync & Audio Card
    auto* syncBox = new QGroupBox("CRT Sync Timing & Audio Subcarrier", central);
    auto* syncGrid = new QGridLayout(syncBox);
    syncGrid->setHorizontalSpacing(8);
    syncGrid->setVerticalSpacing(6);

    lineLenSpin_ = new QSpinBox(syncBox);
    lineLenSpin_->setRange(600, 860);
    lineLenSpin_->setValue(792);
    lineLenSpin_->setSuffix(" samp");
    connect(lineLenSpin_, QOverload<int>::of(&QSpinBox::valueChanged), this, &MainWindow::onParamsChanged);
    fhLabel_ = new QLabel("fH = 15151.5 Hz", syncBox);
    fhLabel_->setMinimumWidth(115);

    totalLinesSpin_ = new QSpinBox(syncBox);
    totalLinesSpin_->setRange(220, 320);
    totalLinesSpin_->setValue(252);
    totalLinesSpin_->setSuffix(" lines");
    connect(totalLinesSpin_, QOverload<int>::of(&QSpinBox::valueChanged), this, &MainWindow::onParamsChanged);
    fvLabel_ = new QLabel("fV = 60.13 Hz", syncBox);
    fvLabel_->setMinimumWidth(115);

    vsyncCombo_ = new QComboBox(syncBox);
    vsyncCombo_->addItem("SIMPLE (Achiever)", static_cast<int>(VsyncMode::Simple));
    vsyncCombo_->addItem("SERRATED (NTSC)", static_cast<int>(VsyncMode::Serrated));
    vsyncCombo_->addItem("NONE (H-Only)", static_cast<int>(VsyncMode::None));
    connect(vsyncCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &MainWindow::onParamsChanged);

    syncDepthSpin_ = new QSpinBox(syncBox);
    syncDepthSpin_->setRange(20, 50);
    syncDepthSpin_->setValue(30);
    syncDepthSpin_->setSuffix("%");
    connect(syncDepthSpin_, QOverload<int>::of(&QSpinBox::valueChanged), this, &MainWindow::onParamsChanged);

    auto* syncQuickLay = new QHBoxLayout();
    auto* s30Btn = new QPushButton("30%", syncBox);
    auto* s45Btn = new QPushButton("45%", syncBox);
    s30Btn->setFixedWidth(48);
    s45Btn->setFixedWidth(48);
    connect(s30Btn, &QPushButton::clicked, this, [this]() { syncDepthSpin_->setValue(30); });
    connect(s45Btn, &QPushButton::clicked, this, [this]() { syncDepthSpin_->setValue(45); });
    syncQuickLay->addWidget(syncDepthSpin_, 1);
    syncQuickLay->addWidget(s30Btn);
    syncQuickLay->addWidget(s45Btn);

    audioFreqCombo_ = new QComboBox(syncBox);
    for (double f : kAudioFreqOptionsMHz) {
        if (f > 0.0) {
            audioFreqCombo_->addItem(QString("%1 MHz FM").arg(f, 0, 'f', 1), f * 1e6);
        } else {
            audioFreqCombo_->addItem("OFF (Muted)", 0.0);
        }
    }
    connect(audioFreqCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &MainWindow::onParamsChanged);

    audioAmpSlider_ = new QSlider(Qt::Horizontal, syncBox);
    audioAmpSlider_->setRange(0, 45);
    audioAmpSlider_->setValue(15);
    audioAmpLabel_ = new QLabel("0.15", syncBox);
    audioAmpLabel_->setFixedWidth(40);
    audioAmpLabel_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    connect(audioAmpSlider_, &QSlider::valueChanged, this, [this](int v) {
        audioAmpLabel_->setText(QString::number(v / 100.0, 'f', 2));
        if (!updatingUi_) onParamsChanged();
    });

    auto* audLvlLay = new QHBoxLayout();
    audLvlLay->addWidget(audioAmpSlider_, 1);
    audLvlLay->addWidget(audioAmpLabel_);

    resetBtn_ = new QPushButton("Reset to Achiever 900 MHz Defaults", syncBox);
    connect(resetBtn_, &QPushButton::clicked, this, &MainWindow::resetDefaults);

    syncGrid->addWidget(new QLabel("H Line Len:", syncBox), 0, 0);
    syncGrid->addWidget(lineLenSpin_, 0, 1);
    syncGrid->addWidget(fhLabel_, 0, 2);

    syncGrid->addWidget(new QLabel("Total Lines:", syncBox), 1, 0);
    syncGrid->addWidget(totalLinesSpin_, 1, 1);
    syncGrid->addWidget(fvLabel_, 1, 2);

    syncGrid->addWidget(new QLabel("VSYNC Mode:", syncBox), 2, 0);
    syncGrid->addWidget(vsyncCombo_, 2, 1, 1, 2);

    syncGrid->addWidget(new QLabel("Sync Depth:", syncBox), 3, 0);
    syncGrid->addLayout(syncQuickLay, 3, 1, 1, 2);

    syncGrid->addWidget(new QLabel("Audio Sub:", syncBox), 4, 0);
    syncGrid->addWidget(audioFreqCombo_, 4, 1, 1, 2);

    syncGrid->addWidget(new QLabel("Audio Level:", syncBox), 5, 0);
    syncGrid->addLayout(audLvlLay, 5, 1, 1, 2);

    syncGrid->addWidget(resetBtn_, 6, 0, 1, 3);

    rightCol->addWidget(syncBox);

    // Compact Log Box
    auto* logBox = new QGroupBox("Status Log", central);
    auto* logLay = new QVBoxLayout(logBox);
    logLay->setContentsMargins(6, 6, 6, 6);
    logEdit_ = new QPlainTextEdit(logBox);
    logEdit_->setReadOnly(true);
    logEdit_->setMaximumBlockCount(200);
    logEdit_->setMaximumHeight(110);
    logLay->addWidget(logEdit_);
    rightCol->addWidget(logBox, 1);

    body->addLayout(rightCol, 5);
    root->addLayout(body, 1);

    setCentralWidget(central);

    // Status bar telemetry
    fifoBar_ = new QProgressBar(this);
    fifoBar_->setRange(0, 100);
    fifoBar_->setFixedWidth(120);
    fifoBar_->setFormat("FIFO %p%");
    rateLabel_ = new QLabel("TX: 0.0 MB/s", this);
    underflowLabel_ = new QLabel("Underflows: 0", this);
    statusBar()->addPermanentWidget(rateLabel_);
    statusBar()->addPermanentWidget(fifoBar_);
    statusBar()->addPermanentWidget(underflowLabel_);
    statusBar()->showMessage("Ready — Select an MP4 file and click Start TX");
}

void MainWindow::applyDarkTheme() {
    setStyleSheet(R"(
        QMainWindow, QWidget {
            background-color: #16181d;
            color: #e6e9ef;
            font-family: "Segoe UI", sans-serif;
            font-size: 13px;
        }
        QGroupBox {
            border: 1px solid #2d323e;
            border-radius: 6px;
            margin-top: 10px;
            padding: 10px 8px 8px 8px;
            font-weight: 600;
            color: #9fb3c8;
        }
        QGroupBox::title {
            subcontrol-origin: margin;
            left: 10px;
            padding: 0 4px;
        }
        QComboBox, QSpinBox, QDoubleSpinBox, QLineEdit, QPlainTextEdit {
            background-color: #20242c;
            border: 1px solid #353b48;
            border-radius: 4px;
            padding: 4px 6px;
            color: #f0f4f8;
        }
        QPushButton {
            background-color: #282e39;
            border: 1px solid #3e4656;
            border-radius: 4px;
            padding: 5px 10px;
            color: #edf2f7;
        }
        QPushButton:hover {
            background-color: #343c4a;
        }
        QPushButton:pressed {
            background-color: #1f242d;
        }
        QPushButton:checked {
            background-color: #2c4b6e;
            border-color: #4f86c6;
        }
        QPushButton#startTxBtn {
            background-color: #1f7a4c;
            border: 1px solid #2ea368;
            font-weight: 700;
            font-size: 14px;
        }
        QPushButton#startTxBtn:hover {
            background-color: #258f5a;
        }
        QPushButton#stopTxBtn {
            background-color: #a82834;
            border: 1px solid #d63c4b;
            font-weight: 700;
            font-size: 14px;
        }
        QPushButton#stopTxBtn:hover {
            background-color: #c22e3c;
        }
        QLabel#standbyBadge {
            background-color: #262b35;
            border: 1px solid #3d4454;
            border-radius: 4px;
            color: #9aa5b5;
            font-weight: 700;
        }
        QLabel#onAirBadge {
            background-color: #8f1d27;
            border: 1px solid #ff4d5e;
            border-radius: 4px;
            color: #ffffff;
            font-weight: 700;
        }
        QLabel#freqReadout {
            background-color: #101318;
            border: 1px solid #2b3442;
            border-radius: 6px;
            padding: 6px;
            font-family: "Consolas", "Cascadia Mono", monospace;
            font-size: 26px;
            font-weight: 700;
            color: #5eead4;
        }
        QLabel#crtPreview {
            background-color: #090b0e;
            border: 2px solid #2b313d;
            border-radius: 6px;
            color: #6b7688;
        }
        QProgressBar {
            background-color: #20242c;
            border: 1px solid #353b48;
            border-radius: 3px;
            text-align: center;
            font-size: 11px;
        }
        QProgressBar::chunk {
            background-color: #2ea368;
        }
        QStatusBar {
            background-color: #121419;
            border-top: 1px solid #272c36;
        }
    )");
}

void MainWindow::loadSettings() {
    QSettings s("LimeTV900", "AchieverTransmitter");
    QString lastFile = s.value("lastVideoFile").toString();
    if (!lastFile.isEmpty() && QFileInfo::exists(lastFile)) {
        setVideoPath(lastFile);
    }
    // Always start with the verified script defaults unless user tunes during session
    params_ = TuningParams{};
}

void MainWindow::saveSettings() {
    QSettings s("LimeTV900", "AchieverTransmitter");
    s.setValue("lastVideoFile", videoPath_);
}

void MainWindow::syncUiFromParams() {
    updatingUi_ = true;

    freqSpin_->setValue(params_.freqHz / 1e6);
    freqSlider_->setValue(static_cast<int>(std::lround(std::clamp(params_.freqHz / 1e6, 900.0, 928.0) * 100.0)));
    gainSpin_->setValue(static_cast<int>(std::lround(params_.gainDb)));
    gainSlider_->setValue(static_cast<int>(std::lround(params_.gainDb)));

    // Closest deviation step
    int bestDevIdx = 0;
    double bestDiff = 1e12;
    for (int i = 0; i < devCombo_->count(); ++i) {
        double diff = std::abs(devCombo_->itemData(i).toDouble() - params_.devMagHz);
        if (diff < bestDiff) {
            bestDiff = diff;
            bestDevIdx = i;
        }
    }
    devCombo_->setCurrentIndex(bestDevIdx);

    polarityBtn_->setChecked(params_.polarity < 0);
    polarityBtn_->setText(params_.polarity < 0 ? "Negative (-)" : "Positive (+)");

    lineLenSpin_->setValue(params_.lineLen);
    totalLinesSpin_->setValue(params_.totalLines);

    int vsyncIdx = vsyncCombo_->findData(static_cast<int>(params_.vsyncMode));
    if (vsyncIdx >= 0) vsyncCombo_->setCurrentIndex(vsyncIdx);

    syncDepthSpin_->setValue(static_cast<int>(std::lround(params_.blankVal * 100.0f)));

    int audIdx = 0;
    double bestAudDiff = 1e12;
    for (int i = 0; i < audioFreqCombo_->count(); ++i) {
        double diff = std::abs(audioFreqCombo_->itemData(i).toDouble() - params_.audioSubcarrierHz);
        if (diff < bestAudDiff) {
            bestAudDiff = diff;
            audIdx = i;
        }
    }
    audioFreqCombo_->setCurrentIndex(audIdx);

    const int ampPct = static_cast<int>(std::lround(params_.audioAmp * 100.0f));
    audioAmpSlider_->setValue(ampPct);
    audioAmpLabel_->setText(QString::number(params_.audioAmp, 'f', 2));

    int modeIdx = modeCombo_->findData(static_cast<int>(params_.mode));
    if (modeIdx >= 0) modeCombo_->setCurrentIndex(modeIdx);

    int patIdx = patternCombo_->findData(static_cast<int>(params_.testPattern));
    if (patIdx >= 0) patternCombo_->setCurrentIndex(patIdx);

    loopCheck_->setChecked(params_.loopVideo);
    pauseBtn_->setText(params_.paused ? "Resume" : "Pause");

    updatingUi_ = false;
    updateComputedReadouts();
}

void MainWindow::updateComputedReadouts() {
    freqReadout_->setText(QString("%1 MHz").arg(params_.freqHz / 1e6, 0, 'f', 3));
    fhLabel_->setText(QString("fH = %1 Hz").arg(params_.fH(), 0, 'f', 1));
    fvLabel_->setText(QString("fV = %1 Hz").arg(params_.fV(), 0, 'f', 2));
    patternCombo_->setEnabled(params_.mode == TxMode::TestPattern);
}

void MainWindow::refreshDevices() {
    deviceCombo_->clear();
    devices_ = LimeTxEngine::enumerateDevices();

    if (devices_.empty()) {
        deviceCombo_->addItem("No LimeSDR device detected");
        onLogMessage("No LimeSDR device found. Check USB 3.0 connection & FTDI D3XX WinUSB driver.");
    } else {
        for (const auto& d : devices_) {
            deviceCombo_->addItem(QString::fromStdString(d.displayName),
                                  QString::fromStdString(d.handleString));
        }
        onLogMessage(QString("Detected %1 LimeSDR device(s).").arg(devices_.size()));
    }
}

void MainWindow::toggleTx() {
    if (engine_->isRunning()) {
        engine_->stop();
        return;
    }

    if (devices_.empty()) {
        refreshDevices();
        if (devices_.empty()) {
            QMessageBox::warning(this, "No LimeSDR Detected",
                                 "No LimeSDR Mini was found.\n\n"
                                 "Make sure the LimeSDR Mini is plugged into a USB 3.0 port and the FTDI D3XX driver is installed.");
            return;
        }
    }

    if (params_.mode == TxMode::Video && videoPath_.isEmpty()) {
        browseVideoFile();
        if (videoPath_.isEmpty()) {
            return;
        }
    }

    const std::string handle = deviceCombo_->currentData().toString().toStdString();
    const std::string ant = antennaCombo_->currentText().toStdString();

    txButton_->setEnabled(false);
    txButton_->setText("Starting...");
    QApplication::processEvents();

    QString err;
    if (!engine_->start(handle, ant, params_, videoPath_, err)) {
        txButton_->setEnabled(true);
        txButton_->setText("Start TX");
        onErrorOccurred(err);
        QMessageBox::critical(this, "TX Start Failed", err);
        return;
    }

    // Populate actual antenna list reported by hardware
    QStringList hwAnts = engine_->availableAntennas();
    if (!hwAnts.isEmpty()) {
        updatingUi_ = true;
        antennaCombo_->clear();
        antennaCombo_->addItems(hwAnts);
        antennaCombo_->setCurrentText(engine_->activeAntenna());
        updatingUi_ = false;
    }

    deviceCombo_->setEnabled(false);
    refreshBtn_->setEnabled(false);
    txButton_->setEnabled(true);
    txButton_->setText("Stop TX");
    txButton_->setObjectName("stopTxBtn");
    txButton_->style()->unpolish(txButton_);
    txButton_->style()->polish(txButton_);

    onAirBadge_->setText("ON AIR");
    onAirBadge_->setObjectName("onAirBadge");
    onAirBadge_->style()->unpolish(onAirBadge_);
    onAirBadge_->style()->polish(onAirBadge_);

    statusBar()->showMessage(QString("Transmitting at %1 MHz (12 MSPS)").arg(params_.freqHz / 1e6, 0, 'f', 3));
}

void MainWindow::onTxStopped() {
    deviceCombo_->setEnabled(true);
    refreshBtn_->setEnabled(true);
    txButton_->setEnabled(true);
    txButton_->setText("Start TX");
    txButton_->setObjectName("startTxBtn");
    txButton_->style()->unpolish(txButton_);
    txButton_->style()->polish(txButton_);

    onAirBadge_->setText("STANDBY");
    onAirBadge_->setObjectName("standbyBadge");
    onAirBadge_->style()->unpolish(onAirBadge_);
    onAirBadge_->style()->polish(onAirBadge_);

    fifoBar_->setValue(0);
    rateLabel_->setText("TX: 0.0 MB/s");
    statusBar()->showMessage("Stopped — Standby");
}

void MainWindow::browseVideoFile() {
    QString startDir = videoPath_.isEmpty() ? QDir::homePath() : QFileInfo(videoPath_).absolutePath();
    QString path = QFileDialog::getOpenFileName(
        this,
        "Select MP4 Video File",
        startDir,
        "Video Files (*.mp4 *.m4v *.mov *.wmv *.avi *.mkv);;All Files (*.*)");
    if (!path.isEmpty()) {
        setVideoPath(path);
    }
}

void MainWindow::setVideoPath(const QString& path) {
    videoPath_ = path;
    filePathEdit_->setText(path);
    saveSettings();

    if (params_.mode != TxMode::Video) {
        int idx = modeCombo_->findData(static_cast<int>(TxMode::Video));
        if (idx >= 0) modeCombo_->setCurrentIndex(idx);
    }

    if (engine_->isRunning()) {
        engine_->setVideoFile(path);
    }
    onLogMessage(QString("Selected video: %1").arg(QFileInfo(path).fileName()));
}

void MainWindow::togglePause() {
    params_.paused = !params_.paused;
    pauseBtn_->setText(params_.paused ? "Resume" : "Pause");
    engine_->updateParams(params_);
}

void MainWindow::resetDefaults() {
    bool wasPaused = params_.paused;
    TxMode curMode = params_.mode;
    params_ = TuningParams{};
    params_.paused = wasPaused;
    params_.mode = curMode;
    syncUiFromParams();
    engine_->updateParams(params_);
    onLogMessage("Reset RF & CRT sync parameters to verified Achiever 900 MHz defaults.");
}

void MainWindow::onParamsChanged() {
    if (updatingUi_) return;

    params_.freqHz = freqSpin_->value() * 1e6;
    params_.gainDb = static_cast<double>(gainSpin_->value());
    params_.devMagHz = devCombo_->currentData().toDouble();
    params_.polarity = polarityBtn_->isChecked() ? -1 : 1;
    params_.lineLen = lineLenSpin_->value();
    params_.totalLines = totalLinesSpin_->value();
    params_.vsyncMode = static_cast<VsyncMode>(vsyncCombo_->currentData().toInt());
    params_.blankVal = static_cast<float>(syncDepthSpin_->value()) / 100.0f;
    params_.audioSubcarrierHz = audioFreqCombo_->currentData().toDouble();
    params_.audioAmp = static_cast<float>(audioAmpSlider_->value()) / 100.0f;
    params_.mode = static_cast<TxMode>(modeCombo_->currentData().toInt());
    params_.testPattern = static_cast<TestPattern>(patternCombo_->currentData().toInt());
    params_.loopVideo = loopCheck_->isChecked();

    updateComputedReadouts();
    engine_->updateParams(params_);

    if (engine_->isRunning()) {
        statusBar()->showMessage(QString("Transmitting at %1 MHz | DEV %2 MHz | GAIN %3 dB")
                                     .arg(params_.freqHz / 1e6, 0, 'f', 3)
                                     .arg(params_.signedDevHz() / 1e6, 0, 'f', 1)
                                     .arg(params_.gainDb, 0, 'f', 0));
    }
}

void MainWindow::onAntennaChanged(const QString& name) {
    if (updatingUi_ || name.isEmpty()) return;
    if (engine_->isRunning()) {
        engine_->setAntenna(name);
    }
}

void MainWindow::onSeekSliderReleased() {
    userDraggingSeek_ = false;
    if (engine_->isRunning() && mediaDurationSec_ > 0.0) {
        double targetSec = (static_cast<double>(seekSlider_->value()) / 1000.0) * mediaDurationSec_;
        engine_->requestSeek(targetSec);
    }
}

void MainWindow::onPreviewFrame(const QImage& img) {
    if (img.isNull()) return;
    QPixmap pm = QPixmap::fromImage(img).scaled(
        previewLabel_->size() - QSize(6, 6),
        Qt::KeepAspectRatio,
        Qt::SmoothTransformation);
    previewLabel_->setPixmap(pm);
}

void MainWindow::onStatsUpdated(const TxStats& stats) {
    fifoBar_->setValue(static_cast<int>(std::clamp(stats.fifoFillRatio * 100.0f, 0.0f, 100.0f)));
    rateLabel_->setText(QString("TX: %1 MB/s").arg(stats.linkRateMBs, 0, 'f', 1));
    underflowLabel_->setText(QString("Underflows: %1").arg(stats.underflows));

    mediaDurationSec_ = stats.mediaDurationSec;
    if (stats.mediaDurationSec > 0.0) {
        timeLabel_->setText(QString("%1 / %2")
                                .arg(formatTime(stats.mediaPosSec))
                                .arg(formatTime(stats.mediaDurationSec)));
        if (!userDraggingSeek_) {
            int posVal = static_cast<int>(std::clamp(
                (stats.mediaPosSec / stats.mediaDurationSec) * 1000.0, 0.0, 1000.0));
            seekSlider_->setValue(posVal);
        }
    }
}

void MainWindow::onLogMessage(const QString& msg) {
    const QString ts = QDateTime::currentDateTime().toString("HH:mm:ss");
    logEdit_->appendPlainText(QString("[%1] %2").arg(ts, msg));
}

void MainWindow::onErrorOccurred(const QString& msg) {
    onLogMessage("ERROR: " + msg);
    statusBar()->showMessage("Error: " + msg, 8000);
}

void MainWindow::dragEnterEvent(QDragEnterEvent* event) {
    if (event->mimeData()->hasUrls()) {
        event->acceptProposedAction();
    }
}

void MainWindow::dropEvent(QDropEvent* event) {
    const QList<QUrl> urls = event->mimeData()->urls();
    if (!urls.isEmpty()) {
        QString local = urls.first().toLocalFile();
        if (!local.isEmpty() && QFileInfo::exists(local)) {
            setVideoPath(local);
        }
    }
}

void MainWindow::closeEvent(QCloseEvent* event) {
    saveSettings();
    if (engine_) {
        engine_->stop();
    }
    QMainWindow::closeEvent(event);
}

QString MainWindow::formatTime(double seconds) {
    int total = std::max(0, static_cast<int>(seconds));
    int mins = total / 60;
    int secs = total % 60;
    return QString("%1:%2").arg(mins, 2, 10, QChar('0')).arg(secs, 2, 10, QChar('0'));
}

} // namespace tv900
