#include "MediaDecoder.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <propvarutil.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace tv900 {

namespace {

std::string hrToString(HRESULT hr) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "0x%08lX", static_cast<unsigned long>(hr));
    return std::string(buf);
}

template <typename T>
void safeRelease(T*& ptr) {
    if (ptr) {
        ptr->Release();
        ptr = nullptr;
    }
}

// Studio-range Y (16..235) -> full-range uint8 (0..255) lookup table
const uint8_t* studioYToFullLut() {
    static uint8_t lut[256];
    static bool init = false;
    if (!init) {
        for (int i = 0; i < 256; ++i) {
            double v = (static_cast<double>(i) - 16.0) * (255.0 / 219.0);
            int clamped = static_cast<int>(std::lround(std::clamp(v, 0.0, 255.0)));
            lut[i] = static_cast<uint8_t>(clamped);
        }
        init = true;
    }
    return lut;
}

} // namespace

MediaDecoder::MediaDecoder() {
    HRESULT hr = MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET);
    mfInitialized_ = SUCCEEDED(hr);
}

MediaDecoder::~MediaDecoder() {
    close();
    if (mfInitialized_) {
        MFShutdown();
        mfInitialized_ = false;
    }
}

void MediaDecoder::close() {
    safeRelease(reader_);
    resetDecodedBuffers();
    srcWidth_ = 0;
    srcHeight_ = 0;
    videoDefaultStride_ = 0;
    hasAudio_ = false;
    durationSec_ = 0.0;
    currentTimeSec_ = 0.0;
}

void MediaDecoder::resetDecodedBuffers() {
    currentFrame_.assign(static_cast<size_t>(kVideoWidth) * kVideoHeight, 0);
    pendingFrame_.clear();
    pendingFrameTimeSec_ = -1.0;
    hasCurrentFrame_ = false;
    hasPendingFrame_ = false;
    videoEof_ = false;
    audioFifo_.clear();
    resamplePos_ = 0.0;
    lastMonoSample_ = 0.0f;
    audioEof_ = false;
}

