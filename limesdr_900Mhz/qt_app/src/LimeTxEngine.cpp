#include "LimeTxEngine.h"
#include "MediaDecoder.h"
#include "RfModulator.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>

#include <lime/LimeSuite.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

namespace tv900 {

LimeTxEngine::LimeTxEngine(QObject* parent) : QObject(parent) {
    qRegisterMetaType<tv900::TxStats>("tv900::TxStats");
}

LimeTxEngine::~LimeTxEngine() {
    stop();
}

std::vector<DeviceEntry> LimeTxEngine::enumerateDevices() {
    std::vector<DeviceEntry> result;
    lms_info_str_t list[16];
    int count = LMS_GetDeviceList(list);
    if (count <= 0) {
        return result;
    }
    result.reserve(static_cast<size_t>(count));
    for (int i = 0; i < count; ++i) {
        std::string raw(list[i]);
        DeviceEntry entry;
        entry.handleString = raw;
        entry.displayName = raw;
        result.push_back(std::move(entry));
    }
    return result;
}

bool LimeTxEngine::start(const std::string& deviceHandle,
                         const std::string& preferredAntenna,
                         const TuningParams& initialParams,
                         const QString& videoFilePath,
                         QString& errorOut) {
    stop();

    {
        std::lock_guard<std::mutex> lk(paramMutex_);
        params_ = initialParams;
    }
    pendingFreqHz_.store(initialParams.freqHz);
    pendingGainDb_.store(initialParams.gainDb);
    freqDirty_.store(false);
    gainDirty_.store(false);
    antennaDirty_.store(false);

    {
        std::lock_guard<std::mutex> lk(mediaCmdMutex_);
        pendingFilePath_ = videoFilePath;
        fileChangePending_ = !videoFilePath.isEmpty();
        seekPending_ = false;
    }

    // Open LimeSDR device
    lms_info_str_t handleCopy{};
    if (!deviceHandle.empty()) {
        std::strncpy(handleCopy, deviceHandle.c_str(), sizeof(handleCopy) - 1);
    }

    if (LMS_Open(&dev_, deviceHandle.empty() ? nullptr : handleCopy, nullptr) != 0 || !dev_) {
        errorOut = QString("LMS_Open failed: %1").arg(LMS_GetLastErrorMessage());
        dev_ = nullptr;
        return false;
    }

    if (LMS_Init(dev_) != 0) {
        errorOut = QString("LMS_Init failed: %1").arg(LMS_GetLastErrorMessage());
        cleanupSdr();
        return false;
    }

    if (LMS_EnableChannel(dev_, LMS_CH_TX, 0, true) != 0) {
        errorOut = QString("LMS_EnableChannel(TX0) failed: %1").arg(LMS_GetLastErrorMessage());
        cleanupSdr();
        return false;
    }

    // Enumerate TX antennas and pick preferred (BAND2 by default, matching scripts)
    antennaNames_.clear();
    lms_name_t antList[16];
    int antCount = LMS_GetAntennaList(dev_, LMS_CH_TX, 0, antList);
    int chosenAnt = 0;
    for (int i = 0; i < antCount; ++i) {
        std::string name(antList[i]);
        antennaNames_.push_back(name);
        if (name == preferredAntenna) {
            chosenAnt = i;
        }
    }
    if (antCount > 0) {
        if (LMS_SetAntenna(dev_, LMS_CH_TX, 0, static_cast<size_t>(chosenAnt)) != 0) {
            emit logMessage(QString("Warning: LMS_SetAntenna(%1) failed: %2")
                                .arg(QString::fromStdString(antennaNames_[chosenAnt]))
                                .arg(LMS_GetLastErrorMessage()));
        } else {
            activeAntennaName_ = antennaNames_[chosenAnt];
            emit logMessage(QString("TX Antenna set to %1").arg(QString::fromStdString(activeAntennaName_)));
        }
    }

    // Configure sample rate (12 MSPS, auto oversample = 0 matching SoapyLMS7)
    if (LMS_SetSampleRate(dev_, kSampleRate, 0) != 0) {
        errorOut = QString("LMS_SetSampleRate(12 MSPS) failed: %1").arg(LMS_GetLastErrorMessage());
        cleanupSdr();
        return false;
    }

    // Configure analog TX LPF bandwidth (15 MHz)
    if (LMS_SetLPFBW(dev_, LMS_CH_TX, 0, kRfBandwidth) != 0) {
        emit logMessage(QString("Warning: LMS_SetLPFBW failed: %1").arg(LMS_GetLastErrorMessage()));
    }

    // Set LO frequency (default 910.5 MHz)
    if (LMS_SetLOFrequency(dev_, LMS_CH_TX, 0, initialParams.freqHz) != 0) {
        errorOut = QString("LMS_SetLOFrequency failed: %1").arg(LMS_GetLastErrorMessage());
        cleanupSdr();
        return false;
    }

    // Set TX Gain in dB (built with ENABLE_NEW_GAIN_BEHAVIOUR=ON to match SoapySDR dB directly)
    const unsigned gainU = static_cast<unsigned>(std::clamp(std::lround(initialParams.gainDb), 0L, 73L));
    if (LMS_SetGaindB(dev_, LMS_CH_TX, 0, gainU) != 0) {
        emit logMessage(QString("Warning: LMS_SetGaindB(%1) failed: %2")
                            .arg(gainU)
                            .arg(LMS_GetLastErrorMessage()));
    }

    // Self-calibrate TX DC/IQ just like SoapyLMS7::activateStream()
    emit logMessage(QString("Calibrating TX at %1 MHz (BW 15 MHz)...").arg(initialParams.freqHz / 1e6, 0, 'f', 3));
    if (LMS_Calibrate(dev_, LMS_CH_TX, 0, kRfBandwidth, 0) != 0) {
        emit logMessage(QString("Calibration notice: %1 (continuing)").arg(LMS_GetLastErrorMessage()));
    }

    {
        std::lock_guard<std::mutex> lk(queueMutex_);
        txQueue_.clear();
        freeBuffers_.clear();
    }

    stopRequested_.store(false);
    running_.store(true);

    producerThread_ = std::thread(&LimeTxEngine::producerLoop, this);
    writerThread_ = std::thread(&LimeTxEngine::writerLoop, this);

    emit logMessage(QString("TX streaming started at %1 MHz, Gain %2 dB, 12 MSPS")
                        .arg(initialParams.freqHz / 1e6, 0, 'f', 3)
                        .arg(gainU));
    return true;
}

void LimeTxEngine::stop() {
    stopRequested_.store(true);
    queueNotEmpty_.notify_all();
    queueNotFull_.notify_all();

    if (producerThread_.joinable()) {
        producerThread_.join();
    }
    if (writerThread_.joinable()) {
        writerThread_.join();
    }

    cleanupSdr();

    bool wasRunning = running_.exchange(false);
    if (wasRunning) {
        emit txStopped();
        emit logMessage("TX stopped.");
    }
}

void LimeTxEngine::cleanupSdr() {
    if (dev_) {
        LMS_EnableChannel(dev_, LMS_CH_TX, 0, false);
        LMS_Close(dev_);
        dev_ = nullptr;
    }
}

void LimeTxEngine::updateParams(const TuningParams& params) {
    double prevFreq = 0.0;
    double prevGain = 0.0;
    {
        std::lock_guard<std::mutex> lk(paramMutex_);
        prevFreq = params_.freqHz;
        prevGain = params_.gainDb;
        params_ = params;
    }

    if (std::abs(params.freqHz - prevFreq) > 1.0) {
        pendingFreqHz_.store(params.freqHz);
        freqDirty_.store(true);
    }
    if (std::abs(params.gainDb - prevGain) > 0.1) {
        pendingGainDb_.store(params.gainDb);
        gainDirty_.store(true);
    }
}

void LimeTxEngine::setVideoFile(const QString& filePath) {
    std::lock_guard<std::mutex> lk(mediaCmdMutex_);
    pendingFilePath_ = filePath;
    fileChangePending_ = true;
    seekPending_ = false;
}

void LimeTxEngine::requestSeek(double seconds) {
    std::lock_guard<std::mutex> lk(mediaCmdMutex_);
    pendingSeekSec_ = seconds;
    seekPending_ = true;
}

QStringList LimeTxEngine::availableAntennas() const {
    QStringList list;
    for (const auto& a : antennaNames_) {
        list.push_back(QString::fromStdString(a));
    }
    return list;
}

QString LimeTxEngine::activeAntenna() const {
    return QString::fromStdString(activeAntennaName_);
}

void LimeTxEngine::setAntenna(const QString& antennaName) {
    std::string target = antennaName.toStdString();
    for (size_t i = 0; i < antennaNames_.size(); ++i) {
        if (antennaNames_[i] == target) {
            pendingAntennaIdx_.store(static_cast<int>(i));
            antennaDirty_.store(true);
            activeAntennaName_ = target;
            break;
        }
    }
}

void LimeTxEngine::producerLoop() {
    HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    MediaDecoder decoder;
    RfModulator modulator;

    std::vector<uint8_t> grayFrame(static_cast<size_t>(kVideoWidth) * kVideoHeight, 0);
    std::vector<float> audioPcm;
    double audFrac = 0.0;

    auto lastPreviewTime = std::chrono::steady_clock::now();
    TestPattern cachedPattern = TestPattern::Asym;
    bool patternGenerated = false;

    while (!stopRequested_.load()) {
        // Process pending media file change or seek
        {
            QString newFile;
            bool doFile = false;
            bool doSeek = false;
            double seekSec = 0.0;

            {
                std::lock_guard<std::mutex> lk(mediaCmdMutex_);
                if (fileChangePending_) {
                    newFile = pendingFilePath_;
                    fileChangePending_ = false;
                    doFile = true;
                }
                if (seekPending_) {
                    seekSec = pendingSeekSec_;
                    seekPending_ = false;
                    doSeek = true;
                }
            }

            if (doFile) {
                if (newFile.isEmpty()) {
                    decoder.close();
                    mediaDurationSec_.store(0.0);
                    mediaPosSec_.store(0.0);
                    mediaHasAudio_.store(false);
                    srcVideoW_.store(0);
                    srcVideoH_.store(0);
                } else {
                    std::string err;
                    if (decoder.open(newFile.toStdWString(), err)) {
                        mediaDurationSec_.store(decoder.durationSec());
                        mediaPosSec_.store(0.0);
                        mediaHasAudio_.store(decoder.hasAudio());
                        srcVideoW_.store(decoder.sourceWidth());
                        srcVideoH_.store(decoder.sourceHeight());
                        emit logMessage(QString("Loaded media: %1 (%2x%3, %4 s, audio: %5)")
                                            .arg(newFile)
                                            .arg(decoder.sourceWidth())
                                            .arg(decoder.sourceHeight())
                                            .arg(decoder.durationSec(), 0, 'f', 1)
                                            .arg(decoder.hasAudio() ? "yes" : "no"));
                    } else {
                        emit errorOccurred(QString("Media decode error: %1").arg(QString::fromStdString(err)));
                    }
                }
            }

            if (doSeek && decoder.isOpen()) {
                decoder.seekTo(seekSec);
                mediaPosSec_.store(decoder.currentTimeSec());
            }
        }

        // Snapshot mutable parameters atomically
        TuningParams p;
        {
            std::lock_guard<std::mutex> lk(paramMutex_);
            p = params_;
        }

        const int nRf = std::clamp(p.lineLen, 580, 900) * std::clamp(p.totalLines, 200, 340);
        const double dtSec = static_cast<double>(nRf) / kSampleRate;

        // Exact fractional audio sample count accumulator (matches fm_tv_play.py)
        const double exactAud = static_cast<double>(nRf) * (static_cast<double>(kAudioSampleRate) / kSampleRate) + audFrac;
        const int nAud = static_cast<int>(exactAud);
        audFrac = exactAud - static_cast<double>(nAud);

        if (p.mode == TxMode::Video) {
            if (decoder.isOpen()) {
                decoder.nextFrame(dtSec, p.paused, p.loopVideo, grayFrame, audioPcm, nAud);
                mediaPosSec_.store(decoder.currentTimeSec());
            } else {
                // No video selected yet -> transmit clean test pattern or dark frame
                RfModulator::generateTestPatternGray(TestPattern::Bars, grayFrame);
                audioPcm.assign(static_cast<size_t>(std::max(1, nAud)), 0.0f);
            }
        } else if (p.mode == TxMode::TestPattern) {
            if (!patternGenerated || cachedPattern != p.testPattern) {
                RfModulator::generateTestPatternGray(p.testPattern, grayFrame);
                cachedPattern = p.testPattern;
                patternGenerated = true;
            }
            audioPcm.assign(static_cast<size_t>(std::max(1, nAud)), 0.0f);
        } else {
            // Quiet carrier mode
            std::fill(grayFrame.begin(), grayFrame.end(), 18);
            audioPcm.clear();
        }

        // Acquire a reusable IQ buffer from free pool
        std::vector<int16_t> iqBuf;
        {
            std::lock_guard<std::mutex> lk(queueMutex_);
            if (!freeBuffers_.empty()) {
                iqBuf = std::move(freeBuffers_.back());
                freeBuffers_.pop_back();
            }
        }

        const int produced = modulator.modulateFrame(p, grayFrame, audioPcm, iqBuf);

        // Throttled live preview to UI (~15 fps)
        const auto now = std::chrono::steady_clock::now();
        if (std::chrono::duration_cast<std::chrono::milliseconds>(now - lastPreviewTime).count() >= 66) {
            lastPreviewTime = now;
            QImage img(grayFrame.data(), kVideoWidth, kVideoHeight, kVideoWidth, QImage::Format_Grayscale8);
            emit previewFrameReady(img.copy());
        }

        // Push to bounded TX queue
        {
            std::unique_lock<std::mutex> lk(queueMutex_);
            queueNotFull_.wait(lk, [&]() {
                return stopRequested_.load() || txQueue_.size() < kMaxQueueDepth;
            });
            if (stopRequested_.load()) {
                break;
            }
            IqPacket pkt;
            pkt.iq = std::move(iqBuf);
            pkt.numSamples = produced;
            txQueue_.push_back(std::move(pkt));
        }
        queueNotEmpty_.notify_one();
    }

    decoder.close();
    if (SUCCEEDED(comHr)) {
        CoUninitialize();
    }
}

void LimeTxEngine::writerLoop() {
    // Elevate TX writer thread priority so Windows UI/scheduler jitter doesn't cause USB underflows
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);

