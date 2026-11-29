// Native WMA Standard v2 (codec 0x0161) encoder at 48 kHz stereo.
//
// Original implementation of WMA v2 fixed-block (2048-sample) encoding with sine-window
// forward MDCT (shared with nativeaudio::Mdct), adaptive mid/side stereo, perceptual VLC
// differential exponents, exact binary-searched gain rate control, and run/level Huffman
// coding using cordinal's normative WMA/AAC tables.
#pragma once
#include <cstdint>
#include <vector>

namespace cordinal::encode {

class WmaEncoder {
public:
    static constexpr int kSampleRate = 48000;
    static constexpr int kChannels = 2;
    static constexpr int kFrameSamples = 2048;

    WmaEncoder();
    ~WmaEncoder();
    WmaEncoder(const WmaEncoder&) = delete;
    WmaEncoder& operator=(const WmaEncoder&) = delete;

    // bitrate_kbps: e.g. 128 or 192 (must be >= 96 for noise-free fixed-block book 4/5 mode).
    bool Open(int bitrate_kbps);
    bool Ready() const { return ready_; }
    uint16_t BlockAlign() const;
    uint32_t AvgBytesPerSec() const;

    // Encodes one 2048-frame interleaved 48 kHz stereo float32 block into a fixed-size
    // `BlockAlign()`-byte WMA v2 frame. First call should be preceded by one priming call
    // or EncodePriming() so WmaDecoder's 2-frame startup skip lands on sample 0.
    bool EncodePriming(std::vector<uint8_t>& frame);
    bool Encode(const float* interleaved_2048, std::vector<uint8_t>& frame);
    bool Flush(std::vector<uint8_t>& frame);

private:
    struct Impl;
    Impl* impl_ = nullptr;
    bool ready_ = false;
};

}  // namespace cordinal::encode
