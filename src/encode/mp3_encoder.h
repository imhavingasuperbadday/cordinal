// cordinal MP3 (MPEG-1 Layer III) encoder.
//
// The encoder is written from the ISO/IEC 11172-3 transform, quantization and
// bitstream definitions. The only tables imported from the decoder are the
// normative Huffman code trees, the prototype filter and the scalefactor-band
// edges, all of which are format data rather than decoder logic.
#pragma once
#include <cstdint>
#include <vector>

namespace cordinal::encode {

class Mp3Encoder {
public:
    Mp3Encoder();
    ~Mp3Encoder();
    Mp3Encoder(const Mp3Encoder&) = delete;
    Mp3Encoder& operator=(const Mp3Encoder&) = delete;

    // sample_rate: 32000, 44100 or 48000. channels: 1 or 2.
    // bitrate: a standard MPEG-1 Layer III rate in kbit/s.
    bool Open(int sample_rate, int channels, int bitrate);
    int SamplesPerFrame() const { return 1152; }

    // Encodes one 1152-sample frame (planar float per channel). May leave
    // `frame` empty while filling the lookahead/bit-reservoir buffer.
    bool Encode(const float* const* channel_data, std::vector<uint8_t>& frame);
    bool Ready() const { return ready_; }
    void Flush(std::vector<std::vector<uint8_t>>& tail);

private:
    struct Impl;
    Impl* impl_ = nullptr;
    bool ready_ = false;
};

}  // namespace cordinal::encode
