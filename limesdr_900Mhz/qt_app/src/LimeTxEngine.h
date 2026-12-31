#pragma once

#include "TuningConfig.h"

#include <QImage>
#include <QObject>
#include <QString>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

typedef void lms_device_t;

namespace tv900 {

/**
 * Manages LimeSDR Mini hardware via LimeSuite C API and runs two real-time worker threads:
 *   1. Producer thread: decodes MP4 frames via Windows Media Foundation + runs RfModulator.
 *   2. TX Writer thread (TimeCritical priority): streams CS16 I/Q to LimeSDR Mini via LMS_SendStream
 *      and applies live RF frequency/gain changes without stalling the GUI.
 */
class LimeTxEngine : public QObject {
    Q_OBJECT

public:
    explicit LimeTxEngine(QObject* parent = nullptr);
    ~LimeTxEngine() override;

    static std::vector<DeviceEntry> enumerateDevices();

    bool start(const std::string& deviceHandle,
               const std::string& preferredAntenna,
               const TuningParams& initialParams,
               const QString& videoFilePath,
               QString& errorOut);
    void stop();
    bool isRunning() const { return running_.load(); }

    // Live parameter updates (thread-safe, lock-free or minimal lock)
    void updateParams(const TuningParams& params);
    void setVideoFile(const QString& filePath);
    void requestSeek(double seconds);

    QStringList availableAntennas() const;
    QString activeAntenna() const;
    void setAntenna(const QString& antennaName);

signals:
    void previewFrameReady(const QImage& frame);
    void statsUpdated(const tv900::TxStats& stats);
    void logMessage(const QString& message);
    void errorOccurred(const QString& message);
    void txStopped();

private:
    struct IqPacket {
        std::vector<int16_t> iq;
        int numSamples = 0;
    };

    void producerLoop();
    void writerLoop();
    void cleanupSdr();

    lms_device_t* dev_ = nullptr;
    std::vector<std::string> antennaNames_;
    std::string activeAntennaName_;

    std::atomic<bool> running_{false};
    std::atomic<bool> stopRequested_{false};

    // Shared mutable tuning parameters
    mutable std::mutex paramMutex_;
    TuningParams params_{};

    // Pending RF hardware control updates applied safely on the TX writer thread
    std::atomic<bool> freqDirty_{false};
    std::atomic<double> pendingFreqHz_{910.5e6};
    std::atomic<bool> gainDirty_{false};
    std::atomic<double> pendingGainDb_{55.0};
    std::atomic<bool> antennaDirty_{false};
    std::atomic<int> pendingAntennaIdx_{-1};

    // Pending media commands applied safely on the producer thread
    std::mutex mediaCmdMutex_;
    bool fileChangePending_ = false;
    QString pendingFilePath_;
    bool seekPending_ = false;
    double pendingSeekSec_ = 0.0;

    // Media info published by producer thread
    std::atomic<double> mediaPosSec_{0.0};
    std::atomic<double> mediaDurationSec_{0.0};
    std::atomic<bool> mediaHasAudio_{false};
    std::atomic<int> srcVideoW_{0};
    std::atomic<int> srcVideoH_{0};

    // Bounded queue between producer and writer (capacity 4 frames + free pool)
    std::mutex queueMutex_;
    std::condition_variable queueNotEmpty_;
    std::condition_variable queueNotFull_;
    std::deque<IqPacket> txQueue_;
    std::vector<std::vector<int16_t>> freeBuffers_;
    static constexpr size_t kMaxQueueDepth = 4;

    std::thread producerThread_;
    std::thread writerThread_;
};

} // namespace tv900

Q_DECLARE_METATYPE(tv900::TxStats)
