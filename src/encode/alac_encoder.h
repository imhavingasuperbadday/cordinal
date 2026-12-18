// cordinal ALAC (Apple Lossless) encoder.
//
// Original implementation of Apple's ALAC bitstream: 4096-frame blocks, 1..8 channels
// (WAVE/FLAC input mapped to ALAC element order), 16/20/24/32-bit integer PCM, stereo
// mid/side decorrelation, Levinson-Durbin initialized adaptive integer LPC prediction,
// adaptive Golomb-Rice residual coding with zero-run compression, and verbatim fallback.
#pragma once
#include "bitwriter.h"
#include <cstdint>
#include <string>
#include <vector>

namespace cordinal::encode {

class AlacEncoder {
public:
    static constexpr uint32_t kFrameLength = 4096;
    static constexpr uint8_t kHistoryMult = 40;
    static constexpr uint8_t kInitialHistory = 10;
    static constexpr uint8_t kKModifier = 14;

    static bool Supports(unsigned rate, unsigned channels, unsigned bits, uint64_t frames);

    AlacEncoder(unsigned rate, unsigned channels, unsigned bits);

    // Encodes one block of `n` interleaved integer PCM frames (1 <= n <= kFrameLength,
    // right-justified signed `bits`-bit samples in WAVE/FLAC channel order) into `packet`.
    void EncodeFrame(const int32_t* pcm, uint32_t n, std::string& packet);

    // Returns the 24-byte ALACSpecificConfig cookie for MP4/CAF containers.
    std::string SpecificConfig(uint32_t maxFrameBytes, uint32_t avgBitRate) const;

    uint32_t MaxFrameBytes() const { return maxFrameBytes_; }

private:
    unsigned rate_ = 0;
    unsigned channels_ = 0;
    unsigned bits_ = 0;
    uint32_t maxFrameBytes_ = 0;
    std::vector<int32_t> work_;
    BitWriter outBw_, bestBw_, trialBw_;
};

}  // namespace cordinal::encode
