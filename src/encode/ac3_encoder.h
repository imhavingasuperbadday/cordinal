// Native AC-3 (Dolby Digital, bsid=8) and E-AC-3 (Dolby Digital Plus, bsid=16) encoder,
// following ETSI TS 102 366 clauses 4, 6 and Annex E.
//
// Encodes 48 kHz stereo float32 PCM into constant-bitrate 6-block syncframes (1536 samples
// per frame) using a KBD alpha=5 windowed 512-point MDCT (shared with nativeaudio::Mdct),
// adaptive differential D15/D25/D45 exponents, exact ETSI masking & bit-allocation rate control,
// grouped & symmetric mantissa packing, and valid CRC-1/CRC-2 checksums.
#pragma once
#include <cstdint>
#include <vector>

namespace cordinal::encode {

class Ac3Encoder {
public:
    static constexpr int kSampleRate = 48000;
    static constexpr int kChannels = 2;
    static constexpr int kBlockSamples = 256;
    static constexpr int kBlocksPerFrame = 6;
    static constexpr int kFrameSamples = kBlockSamples * kBlocksPerFrame;  // 1536
    static constexpr int kDelaySamples = 256;  // 1 MDCT overlap block

    Ac3Encoder();
    ~Ac3Encoder();
    Ac3Encoder(const Ac3Encoder&) = delete;
    Ac3Encoder& operator=(const Ac3Encoder&) = delete;

    // `enhanced == false` -> standard AC-3 (bsid=8, .ac3).
    // `enhanced == true`  -> E-AC-3 (bsid=16, .eac3).
    // Supports standard 48 kHz bitrates (e.g. 192, 256 kb/s).
    bool Open(int bitrate_kbps, bool enhanced);
    bool Ready() const { return ready_; }
    bool Enhanced() const { return enhanced_; }
    int FrameBytes() const;

    // Encodes one 1536-frame interleaved 48 kHz stereo float32 block into one complete syncframe.
    bool Encode(const float* interleaved_1536, std::vector<uint8_t>& frame);

    // Flushes the final 256-sample MDCT overlap into one trailing frame.
    bool Flush(std::vector<uint8_t>& frame);

private:
    struct Impl;
    Impl* impl_ = nullptr;
    bool ready_ = false;
    bool enhanced_ = false;
};

}  // namespace cordinal::encode