bool MediaDecoder::open(const std::wstring& filePath, std::string& errorOut) {
    close();

    if (!mfInitialized_) {
        HRESULT hr = MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET);
        if (FAILED(hr)) {
            errorOut = "MFStartup failed (" + hrToString(hr) + ")";
            return false;
        }
        mfInitialized_ = true;
    }

    IMFAttributes* attrs = nullptr;
    HRESULT hr = MFCreateAttributes(&attrs, 2);
    if (FAILED(hr)) {
        errorOut = "MFCreateAttributes failed (" + hrToString(hr) + ")";
        return false;
    }

    // Enable Media Foundation's built-in color/format video processor
    attrs->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);

    hr = MFCreateSourceReaderFromURL(filePath.c_str(), attrs, &reader_);
    safeRelease(attrs);
    if (FAILED(hr) || !reader_) {
        errorOut = "Failed to open media file with Windows Media Foundation (" + hrToString(hr) + ")";
        return false;
    }

    // Disable all streams first, then enable only first video and optional first audio
    reader_->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);

    // Configure video stream
    hr = reader_->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), TRUE);
    if (FAILED(hr)) {
        errorOut = "File contains no decodable video stream (" + hrToString(hr) + ")";
        close();
        return false;
    }

    auto tryVideoSubtype = [&](const GUID& subtype) -> bool {
        IMFMediaType* reqType = nullptr;
        if (FAILED(MFCreateMediaType(&reqType))) return false;
        reqType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        reqType->SetGUID(MF_MT_SUBTYPE, subtype);
        HRESULT r = reader_->SetCurrentMediaType(
            static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), nullptr, reqType);
        safeRelease(reqType);
        return SUCCEEDED(r);
    };

    if (tryVideoSubtype(MFVideoFormat_NV12)) {
        videoIsNv12_ = true;
    } else if (tryVideoSubtype(MFVideoFormat_RGB32)) {
        videoIsNv12_ = false;
    } else {
        errorOut = "Unsupported video pixel format (neither NV12 nor RGB32 available)";
        close();
        return false;
    }

    IMFMediaType* actualVideoType = nullptr;
    hr = reader_->GetCurrentMediaType(
        static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), &actualVideoType);
    if (FAILED(hr) || !actualVideoType) {
        errorOut = "Could not query video media type (" + hrToString(hr) + ")";
        close();
        return false;
    }

    UINT32 w = 0, h = 0;
    MFGetAttributeSize(actualVideoType, MF_MT_FRAME_SIZE, &w, &h);
    srcWidth_ = static_cast<int>(w);
    srcHeight_ = static_cast<int>(h);

    UINT32 strideU32 = 0;
    if (SUCCEEDED(actualVideoType->GetUINT32(MF_MT_DEFAULT_STRIDE, &strideU32))) {
        videoDefaultStride_ = static_cast<int>(static_cast<INT32>(strideU32));
    } else {
        videoDefaultStride_ = videoIsNv12_ ? srcWidth_ : (srcWidth_ * 4);
    }
    safeRelease(actualVideoType);

    if (srcWidth_ <= 0 || srcHeight_ <= 0) {
        errorOut = "Invalid video frame dimensions";
        close();
        return false;
    }

    // Configure audio stream (optional - video-only MP4s are allowed)
    hasAudio_ = false;
    if (SUCCEEDED(reader_->SetStreamSelection(
            static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), TRUE))) {
        IMFMediaType* audioReq = nullptr;
        if (SUCCEEDED(MFCreateMediaType(&audioReq))) {
            audioReq->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
            audioReq->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Float);
            if (SUCCEEDED(reader_->SetCurrentMediaType(
                    static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), nullptr, audioReq))) {
                IMFMediaType* actualAudio = nullptr;
                if (SUCCEEDED(reader_->GetCurrentMediaType(
                        static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), &actualAudio))) {
                    UINT32 sr = kAudioSampleRate;
                    UINT32 ch = 1;
                    actualAudio->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &sr);
                    actualAudio->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &ch);
                    audioSrcRate_ = (sr > 0) ? static_cast<int>(sr) : kAudioSampleRate;
                    audioSrcChannels_ = (ch > 0) ? static_cast<int>(ch) : 1;
                    hasAudio_ = true;
                    safeRelease(actualAudio);
                }
            }
            safeRelease(audioReq);
        }
        if (!hasAudio_) {
            reader_->SetStreamSelection(
                static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), FALSE);
        }
    }

    // Query duration
    durationSec_ = 0.0;
    PROPVARIANT var;
    PropVariantInit(&var);
    if (SUCCEEDED(reader_->GetPresentationAttribute(
            static_cast<DWORD>(MF_SOURCE_READER_MEDIASOURCE), MF_PD_DURATION, &var))) {
        if (var.vt == VT_UI8) {
            durationSec_ = static_cast<double>(var.uhVal.QuadPart) * 1e-7;
        } else if (var.vt == VT_I8) {
            durationSec_ = static_cast<double>(var.hVal.QuadPart) * 1e-7;
        }
    }
    PropVariantClear(&var);

    resetDecodedBuffers();
    currentTimeSec_ = 0.0;

    // Pre-read first video frame so we have an image immediately
    if (readNextVideoSample()) {
        currentFrame_ = pendingFrame_;
        hasCurrentFrame_ = true;
        hasPendingFrame_ = false;
    }

    return true;
}

bool MediaDecoder::seekTo(double seconds) {
    if (!reader_) return false;
    if (seconds < 0.0) seconds = 0.0;
    if (durationSec_ > 0.0 && seconds > durationSec_) seconds = durationSec_;

    PROPVARIANT var;
    PropVariantInit(&var);
    var.vt = VT_I8;
    var.hVal.QuadPart = static_cast<LONGLONG>(seconds * 1e7);

    HRESULT hr = reader_->SetCurrentPosition(GUID_NULL, var);
    PropVariantClear(&var);
    if (FAILED(hr)) {
        return false;
    }

    resetDecodedBuffers();
    currentTimeSec_ = seconds;

    if (readNextVideoSample()) {
        currentFrame_ = pendingFrame_;
        hasCurrentFrame_ = true;
        hasPendingFrame_ = false;
    }
    return true;
}

