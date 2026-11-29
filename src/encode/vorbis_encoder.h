// cordinal Ogg Vorbis I encoder (48 kHz stereo, gapless).
//
// Original implementation of the Xiph Vorbis I specification: 2048-sample MDCT (reusing
// cordinal's AVX2/SSE2 DCT-IV), hierarchical Bark-spaced Floor 1 spectral envelope, polar
// stereo coupling, multi-pass cascade Residue 2 vector quantization with custom Huffman
// codebooks, per-frame rate control, and exact gapless Ogg framing.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace cordinal::encode {

class VorbisEncoder {
public:
    static constexpr unsigned kSampleRate = 48000;
    static constexpr unsigned kChannels = 2;
    static constexpr unsigned kShortBlock = 256;
    static constexpr unsigned kLongBlock = 2048;
    static constexpr unsigned kHopSamples = kLongBlock / 2;  // 1024 samples per packet

    VorbisEncoder();
    ~VorbisEncoder();
    VorbisEncoder(const VorbisEncoder&) = delete;
    VorbisEncoder& operator=(const VorbisEncoder&) = delete;

    // bitrateKbps: target nominal bitrate in kbit/s (64..320).
    bool Open(unsigned bitrateKbps);
    bool Ready() const { return ready_; }

    // Builds the three Vorbis I header packets: identification (type 1), comment (type 3),
    // and setup (type 5, containing codebooks, Floor 1, Residue 2, Mapping 0, Mode 0).
    std::string IdentHeader() const;
    std::string CommentHeader(const std::vector<std::string>& comments) const;
    std::string SetupHeader() const;

    // Encodes one 2048-sample stereo window (`left[2048]`, `right[2048]`) into a Vorbis I
    // audio packet. Adjacent calls advance by kHopSamples (1024) samples.
    bool EncodeWindow(const float* left, const float* right, std::string& packet);

private:
    struct Impl;
    Impl* impl_ = nullptr;
    bool ready_ = false;
    unsigned bitrate_ = 0;
};

}  // namespace cordinal::encode
