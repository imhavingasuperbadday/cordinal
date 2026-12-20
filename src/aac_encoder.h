// In-process AAC-LC and MP3 encoding, shared by exports, device copies and browser data saver.
// The codec sources are built into cordinal (encode/); no system encoder or external process is
// used. PCM arrives as 48 kHz stereo float32 (direct pipeline) or 16-bit PCM chunks and leaves
// as ADTS or raw MP3 frames.
#pragma once
#include "encode/aac_lc_encoder.h"
#include "encode/mp3_encoder.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <functional>
#include <vector>

namespace aac {
using Sender = std::function<bool(const char*, size_t)>;
constexpr unsigned kEncoderDelay = 3072;  // priming and MDCT overlap, trimmed by the M4A writer
// The MP3 encoder's input sample n decodes as sample n + kMp3Latency of a decoder's raw output, which
// includes the 529 samples every MP3 decoder adds (measured by cross-correlation; the gapless check
// in the cord-conversion suite holds it). A LAME header records the rest as the encoder delay, and
// gapless copies end with kMp3Latency samples of silence so the last real sample is encoded.
constexpr unsigned kMp3Latency = 1057, kMp3Delay = kMp3Latency - 529;

class Encoder {
public:
    Encoder() = default;
    Encoder(const Encoder&) = delete;
    Encoder& operator=(const Encoder&) = delete;

    bool Open(unsigned kbps, bool mp3 = false) {
        if (open_) return false;
        if (mp3) {
            if (!mp3_.Open(48000, 2, (int)kbps)) return false;
            block_ = (size_t)mp3_.SamplesPerFrame();
        } else {
            if (!aac_.Open(48000, 2, (int)kbps)) return false;
            block_ = (size_t)aac_.SamplesPerFrame();
        }
        open_ = true;
        return block_ > 0 && block_ <= left_.size();
    }

    // Direct 48 kHz interleaved float32 stereo input: skips int16 quantization/dequantization.
    bool WriteFloat(const float* interleaved, size_t frameCount, const Sender& send, const std::atomic<bool>& cancel) {
        if (!open_ || finished_) return false;
        for (size_t at = 0; at < frameCount && !cancel;) {
            const size_t n = std::min(block_ - used_, frameCount - at);
            const float* src = interleaved + at * 2;
            for (size_t i = 0; i < n; ++i) {
                const float l = src[i * 2], r = src[i * 2 + 1];
                left_[used_ + i] = std::isfinite(l) ? std::clamp(l, -1.f, 1.f) : 0.f;
                right_[used_ + i] = std::isfinite(r) ? std::clamp(r, -1.f, 1.f) : 0.f;
            }
            used_ += n;
            at += n;
            frames += n;
            if (used_ == block_ && !Emit(send, cancel)) return false;
        }
        return !cancel;
    }

    // Feed `count` frames of stereo silence without allocating a temporary buffer.
    bool WriteSilence(size_t frameCount, const Sender& send, const std::atomic<bool>& cancel) {
        if (!open_ || finished_) return false;
        while (frameCount && !cancel) {
            const size_t n = std::min(block_ - used_, frameCount);
            std::fill(left_.begin() + used_, left_.begin() + used_ + n, 0.f);
            std::fill(right_.begin() + used_, right_.begin() + used_ + n, 0.f);
            used_ += n;
            frameCount -= n;
            frames += n;
            if (used_ == block_ && !Emit(send, cancel)) return false;
        }
        return !cancel;
    }

    bool Write(const char* bytes, size_t size, const Sender& send, const std::atomic<bool>& cancel) {
        if (!open_ || finished_ || size % 4) return false;
        for (size_t at = 0; at < size && !cancel;) {
            const size_t n = std::min(block_ - used_, (size - at) / 4);
            for (size_t i = 0; i < n; ++i) {
                const auto* p = (const uint8_t*)bytes + at + i * 4;
                const int16_t l = (int16_t)(p[0] | p[1] << 8);
                const int16_t r = (int16_t)(p[2] | p[3] << 8);
                left_[used_ + i] = (float)(l / 32768.0);
                right_[used_ + i] = (float)(r / 32768.0);
            }
            used_ += n;
            at += n * 4;
            frames += n;
            if (used_ == block_ && !Emit(send, cancel)) return false;
        }
        return !cancel;
    }

    bool Finish(const Sender& send, const std::atomic<bool>& cancel) {
        if (!open_ || finished_ || cancel) return false;
        if (used_) {
            std::fill(left_.begin() + used_, left_.begin() + block_, 0.f);
            std::fill(right_.begin() + used_, right_.begin() + block_, 0.f);
            if (!Emit(send, cancel)) return false;
        }
        if (aac_.Ready()) {
            std::vector<std::vector<uint8_t>> tail;
            aac_.Flush(tail);
            for (const auto& frame : tail)
                if (cancel || (!frame.empty() && !send((const char*)frame.data(), frame.size()))) return false;
        } else if (mp3_.Ready()) {
            std::vector<std::vector<uint8_t>> tail;
            mp3_.Flush(tail);
            for (const auto& frame : tail)
                if (cancel || (!frame.empty() && !send((const char*)frame.data(), frame.size()))) return false;
        }
        finished_ = true;
        return !cancel;
    }

    uint64_t frames = 0;

private:
    bool Emit(const Sender& send, const std::atomic<bool>& cancel) {
        if (cancel) return false;
        const float* channels[]{left_.data(), right_.data()};
        frame_.clear();
        const bool ok = aac_.Ready() ? aac_.Encode(channels, frame_) : mp3_.Encode(channels, frame_);
        used_ = 0;
        if (!ok) return false;
        return frame_.empty() || send((const char*)frame_.data(), frame_.size());
    }

    cordinal::encode::AacLcEncoder aac_;
    cordinal::encode::Mp3Encoder mp3_;
    size_t block_ = 0, used_ = 0;
    bool open_ = false, finished_ = false;
    std::array<float, 1152> left_{}, right_{};
    std::vector<uint8_t> frame_;
};
}  // namespace aac