void MediaDecoder::convertNv12ToGray(const uint8_t* data, int stride, std::vector<uint8_t>& dst) const {
    dst.resize(static_cast<size_t>(kVideoWidth) * kVideoHeight);
    const uint8_t* yLut = studioYToFullLut();
    const int absStride = std::abs(stride);

    for (int y = 0; y < kVideoHeight; ++y) {
        const double syF = (static_cast<double>(y) + 0.5) * srcHeight_ / kVideoHeight - 0.5;
        const int sy0 = std::clamp(static_cast<int>(std::floor(syF)), 0, srcHeight_ - 1);
        const int sy1 = std::min(sy0 + 1, srcHeight_ - 1);
        const float wy = static_cast<float>(std::clamp(syF - sy0, 0.0, 1.0));

        const uint8_t* row0 = (stride >= 0)
            ? (data + static_cast<size_t>(sy0) * absStride)
            : (data + static_cast<size_t>(srcHeight_ - 1 - sy0) * absStride);
        const uint8_t* row1 = (stride >= 0)
            ? (data + static_cast<size_t>(sy1) * absStride)
            : (data + static_cast<size_t>(srcHeight_ - 1 - sy1) * absStride);

        uint8_t* outRow = dst.data() + static_cast<size_t>(y) * kVideoWidth;

        for (int x = 0; x < kVideoWidth; ++x) {
            const double sxF = (static_cast<double>(x) + 0.5) * srcWidth_ / kVideoWidth - 0.5;
            const int sx0 = std::clamp(static_cast<int>(std::floor(sxF)), 0, srcWidth_ - 1);
            const int sx1 = std::min(sx0 + 1, srcWidth_ - 1);
            const float wx = static_cast<float>(std::clamp(sxF - sx0, 0.0, 1.0));

            const float p00 = static_cast<float>(yLut[row0[sx0]]);
            const float p01 = static_cast<float>(yLut[row0[sx1]]);
            const float p10 = static_cast<float>(yLut[row1[sx0]]);
            const float p11 = static_cast<float>(yLut[row1[sx1]]);

            const float top = p00 + (p01 - p00) * wx;
            const float bot = p10 + (p11 - p10) * wx;
            const float val = top + (bot - top) * wy;
            outRow[x] = static_cast<uint8_t>(std::clamp(static_cast<int>(val + 0.5f), 0, 255));
        }
    }
}

void MediaDecoder::convertRgb32ToGray(const uint8_t* data, int stride, std::vector<uint8_t>& dst) const {
    dst.resize(static_cast<size_t>(kVideoWidth) * kVideoHeight);
    const int absStride = std::abs(stride);

    for (int y = 0; y < kVideoHeight; ++y) {
        const int sy = std::clamp((y * srcHeight_) / kVideoHeight, 0, srcHeight_ - 1);
        const uint8_t* row = (stride >= 0)
            ? (data + static_cast<size_t>(sy) * absStride)
            : (data + static_cast<size_t>(srcHeight_ - 1 - sy) * absStride);
        uint8_t* outRow = dst.data() + static_cast<size_t>(y) * kVideoWidth;

        for (int x = 0; x < kVideoWidth; ++x) {
            const int sx = std::clamp((x * srcWidth_) / kVideoWidth, 0, srcWidth_ - 1);
            const uint8_t* px = row + sx * 4; // BGRA
            const int lum = (29 * px[0] + 150 * px[1] + 77 * px[2]) >> 8;
            outRow[x] = static_cast<uint8_t>(lum);
        }
    }
}

