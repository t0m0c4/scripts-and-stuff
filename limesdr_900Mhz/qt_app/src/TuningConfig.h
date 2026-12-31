#pragma once

#include <cstdint>
#include <string>

namespace tv900 {

// Hardware & DSP constants matching fm_tv_play.py
constexpr double kSampleRate = 12'000'000.0;     // 12 MSPS (48 MB/s CS16)
constexpr double kRfBandwidth = 15'000'000.0;    // 15 MHz analog TX LPF
constexpr int kAudioSampleRate = 48'000;         // 48 kHz mono float32 PCM
constexpr int kVideoWidth = 640;
constexpr int kVideoHeight = 233;
constexpr int kLutSize = 4096;
constexpr int kLutMask = kLutSize - 1;
constexpr double kIqAmplitude = 22000.0;         // Headroom inside int16 [-32768, 32767]
constexpr double kCarrierAmplitude = 24000.0;    // Quiet carrier amplitude (mute_static.py)
constexpr double kAudioSubcarrierDevHz = 50'000.0; // +/- 50 kHz FM audio subcarrier deviation

enum class TxMode : int {
    Video = 0,
    TestPattern = 1,
    QuietCarrier = 2
};

enum class VsyncMode : int {
    Simple = 0,    // Verified Achiever CRT default (VSYNC=SIMPLE)
    Serrated = 1,  // Equalizing + serrated broad pulses
    None = 2       // Horizontal-only diagnostics
};

enum class TestPattern : int {
    Asym = 0,      // Unmistakable polarity check: black | mid-gray | white
    Bars = 1       // 4-step grayscale bars
};

struct TuningParams {
    // Verified Achiever 900 MHz CRT defaults from fm_tv_play.py
    double freqHz = 910.5e6;             // 910.500 MHz
    double gainDb = 55.0;                // 55 dB (10..65 dB)
    double devMagHz = 2.5e6;             // 2.5 MHz magnitude
    int polarity = -1;                   // -1 = negative FM (-2.5 MHz), +1 = positive FM
    int lineLen = 792;                   // fH = 12,000,000 / 792 = 15,151.5 Hz
    int totalLines = 252;                // fV = 15,151.5 / 252 = 60.13 Hz
    float blankVal = 0.30f;              // SYNC = 30%
    VsyncMode vsyncMode = VsyncMode::Simple;
    double audioSubcarrierHz = 5.5e6;    // 5.5 MHz (0.0 = OFF)
    float audioAmp = 0.15f;              // Audio subcarrier injection level
    TxMode mode = TxMode::Video;
    TestPattern testPattern = TestPattern::Asym;
    bool loopVideo = true;
    bool paused = false;

    double signedDevHz() const { return devMagHz * static_cast<double>(polarity); }
    double fH() const { return kSampleRate / static_cast<double>(lineLen); }
    double fV() const { return fH() / static_cast<double>(totalLines); }
};

struct DeviceEntry {
    std::string displayName;
    std::string handleString;
};

struct TxStats {
    bool running = false;
    uint64_t underflows = 0;
    uint64_t framesSent = 0;
    double linkRateMBs = 0.0;
    float fifoFillRatio = 0.0f;
    double mediaPosSec = 0.0;
    double mediaDurationSec = 0.0;
    bool hasAudio = false;
    int sourceVideoWidth = 0;
    int sourceVideoHeight = 0;
};

} // namespace tv900
