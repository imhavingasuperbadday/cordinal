// Native Musepack SV8 (MPCK) encoder at 48 kHz stereo.
//
// Original implementation of Musepack StreamVersion 8 encoding: 32-band MPEG-1 polyphase
// analysis filterbank (36 slots = 1152 samples/frame, matching MpcDecoder's 481-sample
// filterbank delay), mid/side stereo per subband, 3-part scale factors, perceptual
// subband resolution allocation, and SV8 keyframe/packet bitstream coding (enumerated
// combinadic codes, adaptive-context Huffman books, and SV8 packet framing).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace cordinal::encode {

class MpcEncoder {
public:
    static constexpr int kSampleRate = 48000;
    static constexpr int kChannels = 2;
    static constexpr int kFrameSamples = 1152;  // 36 slots x 32 subbands
    static constexpr int kDelaySamples = 481;   // MPEG-1 polyphase analysis+synthesis delay
    static constexpr int kFramesPerPacket = 16; // SV8 AP packet grouping (perPacketLog4 = 2)

    MpcEncoder();
    ~MpcEncoder();
    MpcEncoder(const MpcEncoder&) = delete;
    MpcEncoder& operator=(const MpcEncoder&) = delete;

    // bitrate_kbps: target average bitrate (e.g. 160 or 224 kb/s).
    bool Open(int bitrate_kbps);
    bool Ready() const { return ready_; }

    // Build the SV8 "SH" (Stream Header) packet for `total_samples` real 48 kHz frames.
    std::string StreamHeaderPacket(uint64_t total_samples) const;
    // Build the SV8 "SE" (Stream End) packet.
    static std::string StreamEndPacket();

    // Feed one 1152-frame interleaved 48 kHz stereo float32 block. When a 16-frame AP packet
    // completes, `ap_packet` receives the complete "AP" packet bytes (otherwise cleared).
    bool EncodeFrame(const float* interleaved_1152, std::string& ap_packet);

    // Flush any remaining frames in the current AP packet (after caller has fed any delay/tail frames).
    bool FinishPacket(std::string& ap_packet);

private:
    struct Impl;
    Impl* impl_ = nullptr;
    bool ready_ = false;
};

}  // namespace cordinal::encode
