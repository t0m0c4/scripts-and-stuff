#include "RfModulator.h"

#include <algorithm>
#include <cmath>

namespace tv900 {

namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr double kTwoPi = 2.0 * kPi;

inline double wrapLutPhase(double p) {
    while (p >= static_cast<double>(kLutSize)) p -= static_cast<double>(kLutSize);
    while (p < 0.0) p += static_cast<double>(kLutSize);
    return p;
}
} // namespace

RfModulator::RfModulator() {
    for (int i = 0; i < kLutSize; ++i) {
        const double angle = static_cast<double>(i) * (kTwoPi / static_cast<double>(kLutSize));
        const double c = std::cos(angle);
        const double s = std::sin(angle);
        cosI16_[static_cast<size_t>(i)] = static_cast<int16_t>(std::lround(kIqAmplitude * c));
        sinI16_[static_cast<size_t>(i)] = static_cast<int16_t>(std::lround(kIqAmplitude * s));
        cosCarrierI16_[static_cast<size_t>(i)] = static_cast<int16_t>(std::lround(kCarrierAmplitude * c));
        sinCarrierI16_[static_cast<size_t>(i)] = static_cast<int16_t>(std::lround(kCarrierAmplitude * s));
        cosF32_[static_cast<size_t>(i)] = static_cast<float>(c);
    }

    // Design 4th-order Butterworth LPF at fc = 2.8 MHz for fs = 12 MHz (two biquad sections)
    auto designButterworth = [](double fc, double fs, double q, Biquad& bq) {
        const double k = std::tan(kPi * fc / fs);
        const double k2 = k * k;
        const double norm = 1.0 / (1.0 + k / q + k2);
        bq.b0 = k2 * norm;
        bq.b1 = 2.0 * bq.b0;
        bq.b2 = bq.b0;
        bq.a1 = 2.0 * (k2 - 1.0) * norm;
        bq.a2 = (1.0 - k / q + k2) * norm;
        bq.reset();
    };
    designButterworth(2.8e6, kSampleRate, 0.54119610, lpf1_);
    designButterworth(2.8e6, kSampleRate, 1.30656296, lpf2_);
}

void RfModulator::resetPhase() {
    rfPhaseLut_ = 0.0;
    audPhaseLut_ = 0.0;
    lpf1_.reset();
    lpf2_.reset();
}

void RfModulator::generateTestPatternGray(TestPattern pattern, std::vector<uint8_t>& outGray) {
    outGray.resize(static_cast<size_t>(kVideoWidth) * kVideoHeight);
    std::vector<uint8_t> row(static_cast<size_t>(kVideoWidth), 0);

    if (pattern == TestPattern::Asym) {
        // Matches fm_tv_test.py: narrow BLACK (left) | wide MID-GRAY (35%) | narrow WHITE (right)
        const int b1 = static_cast<int>(kVideoWidth * 0.18);
        const int b2 = static_cast<int>(kVideoWidth * 0.80);
        for (int x = 0; x < kVideoWidth; ++x) {
            if (x < b1) row[static_cast<size_t>(x)] = 0;
            else if (x < b2) row[static_cast<size_t>(x)] = static_cast<uint8_t>(std::lround(0.35 * 255.0));
            else row[static_cast<size_t>(x)] = 255;
        }
    } else {
        // 4 vertical grayscale bars: 0%, 33%, 67%, 100%
        constexpr uint8_t levels[4] = {0, 84, 171, 255};
        const int w = kVideoWidth / 4;
        for (int x = 0; x < kVideoWidth; ++x) {
            const int idx = std::min(3, x / w);
            row[static_cast<size_t>(x)] = levels[idx];
        }
    }

    for (int y = 0; y < kVideoHeight; ++y) {
        std::copy(row.begin(), row.end(), outGray.begin() + static_cast<size_t>(y) * kVideoWidth);
    }
}

