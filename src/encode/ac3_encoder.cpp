// Native AC-3 (bsid=8) and E-AC-3 (bsid=16) encoder following ETSI TS 102 366.
#include "ac3_encoder.h"
#include "bitwriter.h"
#include "../audio_ac3_tables.h"
#include "../audio_bits.h"
#include "../audio_kernels.h"
#include "../audio_mdct.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <emmintrin.h>
#include <numbers>

namespace cordinal::encode {
namespace {

using namespace nativeaudio;

constexpr unsigned kChBwCod = 48;                // end = 73 + 3*48 = 217 bins (~20.3 kHz at 48 kHz)
constexpr unsigned kEndBin = 73 + 3 * kChBwCod;  // 217 (216 = 72*3 = 36*6 = 18*12: exact for D15/D25/D45)

// Standard AC-3 48 kHz bitrate table (ETSI TS 102 366 Table 4.18).
constexpr int kBitrates[19] = {32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384, 448, 512, 576, 640};

// E-AC-3 frame-level exponent strategy table (ETSI TS 102 366 Table E.2.14, expstre=0).
constexpr uint8_t kFrameExp[32][6] = {
    {1,0,0,0,0,0},{1,0,0,0,0,3},{1,0,0,0,2,0},{1,0,0,0,3,3},{2,0,0,2,0,0},{2,0,0,2,0,3},
    {2,0,0,3,2,0},{2,0,0,3,3,3},{2,0,1,0,0,0},{2,0,2,0,0,3},{2,0,2,0,2,0},{2,0,2,0,3,3},
    {2,0,3,2,0,0},{2,0,3,2,0,3},{2,0,3,3,2,0},{2,0,3,3,3,3},{3,1,0,0,0,0},{3,1,0,0,0,3},
    {3,2,0,0,2,0},{3,2,0,0,3,3},{3,2,0,2,0,0},{3,2,0,2,0,3},{3,2,0,3,2,0},{3,2,0,3,3,3},
    {3,3,1,0,0,0},{3,3,2,0,0,3},{3,3,2,0,2,0},{3,3,2,0,3,3},{3,3,3,2,0,0},{3,3,3,2,0,3},
    {3,3,3,3,2,0},{3,3,3,3,3,3},
};

constexpr auto MakeBandEdges() {
    std::array<unsigned, 51> edges{};
    for (unsigned band = 0; band < 50; ++band)
        edges[band + 1] = edges[band] + (band < 28 ? 1 : band < 35 ? 3 : band < 41 ? 6 : band < 45 ? 12 : 24);
    return edges;
}
constexpr auto kEdges = MakeBandEdges();

constexpr auto MakeBandOfBin() {
    std::array<uint8_t, 256> map{};
    for (unsigned band = 0; band < 50; ++band)
        for (unsigned bin = kEdges[band]; bin < kEdges[band + 1] && bin < 256; ++bin) map[bin] = (uint8_t)band;
    return map;
}
constexpr auto kBandOfBin = MakeBandOfBin();

constexpr uint8_t kAllocation[64] = {
    0, 1, 1, 1, 1, 1, 2, 2, 3, 3, 3, 4, 4, 5, 5, 6, 6, 6, 6, 7, 7, 7, 7, 8, 8, 8, 8, 9, 9, 9, 9, 10,
    10, 10, 10, 11, 11, 11, 11, 12, 12, 12, 12, 13, 13, 13, 13, 14, 14, 14, 14, 14, 14, 14, 14, 15, 15, 15, 15, 15, 15, 15, 15, 15,
};

// Exact ETSI TS 102 366 Clause 4.5 bit allocation matching Ac3Decoder/Eac3Decoder::Allocation::Compute.
// Precomputes the SNR-independent base masking curve once per fresh exponent block.
void ComputeBaseMask(const uint8_t exponent[256], unsigned end_bin, int base_mask[50]) {
    std::array<int, 50> energy{}, excitation{};
    auto psd = [&](unsigned bin) { return 3072 - 128 * (int)exponent[bin]; };
    const unsigned last_band = (unsigned)kBandOfBin[end_bin - 1] + 1;
    for (unsigned band = 0; band < std::min(last_band, 28u); ++band) energy[band] = psd(band);
    for (unsigned band = 28; band < last_band; ++band) {
        const unsigned start = kEdges[band], stop = std::min(end_bin, kEdges[band + 1]);
        int val = psd(start);
        for (unsigned bin = start + 1; bin < stop; ++bin) {
            const int other = psd(bin);
            const int dist = std::min(std::abs(val - other) >> 1, 255);
            val = std::max(val, other) + ac3data::logAdd[dist];
        }
        energy[band] = val;
    }

    constexpr int kSlowDecay = 19, kFastDecay = 83, kSlowGain = 1240, kKnee = 2304, kFgain = 128 * (4 + 1);
    int low = 0, fast = 768, slow = 768;
    auto lowpass = [&](unsigned band) {
        if (band >= 20) low = std::max(0, low - 128);
        else if (energy[band + 1] == energy[band] + 256) low = band < 7 ? 384 : 320;
        else if (energy[band] > energy[band + 1]) low = std::max(0, low - 64);
    };
    for (unsigned band = 0; band < 2; ++band) {
        lowpass(band);
        excitation[band] = energy[band] - kFgain - low;
    }
    unsigned begin = 7;
    for (unsigned band = 2; band < 7; ++band) {
        lowpass(band);
        fast = energy[band] - kFgain;
        slow = energy[band] - kSlowGain;
        excitation[band] = fast - low;
        if (energy[band] <= energy[band + 1]) {
            begin = band + 1;
            break;
        }
    }
    for (unsigned band = begin; band < last_band; ++band) {
        fast = std::max(fast - kFastDecay, energy[band] - kFgain);
        slow = std::max(slow - kSlowDecay, energy[band] - kSlowGain);
        if (band < 22) {
            lowpass(band);
            excitation[band] = std::max(fast - low, slow);
        } else {
            excitation[band] = std::max(fast, slow);
        }
    }
    for (unsigned band = 0; band < last_band; ++band) {
        const int excite = excitation[band] + std::max(0, kKnee - energy[band]) / 4;
        base_mask[band] = std::max(excite, (int)ac3data::hearing0[band]);
    }
}

void ApplyBap(const uint8_t exponent[256], const int base_mask[50], unsigned end_bin,
              unsigned coarse, unsigned fine, uint8_t bap[256]) {
    if (coarse == 0 && fine == 0) {
        std::memset(bap, 0, end_bin);
        return;
    }
    constexpr int kFloor = -2048;
    const unsigned last_band = (unsigned)kBandOfBin[end_bin - 1] + 1;
    const int snr = ((int)coarse * 16 + (int)fine - 240) * 4;
    for (unsigned band = 0; band < last_band; ++band) {
        const int mask = (std::max(0, base_mask[band] - snr - kFloor) & 0x1FE0) + kFloor;
        const unsigned start = kEdges[band], stop = std::min(end_bin, kEdges[band + 1]);
        for (unsigned bin = start; bin < stop; ++bin)
            bap[bin] = kAllocation[std::clamp(((3072 - ((int)exponent[bin] << 7)) - mask) >> 5, 0, 63)];
    }
}

struct ChanBapCost {
    unsigned bits = 0, n1 = 0, n2 = 0, n4 = 0;
};

ChanBapCost ApplyBapCount(const uint8_t exponent[256], const int base_mask[50], unsigned end_bin,
                          unsigned coarse, unsigned fine) {
    ChanBapCost out{};
    if (coarse == 0 && fine == 0) return out;
    static constexpr uint8_t kDirect[16] = {0, 0, 0, 3, 0, 4, 5, 6, 7, 8, 9, 10, 11, 12, 14, 16};
    constexpr int kFloor = -2048;
    const unsigned last_band = (unsigned)kBandOfBin[end_bin - 1] + 1;
    const int snr = ((int)coarse * 16 + (int)fine - 240) * 4;
    for (unsigned band = 0; band < last_band; ++band) {
        const int mask = (std::max(0, base_mask[band] - snr - kFloor) & 0x1FE0) + kFloor;
        const unsigned start = kEdges[band], stop = std::min(end_bin, kEdges[band + 1]);
        for (unsigned bin = start; bin < stop; ++bin) {
            const uint8_t b = kAllocation[std::clamp(((3072 - ((int)exponent[bin] << 7)) - mask) >> 5, 0, 63)];
            out.bits += kDirect[b];
            out.n1 += (b == 1);
            out.n2 += (b == 2);
            out.n4 += (b == 4);
        }
    }
    return out;
}

constexpr float kPow2[25] = {
    1.0f, 2.0f, 4.0f, 8.0f, 16.0f, 32.0f, 64.0f, 128.0f, 256.0f, 512.0f, 1024.0f, 2048.0f, 4096.0f,
    8192.0f, 16384.0f, 32768.0f, 65536.0f, 131072.0f, 262144.0f, 524288.0f, 1048576.0f,
    2097152.0f, 4194304.0f, 8388608.0f, 16777216.0f
};

uint16_t StepCrcBack(uint16_t crc) {
    return (crc & 1u) ? (uint16_t)((crc >> 1) ^ 0xC002u) : (uint16_t)(crc >> 1);
}

// Quantize a single normalized coefficient v in [-1, 1] for symmetric quantizers (levels = 3, 5, 7, 11, 15).
inline unsigned QuantSym(float v, int levels) {
    const float x = (v * (float)levels + (float)(levels - 1)) * 0.5f;
    const int d = (int)(x >= 0.0f ? (x + 0.5f) : (x - 0.5f));
    return (unsigned)std::clamp(d, 0, levels - 1);
}

// Encode differential exponents for one channel under strategy `strat` (1=D15, 2=D25, 3=D45),
// updating `out_exp[0..kEndBin-1]` to the exact decoded exponents and writing packed 7-bit groups.
unsigned EncodeChannelExponents(const uint8_t raw[256], unsigned strat, uint8_t out_exp[256],
                                uint8_t& exp0_out, uint8_t groups_out[76]) {
    const unsigned group = 1u << (strat - 1);  // 1, 2, or 4
    const unsigned num_step_exps = (kEndBin - 1) / group;
    const unsigned num_groups = num_step_exps / 3;  // exact since 216 is divisible by 3, 6, 12

    std::array<int, 217> vals{};
    vals[0] = std::min<int>(raw[0], 15);
    for (unsigned g = 0; g < num_step_exps; ++g) {
        int mn = 24;
        for (unsigned k = 0; k < group; ++k) mn = std::min<int>(mn, raw[1 + g * group + k]);
        vals[1 + g] = mn;
    }

    // Enforce |delta| <= 2 by only decreasing exponents (never increasing, so mantissas never clip).
    for (int i = (int)num_step_exps - 1; i >= 0; --i)
        if (vals[i] > vals[i + 1] + 2) vals[i] = vals[i + 1] + 2;
    if (vals[0] > 15) vals[0] = 15;
    for (unsigned i = 1; i <= num_step_exps; ++i)
        if (vals[i] > vals[i - 1] + 2) vals[i] = vals[i - 1] + 2;

    exp0_out = (uint8_t)vals[0];
    out_exp[0] = (uint8_t)vals[0];
    int prev = vals[0];
    for (unsigned g = 0; g < num_groups; ++g) {
        int d[3]{};
        for (int j = 0; j < 3; ++j) {
            const int cur = vals[1 + g * 3 + (unsigned)j];
            d[j] = std::clamp(cur - prev, -2, 2);
            prev += d[j];
            for (unsigned k = 0; k < group; ++k)
                out_exp[1 + (g * 3 + (unsigned)j) * group + k] = (uint8_t)prev;
        }
        groups_out[g] = (uint8_t)((d[0] + 2) * 25 + (d[1] + 2) * 5 + (d[2] + 2));
    }
    return num_groups;
}

}  // namespace

struct Ac3Encoder::Impl {
    bool enhanced = false;
    int bitrate = 192;
    unsigned frmsizecod = 20;  // 192 kbps @ 48 kHz
    unsigned frame_bytes = 768;
    unsigned crc1_bytes = 480;
    uint16_t crc1_basis[16]{};

