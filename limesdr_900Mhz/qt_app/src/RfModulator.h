#pragma once

#include "TuningConfig.h"

#include <array>
#include <cstdint>
#include <vector>

namespace tv900 {

/**
 * Real-time baseband composite video + FM audio subcarrier + WBFM IQ modulator.
 * Exact C++ port of fm_tv_play.py, fm_tv_test.py, and mute_static.py.
 */
class RfModulator {
public:
    RfModulator();

    void resetPhase();

    // Generate a grayscale preview buffer (kVideoWidth x kVideoHeight) for TestPattern mode.
    static void generateTestPatternGray(TestPattern pattern, std::vector<uint8_t>& outGray);

    // Modulate one complete frame (video or test pattern) or quiet-carrier block into
    // interleaved CS16 I/Q samples (`outIq.size() == 2 * nSamples`).
    // Returns the number of complex RF samples produced.
    int modulateFrame(const TuningParams& params,
                      const std::vector<uint8_t>& grayFrame,
                      const std::vector<float>& audioPcm,
                      std::vector<int16_t>& outIq);

private:
    void buildCompositeFrame(const uint8_t* gray,
                             int lineLen,
                             int totalLines,
                             float blankVal,
                             VsyncMode vsyncMode,
                             std::vector<float>& outComp) const;

    void applyTestLpf(std::vector<float>& baseband);

    std::array<int16_t, kLutSize> cosI16_{};
    std::array<int16_t, kLutSize> sinI16_{};
    std::array<int16_t, kLutSize> cosCarrierI16_{};
    std::array<int16_t, kLutSize> sinCarrierI16_{};
    std::array<float, kLutSize> cosF32_{};

    // Continuous phase accumulators in LUT units [0, kLutSize)
    double rfPhaseLut_ = 0.0;
    double audPhaseLut_ = 0.0;

    // Reusable scratch buffer
    std::vector<float> baseband_;

    // 4th-order Butterworth 2.8 MHz low-pass filter state (2 cascaded biquads)
    struct Biquad {
        double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
        double z1 = 0.0, z2 = 0.0;
        float process(float x) {
            double y = b0 * x + z1;
            z1 = b1 * x - a1 * y + z2;
            z2 = b2 * x - a2 * y;
            return static_cast<float>(y);
        }
        void reset() { z1 = z2 = 0.0; }
    };
    Biquad lpf1_{};
    Biquad lpf2_{};
};

} // namespace tv900
