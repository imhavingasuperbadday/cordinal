// CELT layer decoder facade (RFC 6716 section 4.3): pimpl over the algorithm in
// audio_opus_celt.cpp. Owns the overlap-add, energy-prediction and post-filter
// history that must persist across packets; State is a copyable snapshot of it.
#pragma once
#include "audio_opus_range.h"
#include <array>
#include <memory>
#include <vector>

namespace nativeaudio {
using CeltBands = std::array<int, 21>;
using CeltPulseTable = std::array<std::array<uint32_t, 178>, 177>;

// Shared RFC 6716 CELT primitives used by both the decoder (audio_opus_celt.cpp)
// and the encoder (encode/opus_encoder.cpp) to avoid duplicating code and the 126 KiB PVQ table.
const CeltPulseTable& CeltPulseCounts();
int CeltCosine(int angle);
int CeltLogTan(int sine, int cosine);
int CeltLogCost(unsigned count);

struct CeltAllocation {
    CeltBands shape{}, fine{}, priority{};
    int coded = 0, intensity = 0, balance = 0;
    bool dual = false;
};
struct CeltAllocCoder {
    bool (*skipBit)(void*) = nullptr;
    int (*intensity)(void*, int count) = nullptr;
    bool (*dualBit)(void*) = nullptr;
    void* ctx = nullptr;
};
CeltAllocation CeltAllocate(const CeltAllocCoder& coder, int first, int last, int channels, int lm, int trim,
                            int budget, const CeltBands& boost, const CeltBands& caps);

class OpusCelt {
public:
    OpusCelt();
    ~OpusCelt();
    // Clears overlap, energy and filter history for a fresh stream.
    void Reset();
    struct State;
    // Snapshot of all decoder state; needed to seek, since Opus packets have no
    // keyframe notion and depend on prior history.
    std::shared_ptr<const State> Save() const;
    void Load(const State& state);
    // Decodes one CELT frame (or the CELT high band of a hybrid frame) from
    // `range` into interleaved 48 kHz floats. `lm` selects the 120<<lm frame
    // size, `first`/`last` bound the coded CELT bands (0-21), `channels` is 1-2.
    bool Decode(OpusRange& range,unsigned channels,unsigned lm,unsigned first,unsigned last,std::vector<float>& out);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace nativeaudio
