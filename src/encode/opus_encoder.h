// cordinal Opus (CELT-only fullband) encoder.
//
// Original implementation of the RFC 6716 section 4.1 range encoder and section 4.3
// CELT music layer (48 kHz, 20 ms frames, mono or stereo, 32..510 kbit/s). Shares the
// normative CELT band/allocation/energy tables (../audio_opus_tables.h) and the shared
// AVX2/SSE2 DCT-IV transform (../audio_mdct.h) with cordinal's own decoder.
#pragma once
#include <cstdint>
#include <vector>

namespace cordinal::encode {

class OpusEncoder {
public:
    static constexpr int kSampleRate = 48000;
    static constexpr int kFrameSamples = 960;  // 20 ms at 48 kHz (CELT lm = 3)
    // Algorithmic MDCT overlap delay (2.5 ms = 2,500,000 ns exact). Recorded in OpusHead's
    // PreSkip and WebM's CodecDelay so decoders trim the lead-in sample-accurately.
    static constexpr uint16_t kEncoderDelay = 120;

    OpusEncoder();
    ~OpusEncoder();
    OpusEncoder(const OpusEncoder&) = delete;
    OpusEncoder& operator=(const OpusEncoder&) = delete;

    // channels: 1 or 2. bitrateKbps: target payload bitrate in kbit/s (32..510).
    bool Open(int channels, int bitrateKbps);
    bool Ready() const { return ready_; }
    int SamplesPerFrame() const { return kFrameSamples; }
    int SampleRate() const { return kSampleRate; }
    int Channels() const { return channels_; }
    int Bitrate() const { return bitrate_; }

    // Encodes one 960-sample block per channel into a single RFC 6716 Opus packet
    // (TOC byte followed by the CELT payload). Overwrites `packet`.
    bool Encode(const float* const* channelData, std::vector<uint8_t>& packet);

private:
    struct Impl;
    Impl* impl_ = nullptr;
    bool ready_ = false;
    int channels_ = 0;
    int bitrate_ = 0;
};

}  // namespace cordinal::encode