    Mdct mdct;
    BitWriter bw;
    std::array<float, 256> window{};
    float prev_pcm[2][256]{};
    bool flushed = false;
    uint64_t frames_in = 0;

    void InitWindow() {
        mdct.Init(512);
        // Exact KBD alpha=5 half-window matching audio_ac3.cpp:SetupTransforms.
        double total = 0.0, cumulative[256]{};
        for (unsigned i = 0; i <= 256; ++i) {
            const double x = 2.0 * i / 256.0 - 1.0;
            const double z = std::numbers::pi * 5.0 * std::sqrt(std::max(0.0, 1.0 - x * x));
            double sum = 1.0, term = 1.0;
            for (unsigned k = 1; k < 40; ++k) {
                term *= z * z / (4.0 * k * k);
                sum += term;
                if (term < sum * 1e-16) break;
            }
            total += sum;
            if (i < 256) cumulative[i] = total;
        }
        for (unsigned i = 0; i < 256; ++i) window[i] = (float)std::sqrt(cumulative[i] / total);
    }

    void InitCrc1Basis() {
        // Precompute backward-shift GF(2) basis for (crc1_bytes - 4) * 8 bits so that
        // Crc16(frame + 2, crc1_bytes - 2) == 0 holds identically for AC-3 CRC-1.
        const size_t back_bits = (size_t)(crc1_bytes - 4) * 8;
        for (int b = 0; b < 16; ++b) {
            uint16_t v = (uint16_t)(1u << b);
            for (size_t i = 0; i < back_bits; ++i) v = StepCrcBack(v);
            crc1_basis[b] = v;
        }
    }

