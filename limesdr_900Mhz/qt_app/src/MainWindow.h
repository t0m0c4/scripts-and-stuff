#pragma once

#include "LimeTxEngine.h"
#include "TuningConfig.h"

#include <QMainWindow>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;
class QSlider;
class QSpinBox;

namespace tv900 {

class MainWindow : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(QWidget* parent = nullptr);
    ~MainWindow() override;

protected:
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dropEvent(QDropEvent* event) override;
    void closeEvent(QCloseEvent* event) override;

private slots:
    void refreshDevices();
    void toggleTx();
    void browseVideoFile();
    void togglePause();
    void resetDefaults();
    void onParamsChanged();
    void onAntennaChanged(const QString& name);
    void onSeekSliderReleased();
    void onPreviewFrame(const QImage& img);
    void onStatsUpdated(const tv900::TxStats& stats);
    void onLogMessage(const QString& msg);
    void onErrorOccurred(const QString& msg);
    void onTxStopped();

private:
    void buildUi();
    void applyDarkTheme();
    void loadSettings();
    void saveSettings();
    void syncUiFromParams();
    void updateComputedReadouts();
    void setVideoPath(const QString& path);
    static QString formatTime(double seconds);

    LimeTxEngine* engine_ = nullptr;
    TuningParams params_{};
    std::vector<DeviceEntry> devices_;
    QString videoPath_;
    bool updatingUi_ = false;
    bool userDraggingSeek_ = false;
    double mediaDurationSec_ = 0.0;

    // Hardware bar
    QComboBox* deviceCombo_ = nullptr;
    QPushButton* refreshBtn_ = nullptr;
    QComboBox* antennaCombo_ = nullptr;
    QPushButton* txButton_ = nullptr;
    QLabel* onAirBadge_ = nullptr;

    // Mode & Media panel
    QComboBox* modeCombo_ = nullptr;
    QComboBox* patternCombo_ = nullptr;
    QLabel* previewLabel_ = nullptr;
    QLineEdit* filePathEdit_ = nullptr;
    QPushButton* browseBtn_ = nullptr;
    QPushButton* pauseBtn_ = nullptr;
    QCheckBox* loopCheck_ = nullptr;
    QSlider* seekSlider_ = nullptr;
    QLabel* timeLabel_ = nullptr;

    // RF Tuning panel
    QLabel* freqReadout_ = nullptr;
    QDoubleSpinBox* freqSpin_ = nullptr;
    QSlider* freqSlider_ = nullptr;
    QSlider* gainSlider_ = nullptr;
    QSpinBox* gainSpin_ = nullptr;
    QComboBox* devCombo_ = nullptr;
    QPushButton* polarityBtn_ = nullptr;

    // CRT Sync & Audio panel
    QSpinBox* lineLenSpin_ = nullptr;
    QLabel* fhLabel_ = nullptr;
    QSpinBox* totalLinesSpin_ = nullptr;
    QLabel* fvLabel_ = nullptr;
    QComboBox* vsyncCombo_ = nullptr;
    QSpinBox* syncDepthSpin_ = nullptr;
    QComboBox* audioFreqCombo_ = nullptr;
    QSlider* audioAmpSlider_ = nullptr;
    QLabel* audioAmpLabel_ = nullptr;
    QPushButton* resetBtn_ = nullptr;

    // Telemetry & log
    QProgressBar* fifoBar_ = nullptr;
    QLabel* rateLabel_ = nullptr;
    QLabel* underflowLabel_ = nullptr;
    QPlainTextEdit* logEdit_ = nullptr;
};

} // namespace tv900
