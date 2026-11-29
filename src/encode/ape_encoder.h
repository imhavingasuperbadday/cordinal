// cordinal Monkey's Audio (APE v3.99, Normal level 2000) lossless encoder.
//
// Original implementation of Monkey's Audio v3.99: APE_DESCRIPTOR + APE_HEADER + seek table,
// stereo decorrelation, adaptive self/cross-channel predictor, 16-tap adaptive FIR filter,
// Schindler range coder with the 3.99 symbol model, DWORD-swapped frame bitstream, and
// per-frame PCM CRC-32.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace cordinal::encode {

class ApeEncoder {
public:
    static constexpr uint32_t kBlocksPerFrame = 73728;  // standard v3.99 Normal (level 2000)
    static constexpr uint16_t kVersion = 3990;
    static constexpr uint16_t kCompressionLevel = 2000;

    static bool Supports(unsigned rate, unsigned channels, unsigned bits, uint64_t frames);

    ApeEncoder(unsigned rate, unsigned channels, unsigned bits, uint64_t totalFrames);

    // Returns the total header + seek-table byte size (52 + 24 + frameCount * 4).
    size_t PrefixBytes() const { return 52 + 24 + (size_t)frameCount_ * 4; }
    uint32_t FrameCount() const { return frameCount_; }

    // Builds the complete APE_DESCRIPTOR + APE_HEADER + seek table once all frame offsets
    // and total compressed audio bytes are known.
    std::string Header(const std::vector<uint32_t>& frameOffsets, uint64_t totalAudioBytes) const;

    // Encodes one frame of `n` interleaved signed integer PCM frames (1 <= n <= kBlocksPerFrame)
    // into a 4-byte-aligned, DWORD-swapped APE frame in `out`.
    void EncodeFrame(const int32_t* pcm, uint32_t n, std::string& out);

private:
    unsigned rate_ = 0;
    unsigned channels_ = 0;
    unsigned bits_ = 0;
    uint64_t totalFrames_ = 0;
    uint32_t frameCount_ = 0;
    uint32_t finalFrameBlocks_ = 0;
};

}  // namespace cordinal::encode