    uint16_t ComputeCrc1(const uint8_t* frame) const {
        const uint16_t raw = Crc16(frame + 4, crc1_bytes - 4);
        uint16_t crc1 = 0;
        for (int b = 0; b < 16; ++b)
            if (raw & (1u << b)) crc1 ^= crc1_basis[b];
        return crc1;
    }

    // Exact forward MDCT matching audio_ac3.cpp:Synthesize() with unity gain (fused SSE2 window+fold).
    void ForwardMdct(const float* prev, const float* cur, float out[256]) {
        const float* win = window.data();
        alignas(16) float z[256];
        for (int i = 0; i < 128; i += 4) {
            const int rev = 124 - i;
            const __m128 wRev = _mm_loadu_ps(win + rev);
            const __m128 wRevr = _mm_shuffle_ps(wRev, wRev, _MM_SHUFFLE(0, 1, 2, 3));
            const __m128 cRev = _mm_loadu_ps(cur + rev);
            const __m128 cRevr = _mm_shuffle_ps(cRev, cRev, _MM_SHUFFLE(0, 1, 2, 3));
            const __m128 a = _mm_mul_ps(_mm_loadu_ps(cur + 128 + i), wRevr);
            const __m128 b = _mm_mul_ps(cRevr, _mm_loadu_ps(win + 128 + i));
            _mm_store_ps(z + i, _mm_add_ps(a, b));

            const int revP = 252 - i;
            const __m128 pHi = _mm_mul_ps(_mm_loadu_ps(prev + revP), _mm_loadu_ps(win + revP));
            const __m128 pHir = _mm_shuffle_ps(pHi, pHi, _MM_SHUFFLE(0, 1, 2, 3));
            const __m128 pLo = _mm_mul_ps(_mm_loadu_ps(prev + i), _mm_loadu_ps(win + i));
            _mm_store_ps(z + 128 + i, _mm_sub_ps(pHir, pLo));
        }
        mdct.Dct(z, out);
        const __m128 vScale = _mm_set1_ps(1.0f / 256.0f);
        const __m128 vLo = _mm_set1_ps(-0.999999f);
        const __m128 vHi = _mm_set1_ps(0.999999f);
        for (int i = 0; i < 256; i += 4) {
            const __m128 v = _mm_mul_ps(_mm_loadu_ps(out + i), vScale);
            _mm_storeu_ps(out + i, _mm_min_ps(_mm_max_ps(v, vLo), vHi));
        }
    }