    lms_stream_t txStream{};
    txStream.channel = 0;
    txStream.fifoSize = 1024 * 1024; // ~87 ms buffer at 12 MSPS
    txStream.throughputVsLatency = 0.5f;
    txStream.isTx = true;
    txStream.dataFmt = lms_stream_t::LMS_FMT_I16;

    if (LMS_SetupStream(dev_, &txStream) != 0) {
        emit errorOccurred(QString("LMS_SetupStream failed: %1").arg(LMS_GetLastErrorMessage()));
        stopRequested_.store(true);
        queueNotFull_.notify_all();
        return;
    }

    if (LMS_StartStream(&txStream) != 0) {
        emit errorOccurred(QString("LMS_StartStream failed: %1").arg(LMS_GetLastErrorMessage()));
        LMS_DestroyStream(dev_, &txStream);
        stopRequested_.store(true);
        queueNotFull_.notify_all();
        return;
    }

    constexpr int kChunkSamples = 8192;
    uint64_t totalUnderflows = 0;
    uint64_t framesSent = 0;
    int sendsSinceStat = 0;
    auto lastStatTime = std::chrono::steady_clock::now();

    while (!stopRequested_.load()) {
        // Apply any pending live RF control changes safely on this thread
        if (freqDirty_.exchange(false)) {
            const double f = pendingFreqHz_.load();
            if (LMS_SetLOFrequency(dev_, LMS_CH_TX, 0, f) != 0) {
                emit logMessage(QString("Frequency update failed: %1").arg(LMS_GetLastErrorMessage()));
            }
        }
        if (gainDirty_.exchange(false)) {
            const unsigned g = static_cast<unsigned>(std::clamp(std::lround(pendingGainDb_.load()), 0L, 73L));
            if (LMS_SetGaindB(dev_, LMS_CH_TX, 0, g) != 0) {
                emit logMessage(QString("Gain update failed: %1").arg(LMS_GetLastErrorMessage()));
            }
        }
        if (antennaDirty_.exchange(false)) {
            const int antIdx = pendingAntennaIdx_.load();
            if (antIdx >= 0 && antIdx < static_cast<int>(antennaNames_.size())) {
                if (LMS_SetAntenna(dev_, LMS_CH_TX, 0, static_cast<size_t>(antIdx)) != 0) {
                    emit logMessage(QString("Antenna change failed: %1").arg(LMS_GetLastErrorMessage()));
                } else {
                    emit logMessage(QString("Switched TX antenna to %1")
                                        .arg(QString::fromStdString(antennaNames_[static_cast<size_t>(antIdx)])));
                }
            }
        }

        IqPacket pkt;
        {
            std::unique_lock<std::mutex> lk(queueMutex_);
            if (!queueNotEmpty_.wait_for(lk, std::chrono::milliseconds(50), [&]() {
                    return stopRequested_.load() || !txQueue_.empty();
                })) {
                continue;
            }
            if (stopRequested_.load()) {
                break;
            }
            pkt = std::move(txQueue_.front());
            txQueue_.pop_front();
        }
        queueNotFull_.notify_one();

        int sent = 0;
        while (sent < pkt.numSamples && !stopRequested_.load()) {
            const int chunk = std::min(kChunkSamples, pkt.numSamples - sent);
            const int ret = LMS_SendStream(&txStream,
                                           pkt.iq.data() + static_cast<size_t>(sent) * 2,
                                           static_cast<size_t>(chunk),
                                           nullptr,
                                           500);
            if (ret > 0) {
                sent += ret;
            } else if (ret < 0) {
                emit errorOccurred(QString("TX stream error (%1): %2").arg(ret).arg(LMS_GetLastErrorMessage()));
                stopRequested_.store(true);
                break;
            }

            ++sendsSinceStat;
            if (sendsSinceStat >= 32) {
                sendsSinceStat = 0;
                const auto now = std::chrono::steady_clock::now();
                if (std::chrono::duration_cast<std::chrono::milliseconds>(now - lastStatTime).count() >= 250) {
                    lastStatTime = now;
                    lms_stream_status_t st{};
                    if (LMS_GetStreamStatus(&txStream, &st) == 0) {
                        totalUnderflows += st.underrun;
                        TxStats stats;
                        stats.running = true;
                        stats.underflows = totalUnderflows;
                        stats.framesSent = framesSent;
                        stats.linkRateMBs = st.linkRate / 1e6;
                        stats.fifoFillRatio = (st.fifoSize > 0)
                            ? static_cast<float>(st.fifoFilledCount) / static_cast<float>(st.fifoSize)
                            : 0.0f;
                        stats.mediaPosSec = mediaPosSec_.load();
                        stats.mediaDurationSec = mediaDurationSec_.load();
                        stats.hasAudio = mediaHasAudio_.load();
                        stats.sourceVideoWidth = srcVideoW_.load();
                        stats.sourceVideoHeight = srcVideoH_.load();
                        emit statsUpdated(stats);
                    }
                }
            }
        }
        ++framesSent;

        // Return IQ buffer to pool
        {
            std::lock_guard<std::mutex> lk(queueMutex_);
            if (freeBuffers_.size() < kMaxQueueDepth + 2) {
                freeBuffers_.push_back(std::move(pkt.iq));
            }
        }
    }

    LMS_StopStream(&txStream);
    LMS_DestroyStream(dev_, &txStream);
}

} // namespace tv900