bool MediaDecoder::readNextVideoSample() {
    if (!reader_ || videoEof_) return false;

    for (int tries = 0; tries < 16; ++tries) {
        DWORD streamIndex = 0;
        DWORD flags = 0;
        LONGLONG timestamp100ns = 0;
        IMFSample* sample = nullptr;

        HRESULT hr = reader_->ReadSample(
            static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM),
            0,
            &streamIndex,
            &flags,
            &timestamp100ns,
            &sample);

        if (FAILED(hr)) {
            safeRelease(sample);
            videoEof_ = true;
            return false;
        }

        if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) {
            IMFMediaType* mt = nullptr;
            if (SUCCEEDED(reader_->GetCurrentMediaType(
                    static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), &mt))) {
                UINT32 w = 0, h = 0;
                MFGetAttributeSize(mt, MF_MT_FRAME_SIZE, &w, &h);
                if (w > 0 && h > 0) {
                    srcWidth_ = static_cast<int>(w);
                    srcHeight_ = static_cast<int>(h);
                }
                UINT32 s = 0;
                if (SUCCEEDED(mt->GetUINT32(MF_MT_DEFAULT_STRIDE, &s))) {
                    videoDefaultStride_ = static_cast<int>(static_cast<INT32>(s));
                }
                safeRelease(mt);
            }
        }

        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
            safeRelease(sample);
            videoEof_ = true;
            return false;
        }

        if (!sample) {
            continue;
        }

        IMFMediaBuffer* buf = nullptr;
        hr = sample->ConvertToContiguousBuffer(&buf);
        if (SUCCEEDED(hr) && buf) {
            IMF2DBuffer* buf2d = nullptr;
            if (SUCCEEDED(buf->QueryInterface(IID_PPV_ARGS(&buf2d))) && buf2d) {
                BYTE* scan0 = nullptr;
                LONG pitch = 0;
                if (SUCCEEDED(buf2d->Lock2D(&scan0, &pitch)) && scan0) {
                    if (videoIsNv12_) {
                        convertNv12ToGray(scan0, static_cast<int>(pitch), pendingFrame_);
                    } else {
                        convertRgb32ToGray(scan0, static_cast<int>(pitch), pendingFrame_);
                    }
                    buf2d->Unlock2D();
                    pendingFrameTimeSec_ = static_cast<double>(timestamp100ns) * 1e-7;
                    hasPendingFrame_ = true;
                }
                safeRelease(buf2d);
            } else {
                BYTE* ptr = nullptr;
                DWORD maxLen = 0, curLen = 0;
                if (SUCCEEDED(buf->Lock(&ptr, &maxLen, &curLen)) && ptr) {
                    if (videoIsNv12_) {
                        convertNv12ToGray(ptr, videoDefaultStride_, pendingFrame_);
                    } else {
                        convertRgb32ToGray(ptr, videoDefaultStride_, pendingFrame_);
                    }
                    buf->Unlock();
                    pendingFrameTimeSec_ = static_cast<double>(timestamp100ns) * 1e-7;
                    hasPendingFrame_ = true;
                }
            }
            safeRelease(buf);
        }

        safeRelease(sample);
        if (hasPendingFrame_) {
            return true;
        }
    }

    return false;
}