    void WriteBlockMantissas(BitWriter& out, const float spec[2][256], const uint8_t exp[2][256],
                             const uint8_t bap[2][256]) const {
        // Pass 1: collect grouped quantizer digits (bap 1, 2, 4) into stack buffers (zero heap allocs).
        uint8_t g1[516], g2[516], g4[514];
        size_t n1 = 0, n2 = 0, n4 = 0;
        for (int ch = 0; ch < 2; ++ch) {
            for (unsigned bin = 0; bin < kEndBin; ++bin) {
                const uint8_t b = bap[ch][bin];
                if (b != 1 && b != 2 && b != 4) continue;
                const float v = std::clamp(spec[ch][bin] * kPow2[exp[ch][bin]], -1.0f, 1.0f);
                if (b == 1) g1[n1++] = (uint8_t)QuantSym(v, 3);
                else if (b == 2) g2[n2++] = (uint8_t)QuantSym(v, 5);
                else g4[n4++] = (uint8_t)QuantSym(v, 11);
            }
        }
        while (n1 % 3) g1[n1++] = 1;
        while (n2 % 3) g2[n2++] = 2;
        while (n4 % 2) g4[n4++] = 5;

        // Pass 2: emit codewords in exact ReadMantissas order.
        size_t i1 = 0, i2 = 0, i4 = 0;
        for (int ch = 0; ch < 2; ++ch) {
            for (unsigned bin = 0; bin < kEndBin; ++bin) {
                const uint8_t b = bap[ch][bin];
                if (b == 0) continue;
                if (b == 1) {
                    if (i1 % 3 == 0)
                        out.PutMasked((uint32_t)(g1[i1] * 9 + g1[i1 + 1] * 3 + g1[i1 + 2]), 5);
                    ++i1;
                } else if (b == 2) {
                    if (i2 % 3 == 0)
                        out.PutMasked((uint32_t)(g2[i2] * 25 + g2[i2 + 1] * 5 + g2[i2 + 2]), 7);
                    ++i2;
                } else if (b == 4) {
                    if (i4 % 2 == 0)
                        out.PutMasked((uint32_t)(g4[i4] * 11 + g4[i4 + 1]), 7);
                    ++i4;
                } else {
                    const float v = std::clamp(spec[ch][bin] * kPow2[exp[ch][bin]], -1.0f, 1.0f);
                    if (b == 3) {
                        out.PutMasked(QuantSym(v, 7), 3);
                    } else if (b == 5) {
                        out.PutMasked(QuantSym(v, 15), 4);
                    } else {
                        const unsigned width = b == 14 ? 14u : b == 15 ? 16u : (unsigned)(b - 1);
                        const int32_t half = 1 << (width - 1);
                        const float scaled = v * (float)half;
                        const int32_t q = std::clamp((int32_t)(scaled >= 0.0f ? (scaled + 0.5f) : (scaled - 0.5f)), -half, half - 1);
                        const uint32_t mask = (width == 32) ? 0xFFFFFFFFu : ((1u << width) - 1u);
                        out.PutMasked((uint32_t)q & mask, width);
                    }
                }
            }
        }
    }