void RfModulator::buildCompositeFrame(const uint8_t* gray,
                                      int lineLen,
                                      int totalLines,
                                      float blankVal,
                                      VsyncMode vsyncMode,
                                      std::vector<float>& outComp) const {
    const int sync = std::max(1, static_cast<int>(std::lround(lineLen * 4.7 / 63.556)));
    const int back = std::max(1, static_cast<int>(std::lround(lineLen * 4.7 / 63.556)));
    const int front = std::max(1, static_cast<int>(std::lround(lineLen * 1.5 / 63.556)));
    const int active = std::max(1, lineLen - sync - back - front);
    const int h1 = lineLen / 2;
    const int eq = std::max(1, static_cast<int>(std::lround(lineLen * 2.35 / 63.556)));

    const size_t nRf = static_cast<size_t>(totalLines) * static_cast<size_t>(lineLen);
    outComp.assign(nRf, blankVal);

    // Horizontal sync pulse at start of every line
    for (int line = 0; line < totalLines; ++line) {
        float* rowPtr = outComp.data() + static_cast<size_t>(line) * lineLen;
        std::fill_n(rowPtr, sync, 0.0f);
    }

    const int vbiLines = (vsyncMode == VsyncMode::None) ? 0 : 20;
    const int actLines = std::max(1, totalLines - vbiLines);

    // Precompute column index map matching np.linspace(0, VID_W-1, active).astype(int32)
    std::vector<int> colIdx(static_cast<size_t>(active));
    if (active == 1) {
        colIdx[0] = 0;
    } else {
        const double colScale = static_cast<double>(kVideoWidth - 1) / static_cast<double>(active - 1);
        for (int c = 0; c < active; ++c) {
            colIdx[static_cast<size_t>(c)] = static_cast<int>(c * colScale);
        }
    }

    const float lumScale = (1.0f - blankVal) / 255.0f;
    const double rowScale = (actLines > 1)
        ? (static_cast<double>(kVideoHeight - 1) / static_cast<double>(actLines - 1))
        : 0.0;

    for (int r = 0; r < actLines; ++r) {
        const int srcRow = static_cast<int>(r * rowScale);
        const uint8_t* srcPtr = gray + static_cast<size_t>(srcRow) * kVideoWidth;
        float* dstPtr = outComp.data() + static_cast<size_t>(vbiLines + r) * lineLen + sync + back;
        for (int c = 0; c < active; ++c) {
            dstPtr[c] = static_cast<float>(srcPtr[colIdx[static_cast<size_t>(c)]]) * lumScale + blankVal;
        }
    }

    if (vsyncMode == VsyncMode::Serrated && totalLines >= 9) {
        auto writeEqLine = [&](int lineIdx) {
            float* p = outComp.data() + static_cast<size_t>(lineIdx) * lineLen;
            std::fill_n(p, lineLen, blankVal);
            std::fill_n(p, eq, 0.0f);
            std::fill_n(p + h1, std::min(eq, lineLen - h1), 0.0f);
        };
        auto writeBroadLine = [&](int lineIdx) {
            float* p = outComp.data() + static_cast<size_t>(lineIdx) * lineLen;
            std::fill_n(p, lineLen, 0.0f);
            if (h1 >= sync) std::fill_n(p + (h1 - sync), sync, blankVal);
            if (lineLen >= sync) std::fill_n(p + (lineLen - sync), sync, blankVal);
        };
        for (int i = 0; i < 3; ++i) writeEqLine(i);
        for (int i = 3; i < 6; ++i) writeBroadLine(i);
        for (int i = 6; i < 9; ++i) writeEqLine(i);
    } else if (vsyncMode == VsyncMode::Simple && totalLines >= 6) {
        for (int i = 3; i < 6; ++i) {
            float* p = outComp.data() + static_cast<size_t>(i) * lineLen;
            std::fill_n(p, lineLen, blankVal);
            std::fill_n(p, std::max(0, lineLen - sync), 0.0f);
        }
    }
}

void RfModulator::applyTestLpf(std::vector<float>& baseband) {
    for (float& s : baseband) {
        s = lpf2_.process(lpf1_.process(s));
    }
}

