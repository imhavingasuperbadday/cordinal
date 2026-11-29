// Native HE-AAC v1 (AAC-LC + SBR) and HE-AAC v2 (AAC-LC + SBR + PS) encoder.
//
// Original implementation of ISO/IEC 14496-3 Subpart 4 (SBR) and Subpart 8 (PS)
// encoding over cordinal's 24 kHz AAC-LC core: 64-band complex QMF analysis,
// 65-tap linear-phase 2:1 decimation, high-band envelope & noise-floor extraction,
// 20-band Parametric Stereo IID/ICC analysis, and explicit hierarchical MPEG-4
// AudioSpecificConfig generation for gapless M4A output at 48 kHz stereo.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace cordinal::encode {

class HeAacEncoder {
public:
    static constexpr int kSampleRate = 48000;
    static constexpr int kCoreRate = 24000;
    static constexpr int kFrameSamples = 2048;  // 48 kHz samples per access unit

    HeAacEncoder();
    ~HeAacEncoder();
    HeAacEncoder(const HeAacEncoder&) = delete;
    HeAacEncoder& operator=(const HeAacEncoder&) = delete;

    // `parametric_stereo == false` -> HE-AAC v1 (24 kHz stereo core + SBR).
    // `parametric_stereo == true`  -> HE-AAC v2 (24 kHz mono core + SBR + PS).
    bool Open(int bitrate_kbps, bool parametric_stereo);
    bool Ready() const { return ready_; }
    bool ParametricStereo() const { return ps_; }
    uint32_t DelaySamples() const;

    // Explicit hierarchical MPEG-4 AudioSpecificConfig for the M4A esds box.
    std::string AudioSpecificConfig() const;

    // Encodes one 2048-frame interleaved 48 kHz stereo float32 block into a raw
    // AAC+SBR(+PS) access unit (no ADTS header).
    bool Encode(const float* interleaved_2048, std::vector<uint8_t>& raw_frame);

    // Flushes encoder + filterbank latency, appending the remaining raw access units.
    bool Flush(std::vector<std::vector<uint8_t>>& frames);

private:
    struct Impl;
    Impl* impl_ = nullptr;
    bool ready_ = false;
    bool ps_ = false;
};

}  // namespace cordinal::encode