    bool EncodeFrame(const float* interleaved_1536, std::vector<uint8_t>& out_frame) {
        // 1. Deinterleave and compute 6 blocks x 2 channels MDCT spectra.
        float spec[6][2][256]{};
        for (int blk = 0; blk < 6; ++blk) {
            float cur[2][256];
            const float* src = interleaved_1536 + blk * 256 * 2;
            for (int i = 0; i < 256; ++i) {
                const float l = src[i * 2], r = src[i * 2 + 1];
                cur[0][i] = Finite(l) ? std::clamp(l, -1.0f, 1.0f) : 0.0f;
                cur[1][i] = Finite(r) ? std::clamp(r, -1.0f, 1.0f) : 0.0f;
            }
            for (int ch = 0; ch < 2; ++ch) {
                ForwardMdct(prev_pcm[ch], cur[ch], spec[blk][ch]);
                std::memcpy(prev_pcm[ch], cur[ch], sizeof(prev_pcm[ch]));
            }
        }

        // 2. Compute ideal per-bin raw exponents directly from IEEE-754 float exponents.
        uint8_t raw_exp[6][2][256]{};
        for (int blk = 0; blk < 6; ++blk) {
            for (int ch = 0; ch < 2; ++ch) {
                for (unsigned bin = 0; bin < kEndBin; ++bin) {
                    const float a = std::fabs(spec[blk][ch][bin]);
                    if (a < 5.96e-8f) {
                        raw_exp[blk][ch][bin] = 24;
                    } else {
                        uint32_t bits;
                        std::memcpy(&bits, &a, 4);
                        int e = std::clamp(126 - (int)((bits >> 23) & 0xFFu), 0, 24);
                        if (e > 0 && a * kPow2[e] >= 0.999999f) --e;
                        raw_exp[blk][ch][bin] = (uint8_t)e;
                    }
                }
            }
        }

        // 3. Choose exponent strategies per channel: encode fresh D25 on block 0 and block 3
        //    (and any intermediate block with a sharp transient jump), reusing otherwise.
        //    For E-AC-3, map to the best-fitting ETSI Table E.2.14 frame strategy (expstre=0) for
        //    full interoperability with FFmpeg and hardware decoders (also saves 14 bits/frame).
        uint8_t strat[6][2]{};
        uint8_t frm_exp_idx[2]{};
        uint8_t dec_exp[6][2][256]{};
        uint8_t exp0[6][2]{};
        uint8_t exp_groups[6][2][76]{};
        uint8_t exp_group_n[6][2]{};

        for (int ch = 0; ch < 2; ++ch) {
            if (!enhanced) {
                strat[0][ch] = 2;  // D25 on block 0
                for (int blk = 1; blk < 6; ++blk) {
                    if (blk == 3) {
                        strat[blk][ch] = 2;  // refresh at frame midpoint
                    } else {
                        int max_drop = 0;
                        for (unsigned bin = 0; bin < kEndBin; ++bin)
                            max_drop = std::max(max_drop, (int)raw_exp[blk - 1][ch][bin] - (int)raw_exp[blk][ch][bin]);
                        strat[blk][ch] = (max_drop >= 5) ? 3u : 0u;  // D45 on sudden transients, else REUSE
                    }
                }
            } else {
                bool jump[6]{};
                for (int blk = 1; blk < 6; ++blk) {
                    int max_drop = 0;
                    for (unsigned bin = 0; bin < kEndBin; ++bin)
                        max_drop = std::max(max_drop, (int)raw_exp[blk - 1][ch][bin] - (int)raw_exp[blk][ch][bin]);
                    jump[blk] = max_drop >= 5;
                }
                uint8_t idx = 4;  // {2,0,0,2,0,0} default (D25 on blk 0 and blk 3)
                if (jump[1]) idx = 31;                   // {3,3,3,3,3,3}
                else if (jump[2] && jump[4]) idx = jump[5] ? 11 : 10;  // {2,0,2,0,2,0} / {2,0,2,0,3,3}
                else if (jump[2]) idx = jump[5] ? 13 : 12;             // {2,0,3,2,0,0} / {2,0,3,2,0,3}
                else if (jump[4]) idx = jump[5] ? 7 : 6;               // {2,0,0,3,2,0} / {2,0,0,3,3,3}
                else if (jump[5]) idx = 5;                             // {2,0,0,2,0,3}
                frm_exp_idx[ch] = idx;
                for (int blk = 0; blk < 6; ++blk) strat[blk][ch] = kFrameExp[idx][blk];
            }
            // Take min raw exponent across each sharing run so reused exponents never clip.
            for (int blk = 0; blk < 6;) {
                int run_end = blk + 1;
                while (run_end < 6 && strat[run_end][ch] == 0) ++run_end;
                uint8_t shared[256];
                std::memcpy(shared, raw_exp[blk][ch], 256);
                for (int r = blk + 1; r < run_end; ++r)
                    for (unsigned bin = 0; bin < kEndBin; ++bin)
                        shared[bin] = std::min(shared[bin], raw_exp[r][ch][bin]);
                exp_group_n[blk][ch] = (uint8_t)EncodeChannelExponents(shared, strat[blk][ch], dec_exp[blk][ch],
                                                                       exp0[blk][ch], exp_groups[blk][ch]);
                for (int r = blk + 1; r < run_end; ++r)
                    std::memcpy(dec_exp[r][ch], dec_exp[blk][ch], 256);
                blk = run_end;
            }
        }

        // 4. Count exact non-mantissa (header + per-block side info + exponents + auxdatae) bits.
        unsigned fixed_bits = 0;
        if (!enhanced) {
            // AC-3 header: 48 + 3(acmod) + 2(dsurmod) + 1(lfe) + 5(dialnorm) + 3(flags) + 2(copy/orig) + 3(tc/addbsi) = 67 bits
            fixed_bits = 67;
            for (int blk = 0; blk < 6; ++blk) {
                fixed_bits += 2 + 2 + 1;                      // blksw, dithflag, dynrnge
                fixed_bits += (blk == 0) ? 2u : 1u;           // cplstre (+ cplinu)
                fixed_bits += (blk == 0) ? 5u : 1u;           // rematstr (+ 4 flags)
                fixed_bits += 4;                              // chexpstr[0..1]
                for (int ch = 0; ch < 2; ++ch) {
                    if (strat[blk][ch])
                        fixed_bits += 6 + 4 + (unsigned)exp_group_n[blk][ch] * 7 + 2;
                }
                fixed_bits += (blk == 0) ? 12u : 1u;          // baie (+ 11 params)
                fixed_bits += (blk == 0) ? 21u : 1u;          // snroffste (+ 6 + 4 + 3 + 4 + 3)
                fixed_bits += 1 + 1;                          // deltbaie, skiple
            }
            fixed_bits += 1;  // auxdatae
        } else {
            // E-AC-3 header: 16(sync)+2(strmtyp)+3(subid)+11(frmsiz)+2(fscod)+2(numblkscod)+3(acmod)+1(lfe)+5(bsid)
            //              + 5(dialnorm)+1(compre)+1(mixmdate)+1(infomdate)+1(addbsie) = 54 bits
            // Audio frame hdr: 2(snroffststr)+1(transproc)+1(blksw)+1(dith)+1(bamode)+1(fgain)+1(dbafld)+1(skip)+1(spxatten)
            //                + 1(expstre=0)+1(ahte) + 6(cplinu0 + 5*cplstre) + 10(frmchexpstr) + 10(convexpstr)
            //                + 10(frmSnr) + 1(blkstrtinfoe) = 49 bits
            fixed_bits = 54 + 49;
            for (int blk = 0; blk < 6; ++blk) {
                fixed_bits += 1;                              // dynrnge
                fixed_bits += 1;                              // spx (blk==0 ? spxinu : spxstre)
                fixed_bits += (blk == 0) ? 4u : 1u;           // remat (blk==0 ? 4 flags : rematstr)
                for (int ch = 0; ch < 2; ++ch) {
                    if (strat[blk][ch])
                        fixed_bits += 6 + 4 + (unsigned)exp_group_n[blk][ch] * 7 + 2;
                }
                fixed_bits += 1;                              // convsnroffste (strmtyp==0)
            }
            fixed_bits += 1;  // auxdatae
        }

        const unsigned avail_bits = (frame_bytes - 2) * 8;
        if (fixed_bits > avail_bits) return false;
        const unsigned mantissa_budget = avail_bits - fixed_bits;

        // 5. Precompute SNR-independent psychoacoustic base masks once per fresh exponent block,
        //    then binary search SNR offset (coarse*16 + fine in 0..1023) to fill frame without overflow.
        int base_mask[6][2][50]{};
        for (int blk = 0; blk < 6; ++blk)
            for (int ch = 0; ch < 2; ++ch)
                if (strat[blk][ch] || blk == 0)
                    ComputeBaseMask(dec_exp[blk][ch], kEndBin, base_mask[blk][ch]);

        auto evalSnr = [&](unsigned snr_idx) -> unsigned {
            const unsigned c = snr_idx >> 4, f = snr_idx & 15u;
            unsigned total = 0;
            ChanBapCost last[2]{};
            for (int blk = 0; blk < 6; ++blk) {
                if (blk == 0 || strat[blk][0]) last[0] = ApplyBapCount(dec_exp[blk][0], base_mask[blk][0], kEndBin, c, f);
                if (blk == 0 || strat[blk][1]) last[1] = ApplyBapCount(dec_exp[blk][1], base_mask[blk][1], kEndBin, c, f);
                total += last[0].bits + last[1].bits
                       + ((last[0].n1 + last[1].n1 + 2u) / 3u) * 5u
                       + ((last[0].n2 + last[1].n2 + 2u) / 3u) * 7u
                       + ((last[0].n4 + last[1].n4 + 1u) / 2u) * 7u;
            }
            return total;
        };

        unsigned lo = 0, hi = 1023, best_snr = 0;
        while (lo <= hi) {
            const unsigned mid = (lo + hi) / 2;
            if (evalSnr(mid) <= mantissa_budget) {
                best_snr = mid;
                lo = mid + 1;
            } else {
                if (mid == 0) break;
                hi = mid - 1;
            }
        }
        const unsigned coarse = best_snr >> 4;
        const unsigned fine = best_snr & 15u;
        uint8_t bap[6][2][256]{};
        for (int blk = 0; blk < 6; ++blk) {
            for (int ch = 0; ch < 2; ++ch) {
                if (blk == 0 || strat[blk][ch]) ApplyBap(dec_exp[blk][ch], base_mask[blk][ch], kEndBin, coarse, fine, bap[blk][ch]);
                else std::memcpy(bap[blk][ch], bap[blk - 1][ch], kEndBin);
            }
        }

        // 6. Emit bitstream.
        bw.Clear();
        bw.Reserve(frame_bytes + 16);
        if (!enhanced) {
            bw.Put(0x0B77, 16);        // syncword
            bw.Put(0x0000, 16);        // crc1 placeholder
            bw.Put(0, 2);              // fscod = 0 (48 kHz)
            bw.Put(frmsizecod, 6);     // frmsizecod
            bw.Put(8, 5);              // bsid = 8 (AC-3)
            bw.Put(0, 3);              // bsmod = 0 (complete main)
            bw.Put(2, 3);              // acmod = 2 (2/0 stereo)
            bw.Put(0, 2);              // dsurmod = 0
            bw.Put(0, 1);              // lfeon = 0
            bw.Put(31, 5);             // dialnorm = -31 dB
            bw.Put(0, 1);              // compre
            bw.Put(0, 1);              // langcode
            bw.Put(0, 1);              // audprodie
            bw.Put(0, 1);              // copyrightb
            bw.Put(1, 1);              // origbs
            bw.Put(0, 1);              // timecod1e
            bw.Put(0, 1);              // timecod2e
            bw.Put(0, 1);              // addbsie

            for (int blk = 0; blk < 6; ++blk) {
                bw.Put(0, 2);          // blksw[0..1] = 0 (long blocks)
                bw.Put(3, 2);          // dithflag[0..1] = 1
                bw.Put(0, 1);          // dynrnge = 0
                bw.Put(blk == 0 ? 1u : 0u, 1);  // cplstre
                if (blk == 0) bw.Put(0, 1);     // cplinu = 0
                bw.Put(blk == 0 ? 1u : 0u, 1);  // rematstr
                if (blk == 0) bw.Put(0, 4);     // rematflg[0..3] = 0
                bw.Put(strat[blk][0], 2);
                bw.Put(strat[blk][1], 2);
                for (int ch = 0; ch < 2; ++ch)
                    if (strat[blk][ch]) bw.Put(kChBwCod, 6);
                for (int ch = 0; ch < 2; ++ch) {
                    if (strat[blk][ch]) {
                        bw.Put(exp0[blk][ch], 4);
                        for (unsigned g = 0; g < exp_group_n[blk][ch]; ++g) bw.Put(exp_groups[blk][ch][g], 7);
                        bw.Put(0, 2);  // gainrng
                    }
                }
                bw.Put(blk == 0 ? 1u : 0u, 1);  // baie
                if (blk == 0) {
                    bw.Put(2, 2);      // sdcycod = 2 (19)
                    bw.Put(1, 2);      // fdcycod = 1 (83)
                    bw.Put(1, 2);      // sgaincod = 1 (1240)
                    bw.Put(2, 2);      // dbpbcod = 2 (2304)
                    bw.Put(7, 3);      // floorcod = 7 (-2048)
                }
                bw.Put(blk == 0 ? 1u : 0u, 1);  // snroffste
                if (blk == 0) {
                    bw.Put(coarse, 6);
                    bw.Put(fine, 4);
                    bw.Put(4, 3);      // fgaincod[0] = 4
                    bw.Put(fine, 4);
                    bw.Put(4, 3);      // fgaincod[1] = 4
                }
                bw.Put(0, 1);          // deltbaie = 0
                bw.Put(0, 1);          // skiple = 0
                WriteBlockMantissas(bw, spec[blk], dec_exp[blk], bap[blk]);
            }
            bw.Put(0, 1);              // auxdatae = 0
        } else {
            bw.Put(0x0B77, 16);        // syncword
            bw.Put(0, 2);              // strmtyp = 0 (independent)
            bw.Put(0, 3);              // substreamid = 0
            bw.Put(frame_bytes / 2 - 1, 11);  // frmsiz
            bw.Put(0, 2);              // fscod = 0 (48 kHz)
            bw.Put(3, 2);              // numblkscod = 3 (6 blocks)
            bw.Put(2, 3);              // acmod = 2 (2/0 stereo)
            bw.Put(0, 1);              // lfeon = 0
            bw.Put(16, 5);             // bsid = 16 (E-AC-3)
            bw.Put(31, 5);             // dialnorm = -31 dB
            bw.Put(0, 1);              // compre
            bw.Put(0, 1);              // mixmdate
            bw.Put(0, 1);              // infomdate
            bw.Put(0, 1);              // addbsie

            // Audio frame header
            bw.Put(0, 2);              // snroffststr = 0 (frame-wide coarse+fine)
            bw.Put(0, 1);              // transproce
            bw.Put(0, 1);              // blkswe = 0 (long blocks)
            bw.Put(0, 1);              // dithflage = 0 (dither on)
            bw.Put(0, 1);              // bamode = 0 (default masking params)
            bw.Put(0, 1);              // frmfgaincode = 0 (default fastGain=4)
            bw.Put(0, 1);              // dbaflde = 0
            bw.Put(0, 1);              // skipflde = 0
            bw.Put(0, 1);              // spxattene = 0
            bw.Put(0, 1);              // expstre = 0 (frame-level 5-bit strategy per channel)
            bw.Put(0, 1);              // ahte = 0
            bw.Put(0, 1);              // cplinu[0] = 0
            for (int blk = 1; blk < 6; ++blk) bw.Put(0, 1);  // cplstre[1..5] = 0
            bw.Put(frm_exp_idx[0], 5); // frmchexpstr[0]
            bw.Put(frm_exp_idx[1], 5); // frmchexpstr[1]
            bw.Put(frm_exp_idx[0], 5); // convexpstr[0]
            bw.Put(frm_exp_idx[1], 5); // convexpstr[1]
            bw.Put(coarse, 6);         // frmCoarse
            bw.Put(fine, 4);           // frmFine
            bw.Put(0, 1);              // blkstrtinfoe = 0

            for (int blk = 0; blk < 6; ++blk) {
                bw.Put(0, 1);          // dynrnge = 0
                bw.Put(0, 1);          // blk==0 ? spxinu=0 : spxstre=0
                if (blk == 0) bw.Put(0, 4);  // remat[0..3] = 0
                else bw.Put(0, 1);     // rematstr = 0
                for (int ch = 0; ch < 2; ++ch)
                    if (strat[blk][ch]) bw.Put(kChBwCod, 6);
                for (int ch = 0; ch < 2; ++ch) {
                    if (strat[blk][ch]) {
                        bw.Put(exp0[blk][ch], 4);
                        for (unsigned g = 0; g < exp_group_n[blk][ch]; ++g) bw.Put(exp_groups[blk][ch][g], 7);
                        bw.Put(0, 2);  // gainrng
                    }
                }
                bw.Put(0, 1);          // convsnroffste = 0
                WriteBlockMantissas(bw, spec[blk], dec_exp[blk], bap[blk]);
            }
            bw.Put(0, 1);              // auxdatae = 0
        }

        bw.Align();
        const auto& bytes = bw.BytesVector();
        if (bytes.size() > frame_bytes - 2) return false;
        out_frame.assign(frame_bytes, 0);
        std::memcpy(out_frame.data(), bytes.data(), bytes.size());

        // 7. Patch CRC-1 (AC-3 only) and CRC-2 (both AC-3 and E-AC-3).
        if (!enhanced) {
            const uint16_t crc1 = ComputeCrc1(out_frame.data());
            out_frame[2] = (uint8_t)(crc1 >> 8);
            out_frame[3] = (uint8_t)(crc1 & 0xFF);
        }
        const uint16_t crc2 = Crc16(out_frame.data() + 2, frame_bytes - 4);
        out_frame[frame_bytes - 2] = (uint8_t)(crc2 >> 8);
        out_frame[frame_bytes - 1] = (uint8_t)(crc2 & 0xFF);

        ++frames_in;
        return true;
    }
};

Ac3Encoder::Ac3Encoder() : impl_(new Impl()) {}
Ac3Encoder::~Ac3Encoder() { delete impl_; }

bool Ac3Encoder::Open(int bitrate_kbps, bool enhanced) {
    ready_ = false;
    if (!impl_) impl_ = new Impl();
    int idx = -1;
    for (int i = 0; i < 19; ++i)
        if (kBitrates[i] == bitrate_kbps) { idx = i; break; }
    if (idx < 0 || bitrate_kbps < 96 || bitrate_kbps > 640) return false;
    impl_->enhanced = enhanced;
    impl_->bitrate = bitrate_kbps;
    impl_->frmsizecod = (unsigned)(idx * 2);
    impl_->frame_bytes = (unsigned)(bitrate_kbps * 4);  // 48 kHz: words = bitrate * 2, bytes = bitrate * 4
    impl_->crc1_bytes = ((impl_->frame_bytes / 2) * 5 / 8) * 2;
    impl_->flushed = false;
    impl_->frames_in = 0;
    std::memset(impl_->prev_pcm, 0, sizeof(impl_->prev_pcm));
    impl_->InitWindow();
    impl_->InitCrc1Basis();
    ready_ = true;
    return true;
}

bool Ac3Encoder::Encode(const float* interleaved_1536, std::vector<uint8_t>& frame) {
    if (!ready_ || !impl_ || !interleaved_1536) return false;
    return impl_->EncodeFrame(interleaved_1536, frame);
}

bool Ac3Encoder::Flush(std::vector<uint8_t>& frame) {
    if (!ready_ || !impl_ || impl_->flushed) return false;
    impl_->flushed = true;
    if (!impl_->frames_in) {
        frame.clear();
        return true;
    }
    std::vector<float> zero(kFrameSamples * 2, 0.0f);
    return impl_->EncodeFrame(zero.data(), frame);
}

}  // namespace cordinal::encode