bool MediaDecoder::readNextAudioSample() {
    if (!reader_ || !hasAudio_ || audioEof_) return false;

    for (int tries = 0; tries < 8; ++tries) {
        DWORD streamIndex = 0;
        DWORD flags = 0;
        LONGLONG timestamp100ns = 0;
        IMFSample* sample = nullptr;

        HRESULT hr = reader_->ReadSample(
            static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM),
            0,
            &streamIndex,
            &flags,
            &timestamp100ns,
            &sample);

        if (FAILED(hr)) {
            safeRelease(sample);
            audioEof_ = true;
            return false;
        }

        if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) {
            IMFMediaType* mt = nullptr;
            if (SUCCEEDED(reader_->GetCurrentMediaType(
                    static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), &mt))) {
                UINT32 sr = kAudioSampleRate;
                UINT32 ch = 1;
                mt->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &sr);
                mt->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &ch);
                if (sr > 0) audioSrcRate_ = static_cast<int>(sr);
                if (ch > 0) audioSrcChannels_ = static_cast<int>(ch);
                safeRelease(mt);
            }
        }

        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
            safeRelease(sample);
            audioEof_ = true;
            return false;
        }

        if (!sample) continue;

        IMFMediaBuffer* buf = nullptr;
        hr = sample->ConvertToContiguousBuffer(&buf);
        if (SUCCEEDED(hr) && buf) {
            BYTE* ptr = nullptr;
            DWORD maxLen = 0, curLen = 0;
            if (SUCCEEDED(buf->Lock(&ptr, &maxLen, &curLen)) && ptr && curLen >= sizeof(float)) {
                const float* pcm = reinterpret_cast<const float*>(ptr);
                const int channels = std::max(1, audioSrcChannels_);
                const int totalFloats = static_cast<int>(curLen / sizeof(float));
                const int numFrames = totalFloats / channels;

                if (numFrames > 0) {
                    // Mix down to mono
                    std::vector<float> mono(static_cast<size_t>(numFrames));
                    const float invCh = 1.0f / static_cast<float>(channels);
                    for (int i = 0; i < numFrames; ++i) {
                        float sum = 0.0f;
                        for (int c = 0; c < channels; ++c) {
                            sum += pcm[i * channels + c];
                        }
                        mono[static_cast<size_t>(i)] = std::clamp(sum * invCh, -1.0f, 1.0f);
                    }

                    // Fast linear resample to kAudioSampleRate (48 kHz)
                    if (audioSrcRate_ == kAudioSampleRate) {
                        for (float s : mono) {
                            audioFifo_.push_back(s);
                        }
                    } else {
                        const double step = static_cast<double>(audioSrcRate_) / static_cast<double>(kAudioSampleRate);
                        double pos = resamplePos_;
                        while (pos < static_cast<double>(numFrames)) {
                            float s = 0.0f;
                            if (pos < 0.0) {
                                const float frac = static_cast<float>(pos + 1.0);
                                s = lastMonoSample_ + (mono[0] - lastMonoSample_) * frac;
                            } else {
                                const int i0 = static_cast<int>(pos);
                                const int i1 = i0 + 1;
                                const float frac = static_cast<float>(pos - i0);
                                if (i1 < numFrames) {
                                    s = mono[static_cast<size_t>(i0)] +
                                        (mono[static_cast<size_t>(i1)] - mono[static_cast<size_t>(i0)]) * frac;
                                } else {
                                    // Save fractional tail for next buffer
                                    break;
                                }
                            }
                            audioFifo_.push_back(s);
                            pos += step;
                        }
                        resamplePos_ = pos - static_cast<double>(numFrames);
                        lastMonoSample_ = mono.back();
                    }
                }
                buf->Unlock();
            }
            safeRelease(buf);
        }

        safeRelease(sample);
        return true;
    }

    return false;
}

bool MediaDecoder::nextFrame(double dtSec,
                             bool paused,
                             bool loop,
                             std::vector<uint8_t>& outGray,
                             std::vector<float>& outAudio,
                             int audioSamplesNeeded) {
    outAudio.assign(static_cast<size_t>(std::max(1, audioSamplesNeeded)), 0.0f);

    if (!reader_) {
        outGray.assign(static_cast<size_t>(kVideoWidth) * kVideoHeight, 0);
        return false;
    }

    if (paused) {
        if (hasCurrentFrame_) {
            outGray = currentFrame_;
        } else {
            outGray.assign(static_cast<size_t>(kVideoWidth) * kVideoHeight, 0);
        }
        return true;
    }

    currentTimeSec_ += dtSec;

    // Advance video until pending frame is ahead of currentTimeSec_
    while (!videoEof_) {
        if (!hasPendingFrame_) {
            if (!readNextVideoSample()) {
                break;
            }
        }
        if (pendingFrameTimeSec_ <= currentTimeSec_ + 0.004) {
            currentFrame_.swap(pendingFrame_);
            hasCurrentFrame_ = true;
            hasPendingFrame_ = false;
        } else {
            break;
        }
    }

    // Handle EOF + looping seamlessly
    if (videoEof_) {
        if (loop) {
            if (!seekTo(0.0)) {
                return false;
            }
        } else {
            if (hasCurrentFrame_) {
                outGray = currentFrame_;
            }
            return false;
        }
    }

    if (hasCurrentFrame_) {
        outGray = currentFrame_;
    } else {
        outGray.assign(static_cast<size_t>(kVideoWidth) * kVideoHeight, 0);
    }

    // Pull audio samples matching dtSec
    if (hasAudio_ && audioSamplesNeeded > 0) {
        int guard = 0;
        while (static_cast<int>(audioFifo_.size()) < audioSamplesNeeded && !audioEof_ && guard < 32) {
            if (!readNextAudioSample()) break;
            ++guard;
        }
        const int take = std::min(audioSamplesNeeded, static_cast<int>(audioFifo_.size()));
        for (int i = 0; i < take; ++i) {
            outAudio[static_cast<size_t>(i)] = audioFifo_.front();
            audioFifo_.pop_front();
        }
    }

    return true;
}

} // namespace tv900
