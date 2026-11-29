// cordinal WavPack 4/5 lossless PCM encoder.
//
// Original implementation of the WavPack lossless bitstream: independent blocks (mono, stereo,
// and multichannel groups), joint mid/side stereo, multi-pass adaptive decorrelation (terms 18,
// 2, 3, -1), adaptive 3-median Rice entropy coding with zero-run suppression, extended 32-bit
// sent-bits support (ID_INT32_INFO + ID_WV_X_BITSTREAM), non-standard sample rate metadata, and
// per-block CRC verification.
#pragma once
#include <cstdint>
#include <string>

namespace cordinal::encode {

class WavPackEncoder {
public:
    static constexpr uint32_t kBlockFrames = 22050;

    static bool Supports(unsigned rate, unsigned channels, unsigned bits, uint64_t frames);

    WavPackEncoder(unsigned rate, unsigned channels, unsigned bits, uint64_t totalFrames);

    // Encodes one block of `n` interleaved signed integer PCM frames (1 <= n <= kBlockFrames)
    // starting at sample index `blockIndex`, appending one or more 'wvpk' blocks to `out`.
    void EncodeBlock(const int32_t* pcm, uint32_t n, uint64_t blockIndex, std::string& out);

private:
    unsigned rate_ = 0;
    unsigned channels_ = 0;
    unsigned bits_ = 0;
    uint64_t totalFrames_ = 0;
};

}  // namespace cordinal::encode