int RfModulator::modulateFrame(const TuningParams& params,
                               const std::vector<uint8_t>& grayFrame,
                               const std::vector<float>& audioPcm,
                               std::vector<int16_t>& outIq) {
    const int lineLen = std::clamp(params.lineLen, 580, 900);
    const int totalLines = std::clamp(params.totalLines, 200, 340);
    const int nRf = lineLen * totalLines;

    outIq.resize(static_cast<size_t>(nRf) * 2);

    // Mode 2: Quiet Carrier / Mute Static (exact parity with mute_static.py)
    if (params.mode == TxMode::QuietCarrier) {
        const double audFreq = params.audioSubcarrierHz;
        const float audAmp = params.audioAmp;
        const bool useSub = (audFreq > 0.0 && audAmp > 0.0f);

        const double subStepLut = (static_cast<double>(kLutSize) * audFreq) / kSampleRate;
        const double rfSubScale = (static_cast<double>(kLutSize) * 25'000.0) / kSampleRate;

        double rfP = rfPhaseLut_;
        double audP = audPhaseLut_;
        int16_t* dst = outIq.data();

        for (int i = 0; i < nRf; ++i) {
            if (useSub) {
                audP = wrapLutPhase(audP + subStepLut);
                const float sub = audAmp * cosF32_[static_cast<size_t>(static_cast<int>(audP) & kLutMask)];
                rfP = wrapLutPhase(rfP + rfSubScale * static_cast<double>(sub));
            }
            const size_t idx = static_cast<size_t>(static_cast<int>(rfP) & kLutMask);
            dst[2 * i] = cosCarrierI16_[idx];
            dst[2 * i + 1] = sinCarrierI16_[idx];
        }

        rfPhaseLut_ = rfP;
        audPhaseLut_ = audP;
        return nRf;
    }

    // Video or TestPattern mode
    const uint8_t* grayPtr = nullptr;
    std::vector<uint8_t> fallbackGray;
    if (grayFrame.size() == static_cast<size_t>(kVideoWidth) * kVideoHeight) {
        grayPtr = grayFrame.data();
    } else {
        fallbackGray.assign(static_cast<size_t>(kVideoWidth) * kVideoHeight, 0);
        grayPtr = fallbackGray.data();
    }

    buildCompositeFrame(grayPtr, lineLen, totalLines, params.blankVal, params.vsyncMode, baseband_);

    // Center luminance around 0.0 so zero deviation sits at carrier center
    for (float& s : baseband_) {
        s -= 0.5f;
    }

    // Apply 2.8 MHz LPF in TestPattern mode (matches fm_tv_test.py)
    if (params.mode == TxMode::TestPattern) {
        applyTestLpf(baseband_);
    }

    // Optional FM audio subcarrier (default 5.5 MHz, +/-50 kHz deviation)
    const double audFreq = params.audioSubcarrierHz;
    const float audAmp = params.audioAmp;
    if (audFreq > 0.0 && audAmp > 0.0f) {
        const size_t nAud = audioPcm.empty() ? 1 : audioPcm.size();
        const double audScale = static_cast<double>(kLutSize) / kSampleRate;
        double audP = audPhaseLut_;

        for (int i = 0; i < nRf; ++i) {
            float sampleA = 0.0f;
            if (!audioPcm.empty() && params.mode == TxMode::Video) {
                const size_t aIdx = (static_cast<uint64_t>(i) * nAud) / static_cast<uint64_t>(nRf);
                sampleA = audioPcm[aIdx];
            }
            const double instFreq = audFreq + kAudioSubcarrierDevHz * static_cast<double>(sampleA);
            audP = wrapLutPhase(audP + audScale * instFreq);
            const size_t lutIdx = static_cast<size_t>(static_cast<int>(audP) & kLutMask);
            baseband_[static_cast<size_t>(i)] += audAmp * cosF32_[lutIdx];
        }
        audPhaseLut_ = audP;
    }

    // Main WBFM phase integration & interleaved CS16 I/Q LUT lookup
    const double devHz = params.signedDevHz();
    const double rfScale = (static_cast<double>(kLutSize) * devHz) / kSampleRate;
    double rfP = rfPhaseLut_;
    int16_t* dst = outIq.data();
    const float* bb = baseband_.data();

    for (int i = 0; i < nRf; ++i) {
        rfP = wrapLutPhase(rfP + rfScale * static_cast<double>(bb[i]));
        const size_t idx = static_cast<size_t>(static_cast<int>(rfP) & kLutMask);
        dst[2 * i] = cosI16_[idx];
        dst[2 * i + 1] = sinI16_[idx];
    }
    rfPhaseLut_ = rfP;

    return nRf;
}

} // namespace tv900
