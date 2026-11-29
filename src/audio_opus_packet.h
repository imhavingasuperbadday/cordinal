// RFC 6716 packet framing, also used for Ogg/WebM duration and index validation.
// OpusPacket parses one self-contained Opus packet with zero heap allocations: TOC byte,
// optional frame count and padding, then per-frame length coding (codes 0-3), exposing
// the individual frame payloads plus the packet's 48 kHz sample count.
#pragma once
#include <array>
#include <cstdint>
#include <span>

namespace nativeaudio {
struct OpusPacket {
    // TOC byte: config in bits 3-7, stereo flag in bit 2, frame code in bits 0-1.
    uint8_t toc = 0;
    // Total duration in 48 kHz samples across all frames.
    unsigned samples = 0;
    unsigned frameCount = 0;
    // Payload span of each frame, in order (RFC 6716 limits a packet to 48 frames).
    std::array<std::span<const uint8_t>, 48> frameData{};

    std::span<const std::span<const uint8_t>> Frames() const { return {frameData.data(), frameCount}; }

    // Validate packet framing and compute its 48 kHz sample count without materializing spans.
    static bool ParseSamples(std::span<const uint8_t> bytes, unsigned& outSamples);
    bool Parse(std::span<const uint8_t> bytes);
};
}  // namespace nativeaudio
