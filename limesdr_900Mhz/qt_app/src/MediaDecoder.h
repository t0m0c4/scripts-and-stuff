#pragma once

#include "TuningConfig.h"

#include <cstdint>
#include <deque>
#include <string>
#include <vector>

struct IMFSourceReader;

namespace tv900 {

/**
 * Self-contained Windows Media Foundation MP4/video decoder.
 * Decodes video to 640x233 uint8 grayscale frames and audio to 48 kHz mono float32 PCM
 * using only built-in Windows OS libraries (zero FFmpeg dependency).
 */
class MediaDecoder {
public:
    MediaDecoder();
    ~MediaDecoder();

    MediaDecoder(const MediaDecoder&) = delete;
    MediaDecoder& operator=(const MediaDecoder&) = delete;

    bool open(const std::wstring& filePath, std::string& errorOut);
    void close();
    bool isOpen() const { return reader_ != nullptr; }

    bool seekTo(double seconds);

    // Pull one grayscale frame (kVideoWidth x kVideoHeight) and `audioSamplesNeeded`
    // 48 kHz mono float32 PCM samples corresponding to advancing media time by `dtSec`.
    // Returns false only if EOF is reached with loop == false (or fatal decode error).
    bool nextFrame(double dtSec,
                   bool paused,
                   bool loop,
                   std::vector<uint8_t>& outGray,
                   std::vector<float>& outAudio,
                   int audioSamplesNeeded);

    double durationSec() const { return durationSec_; }
    double currentTimeSec() const { return currentTimeSec_; }
    bool hasAudio() const { return hasAudio_; }
    int sourceWidth() const { return srcWidth_; }
    int sourceHeight() const { return srcHeight_; }

private:
    bool readNextVideoSample();
    bool readNextAudioSample();
    void convertNv12ToGray(const uint8_t* data, int stride, std::vector<uint8_t>& dst) const;
    void convertRgb32ToGray(const uint8_t* data, int stride, std::vector<uint8_t>& dst) const;
    void resetDecodedBuffers();

    bool mfInitialized_ = false;
    IMFSourceReader* reader_ = nullptr;

    bool videoIsNv12_ = true;
    int srcWidth_ = 0;
    int srcHeight_ = 0;
    int videoDefaultStride_ = 0;

    bool hasAudio_ = false;
    int audioSrcRate_ = kAudioSampleRate;
    int audioSrcChannels_ = 1;

    double durationSec_ = 0.0;
    double currentTimeSec_ = 0.0;

    // Video frame cache for timestamp-accurate pacing at arbitrary fV
    std::vector<uint8_t> currentFrame_;
    std::vector<uint8_t> pendingFrame_;
    double pendingFrameTimeSec_ = -1.0;
    bool hasCurrentFrame_ = false;
    bool hasPendingFrame_ = false;
    bool videoEof_ = false;

    // Resampled 48 kHz mono float32 audio FIFO
    std::deque<float> audioFifo_;
    double resamplePos_ = 0.0;
    float lastMonoSample_ = 0.0f;
    bool audioEof_ = false;
};

} // namespace tv900
