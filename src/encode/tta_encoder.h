// cordinal True Audio (TTA1) lossless encoder.
//
// Original implementation of the TTA1 format: fixed-duration independent frames (256/245 s),
// channel decorrelation, fixed first-order predictor, 8-tap adaptive sign-sign LMS filter,
// dual-k adaptive Rice coding (LSB-first), and per-frame CRC-32.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace cordinal::encode {

class TtaEncoder {
public:
    static bool Supports(unsigned rate, unsigned channels, unsigned bits, uint64_t frames);
    static uint32_t FrameSamples(unsigned rate) { return (uint32_t)((uint64_t)rate * 256 / 245); }

    TtaEncoder(unsigned rate, unsigned channels, unsigned bits, uint32_t totalFrames);

    // Builds the 22-byte TTA1 header (with header CRC-32).
    std::string Header() const;

    // Builds the seek table (frameCount * 4 bytes + 4-byte CRC-32) from the recorded frame sizes.
    std::string SeekTable(const std::vector<uint32_t>& frameSizes) const;

    // Encodes one frame of `n` interleaved signed integer PCM samples into `frame` (including
    // its trailing 4-byte CRC-32).
    void EncodeFrame(const int32_t* pcm, uint32_t n, std::string& frame);

    uint32_t SamplesPerFrame() const { return frameSamples_; }
    uint32_t FrameCount() const { return frameCount_; }

private:
    unsigned rate_ = 0;
    unsigned channels_ = 0;
    unsigned bits_ = 0;
    uint32_t totalFrames_ = 0;
    uint32_t frameSamples_ = 0;
    uint32_t frameCount_ = 0;
};

}  // namespace cordinal::encode
