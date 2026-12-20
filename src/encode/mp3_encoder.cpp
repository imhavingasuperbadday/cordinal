// MPEG-1 Layer III encoder. The analysis filter and MDCT work on four slots
// or subbands at a time. The two granules share a rate estimate, then each
// granule fits its actual Huffman codes to the available reservoir bits.
#include "mp3_encoder.h"
#include "bitwriter.h"

#include "../audio_mpeg_tables.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <emmintrin.h>

#ifdef _MSC_VER
#pragma optimize("t",on)
#endif
namespace cordinal::encode {
namespace {

using nativeaudio::mpeg::HuffNode;
using nativeaudio::mpeg::huffman;
using nativeaudio::mpeg::linbits;
using nativeaudio::mpeg::synthesisWindow;

constexpr double kPi = 3.14159265358979323846;
constexpr float kInvSqrt2 = 0.70710678118654752440f;
constexpr int kSubbands = 32;
constexpr int kSlots = 18;
constexpr int kGranuleSamples = 576;
constexpr int kMaxQuant = 8191;
constexpr int kGainBias = 128;
constexpr int kLookahead = 32;
constexpr int kLookMask = kLookahead - 1;
constexpr int kOutRing = 16;
constexpr int kOutMask = kOutRing - 1;

constexpr int kBitrates[15] = {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320};

constexpr float kAliasCs[8] = {0.8574929257f, 0.8817419973f, 0.9496286491f, 0.9833145925f,
                               0.9955178161f, 0.9991605582f, 0.9998991952f, 0.9999931551f};
constexpr float kAliasCa[8] = {-0.5144957554f, -0.4717319686f, -0.3133774542f, -0.1819131996f,
                               -0.0945741925f, -0.0409655829f, -0.0141985686f, -0.0036999747f};

constexpr int kSfbLong[3][23] = {
    {0, 4, 8, 12, 16, 20, 24, 30, 36, 44, 52, 62, 74, 90, 110, 134, 162, 196, 238, 288, 342, 418, 576},
    {0, 4, 8, 12, 16, 20, 24, 30, 36, 42, 50, 60, 72, 88, 106, 128, 156, 190, 230, 276, 330, 384, 576},
    {0, 4, 8, 12, 16, 20, 24, 30, 36, 44, 54, 66, 82, 102, 126, 156, 194, 240, 296, 364, 448, 550, 576},
};

constexpr int kSfbShort[3][14] = {
    {0, 4, 8, 12, 16, 22, 30, 40, 52, 66, 84, 106, 136, 192},
    {0, 4, 8, 12, 16, 22, 28, 38, 50, 64, 80, 100, 126, 192},
    {0, 4, 8, 12, 16, 22, 30, 42, 58, 78, 104, 138, 180, 192},
};

constexpr int kPretab[22] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 3, 3, 3, 2, 0};
constexpr int kSlen1[16] = {0, 0, 0, 0, 3, 1, 1, 1, 2, 2, 2, 3, 3, 3, 4, 4};
constexpr int kSlen2[16] = {0, 1, 2, 3, 0, 1, 2, 3, 1, 2, 3, 1, 2, 3, 2, 3};

constexpr int8_t kTableBook[32] = {
    -1, 0, 1, 2, -1, 3, 4, 5, 6, 7, 8, 9, 10, 11, -1, 12,
    13, 13, 13, 13, 13, 13, 13, 13, 14, 14, 14, 14, 14, 14, 14, 14,
};
constexpr int kBookTableNum[15] = {1, 2, 3, 5, 6, 7, 8, 9, 10, 11, 12, 13, 15, 16, 24};

inline float FastLog2(float x) {
    uint32_t u;
    std::memcpy(&u, &x, sizeof(u));
    const float e = (float)((int)(u >> 23) - 127);
    u = (u & 0x007FFFFFu) | 0x3F800000u;
    float m;
    std::memcpy(&m, &u, sizeof(m));
    return e + (-0.34484843f * m + 2.02466578f) * m - 1.67487759f;
}

// Each row lists books that can represent the same maximum pair magnitude.
// The last two use the same escape symbols for all their linbit widths.
constexpr int kPairBooks[][3] = {
    {1}, {2, 3}, {5, 6}, {7, 8, 9}, {10, 11, 12}, {13, 15}, {16, 24}
};

inline int QuadSymbol(const int16_t* q) {
    // Four magnitudes of 0 or 1, in bitstream order on little-endian SSE2.
    uint64_t v;
    std::memcpy(&v, q, sizeof(v));
    return (int)((v * 0x0008000400020001ull) >> 48);
}

struct HuffCode {
    uint32_t bits = 0;
    uint8_t length = 0;
};

void WalkTree(const HuffNode* tree, int node, uint32_t code, unsigned length, HuffCode* out, int limit) {
    if (node < 0) {
        const int symbol = -node - 1;
        if (symbol >= 0 && symbol < limit) out[symbol] = {code, (uint8_t)length};
        return;
    }
    WalkTree(tree, tree[node].child[0], code << 1, length + 1, out, limit);
    WalkTree(tree, tree[node].child[1], (code << 1) | 1u, length + 1, out, limit);
}

double HzToBark(double f) {
    return 13.0 * std::atan(0.00076 * f) + 3.5 * std::atan((f / 7500.0) * (f / 7500.0));
}

double AthDb(double f) {
    const double fk = std::max(f, 20.0) / 1000.0;
    return 3.64 * std::pow(fk, -0.8) - 6.5 * std::exp(-0.6 * (fk - 3.3) * (fk - 3.3)) + 1e-3 * std::pow(fk, 4.0);
}

// 4-slot-parallel SSE2 float32 recursive DCT-III (Lee's algorithm): processes
// 4 polyphase time slots simultaneously (9 calls per 36-slot frame instead of 36).
struct AnalysisDct3F {
    float sec32[16]{}, sec16[8]{}, sec8[4]{}, sec4[2]{}, sec2 = 0.0f;

    void Init() {
        for (int k = 0; k < 16; ++k) sec32[k] = (float)(0.5 / std::cos((2 * k + 1) * kPi / 64.0));
        for (int k = 0; k < 8; ++k) sec16[k] = (float)(0.5 / std::cos((2 * k + 1) * kPi / 32.0));
        for (int k = 0; k < 4; ++k) sec8[k] = (float)(0.5 / std::cos((2 * k + 1) * kPi / 16.0));
        for (int k = 0; k < 2; ++k) sec4[k] = (float)(0.5 / std::cos((2 * k + 1) * kPi / 8.0));
        sec2 = (float)(0.5 / std::cos(kPi / 4.0));
    }

    __forceinline void Dct4V(const __m128* y, __m128* out) const {
        const __m128 s2 = _mm_set1_ps(sec2);
        const __m128 y2s = _mm_mul_ps(y[2], s2);
        const __m128 e0 = _mm_add_ps(y[0], y2s), e1 = _mm_sub_ps(y[0], y2s);
        const __m128 o1s = _mm_mul_ps(_mm_add_ps(y[1], y[3]), s2);
        const __m128 t0 = _mm_mul_ps(_mm_add_ps(y[1], o1s), _mm_set1_ps(sec4[0]));
        const __m128 t1 = _mm_mul_ps(_mm_sub_ps(y[1], o1s), _mm_set1_ps(sec4[1]));
        out[0] = _mm_add_ps(e0, t0); out[3] = _mm_sub_ps(e0, t0);
        out[1] = _mm_add_ps(e1, t1); out[2] = _mm_sub_ps(e1, t1);
    }

    __forceinline void Dct8V(const __m128* y, __m128* out) const {
        const __m128 ei[4] = {y[0], y[2], y[4], y[6]};
        const __m128 oi[4] = {y[1], _mm_add_ps(y[1], y[3]), _mm_add_ps(y[3], y[5]), _mm_add_ps(y[5], y[7])};
        __m128 e[4], o[4];
        Dct4V(ei, e); Dct4V(oi, o);
        for (int k = 0; k < 4; ++k) {
            const __m128 t = _mm_mul_ps(o[k], _mm_set1_ps(sec8[k]));
            out[k] = _mm_add_ps(e[k], t); out[7 - k] = _mm_sub_ps(e[k], t);
        }
    }

    __forceinline void Dct16V(const __m128* y, __m128* out) const {
        __m128 ei[8], oi[8], e[8], o[8];
        for (int j = 0; j < 8; ++j) ei[j] = y[2 * j];
        oi[0] = y[1];
        for (int j = 1; j < 8; ++j) oi[j] = _mm_add_ps(y[2 * j - 1], y[2 * j + 1]);
        Dct8V(ei, e); Dct8V(oi, o);
        for (int k = 0; k < 8; ++k) {
            const __m128 t = _mm_mul_ps(o[k], _mm_set1_ps(sec16[k]));
            out[k] = _mm_add_ps(e[k], t); out[15 - k] = _mm_sub_ps(e[k], t);
        }
    }

    // Input z[64]: lane t (0..3) holds slot t's windowed z value.
    // Output out[4][32]: 4 time slots × 32 subbands.
    __forceinline void Transform4(const __m128 z[64], float out0[32], float out1[32], float out2[32], float out3[32]) const {
        __m128 y[32];
        y[0] = z[16];
        for (int m = 1; m <= 16; ++m) y[m] = _mm_add_ps(z[16 + m], z[16 - m]);
        for (int m = 17; m < 32; ++m) y[m] = _mm_sub_ps(z[16 + m], z[80 - m]);
        __m128 ei[16], oi[16], e[16], o[16];
        for (int j = 0; j < 16; ++j) ei[j] = y[2 * j];
        oi[0] = y[1];
        for (int j = 1; j < 16; ++j) oi[j] = _mm_add_ps(y[2 * j - 1], y[2 * j + 1]);
        Dct16V(ei, e); Dct16V(oi, o);
        __m128 res[32];
        for (int k = 0; k < 16; ++k) {
            const __m128 t = _mm_mul_ps(o[k], _mm_set1_ps(sec32[k]));
            res[k] = _mm_add_ps(e[k], t); res[31 - k] = _mm_sub_ps(e[k], t);
        }
        // Transpose the slots back to subband order.
        for (int sb = 0; sb < 32; sb += 4) {
            __m128 r0 = res[sb], r1 = res[sb + 1], r2 = res[sb + 2], r3 = res[sb + 3];
            _MM_TRANSPOSE4_PS(r0, r1, r2, r3);
            _mm_storeu_ps(out0 + sb, r0);
            _mm_storeu_ps(out1 + sb, r1);
            _mm_storeu_ps(out2 + sb, r2);
            _mm_storeu_ps(out3 + sb, r3);
        }
    }
};

struct VecC {
    __m128 r, i;
};

inline VecC AddC(VecC a, VecC b) { return {_mm_add_ps(a.r, b.r), _mm_add_ps(a.i, b.i)}; }
inline VecC SubC(VecC a, VecC b) { return {_mm_sub_ps(a.r, b.r), _mm_sub_ps(a.i, b.i)}; }
inline VecC MulCScalar(VecC a, __m128 br, __m128 bi) {
    return {_mm_sub_ps(_mm_mul_ps(a.r, br), _mm_mul_ps(a.i, bi)),
            _mm_add_ps(_mm_mul_ps(a.r, bi), _mm_mul_ps(a.i, br))};
}
inline void Fft3V(VecC a, VecC b, VecC c, VecC* out) {
    const __m128 half = _mm_set1_ps(0.5f);
    const __m128 h3 = _mm_set1_ps(0.86602540378443864676f);
    const VecC s = AddC(b, c);
    const VecC d = SubC(b, c);
    const __m128 mr = _mm_sub_ps(a.r, _mm_mul_ps(half, s.r));
    const __m128 mi = _mm_sub_ps(a.i, _mm_mul_ps(half, s.i));
    const __m128 h3di = _mm_mul_ps(h3, d.i);
    const __m128 h3dr = _mm_mul_ps(h3, d.r);
    out[0] = AddC(a, s);
    out[1] = {_mm_sub_ps(mr, h3di), _mm_add_ps(mi, h3dr)};
    out[2] = {_mm_add_ps(mr, h3di), _mm_sub_ps(mi, h3dr)};
}

int BestSfCompress(int max1, int max2, bool is_short, int& out_bits) {
    // The narrowest first/second field widths that cover both maxima.
    constexpr uint8_t index[5][4] = {{0,1,2,3},{5,5,6,7},{8,8,9,10},{4,11,12,13},{14,14,14,15}};
    auto width = [](int x) { return (x > 0) + (x > 1) + (x > 3) + (x > 7); };
    const int c = index[width(max1)][width(max2)];
    out_bits = is_short ? 18 * (kSlen1[c] + kSlen2[c]) : 11 * kSlen1[c] + 10 * kSlen2[c];
    return c;
}

}  // namespace

struct Mp3Encoder::Impl {
    int sample_rate = 0;
    int channels = 0;
    int bitrate = 0;
    int br_index = 0;
    int sr_index = 0;
    bool ready = false;

    float window[512]{};
    AnalysisDct3F dct3;
    float win_long[4][36]{};
    float win_short[12]{};
    float cos6[6][6]{};
    float pre_r[9]{}, pre_i[9]{}, post_r[9]{}, post_i[9]{}, tw_r[3]{}, tw_i[3]{};

    std::array<HuffCode, 256> books[15]{};
    uint64_t pair_cost[7][256]{};
    HuffCode quad_codes[2][256]{};
    uint32_t quad_cost[16]{};
    float exp2_34[512]{};
    float exp2_inv[512]{};

    struct Band {
        int start, end;
        float width, log_width;
        float ath, lower, upper, tilt, stereo_weight;
    };
    struct Layout {
        Band bands[39]{};
        float inv_log_width[40]{};
        int count, windows;
    };
    Layout long_layout{}, short_layout{};
    int max_lines = 576;
    int max_short_bin = 192;

    float history[2][1024]{};
    int offset[2]{};
    // Keep four neighboring subbands contiguous for the long MDCT.
    float prev_sub[2][kSlots][kSubbands]{};
    bool late_attack = false;
    float prev_hf_e = 1e-6f;
    int prev_block_type = 0;
    int last_gain[2]{140, 140};
    float rate_history = 0.0f;
    float density = 0.0f;
    float treble = 0.0f;

    // Zero-copy circular lookahead ring (32 slots).
    struct QueuedFrame {
        float sub[2][36][kSubbands];
        bool want_short[2]{false, false};
        float rough_pe = 1.0f;
    };
    QueuedFrame look_ring[kLookahead]{};
    int look_head = 0;
    int look_count = 0;

    // Hold frames until later granules can no longer borrow their slots.
    struct OutFrame {
        uint8_t bytes[1444]{};
        int frame_bytes = 0;
        int header_side = 0;
        int slot_bytes = 0;
    };
    OutFrame out_ring[kOutRing]{};
    int out_head = 0;
    int out_count = 0;
    int res_avail = 0;
    uint64_t pad_acc = 0;

    BitWriter out_bits;
    // Four 12-bit part2_3_length fields bound a frame's main data to
    // 16380 bits. Emit complete words directly into the reservoir staging area.
    struct MainData {
        uint8_t data[2048];
        uint64_t acc = 0;
        unsigned used = 0;

        void PutMasked(uint32_t value, unsigned len) {
            acc = (acc << len) | value;
            const unsigned pending = (used & 31) + len;
            used += len;
            if (pending >= 32 && used <= sizeof(data) * 8) {
                const uint32_t word = (uint32_t)(acc >> (pending - 32));
                const unsigned at = ((used >> 5) - 1) * 4;
                data[at] = (uint8_t)(word >> 24);
                data[at + 1] = (uint8_t)(word >> 16);
                data[at + 2] = (uint8_t)(word >> 8);
                data[at + 3] = (uint8_t)word;
            }
        }
    };

    struct Coding {
        int big_values = 0;
        int count1 = 0;
        int count1_table = 0;
        int region0 = 0;
        int region1 = 0;
        int table[3]{};
        int huff_bits = 0;
    };

    struct Plan : Coding {
        int block_type = 0;
        int gain = 255;
        int subblock_gain[3]{0, 0, 0};
        int sf_compress = 0;
        int sf_bits = 0;
        int preflag = 0;
        int sf_scale = 0;
        int sf[39]{};
        int total_bits = 0;
    };
    Plan plans[2][2];
    int16_t quant[2][2][kGranuleSamples]{};

    void InitTables() {
        for (int i = 0; i < 512; ++i) window[i] = synthesisWindow[i];
        dct3.Init();
        for (int i = 0; i < 36; ++i) {
            win_long[0][i] = (float)std::sin(kPi / 36.0 * (i + 0.5));
            win_long[1][i] = i < 18 ? win_long[0][i]
                           : i < 24 ? 1.0f
                           : i < 30 ? (float)std::sin(kPi / 12.0 * (i - 18 + 0.5))
                                    : 0.0f;
            win_long[3][i] = i < 6  ? 0.0f
                           : i < 12 ? (float)std::sin(kPi / 12.0 * (i - 6 + 0.5))
                           : i < 18 ? 1.0f
                                    : win_long[0][i];
        }
        for (int i = 0; i < 12; ++i) win_short[i] = (float)std::sin(kPi / 12.0 * (i + 0.5));
        for (int k = 0; k < 6; ++k)
            for (int m = 0; m < 6; ++m)
                cos6[k][m] = (float)(std::cos(kPi / 6.0 * (m + 0.5) * (k + 0.5)) / 96.0);

        for (int j = 0; j < 9; ++j) {
            const double a = 2.0 * kPi * j / 36.0;
            const double b = 2.0 * kPi * (j + 0.25) / 36.0;
            pre_r[j] = (float)std::cos(a);
            pre_i[j] = (float)std::sin(a);
            post_r[j] = (float)(std::cos(b) / 288.0);
            post_i[j] = (float)(std::sin(b) / 288.0);
        }
        const double twa[3] = {2.0 * kPi / 9.0, 4.0 * kPi / 9.0, 8.0 * kPi / 9.0};
        for (int i = 0; i < 3; ++i) {
            tw_r[i] = (float)std::cos(twa[i]);
            tw_i[i] = (float)std::sin(twa[i]);
        }

        for (int b = 0; b < 15; ++b)
            WalkTree(huffman[kBookTableNum[b]], 0, 0, 0, books[b].data(), 256);
        // Accumulate all candidate lengths in one lookup per pair. Even a full
        // granule of the longest codes fits comfortably in a 16-bit lane.
        for (int sym = 0; sym < 256; ++sym) {
            const int x = sym >> 4, y = sym & 15;
            for (int row = 0; row < 7; ++row) {
                uint64_t cost = 0;
                for (int i = 0; i < 3; ++i) {
                    const int t = kPairBooks[row][i];
                    if (t) cost |= (uint64_t)(books[kTableBook[t]][sym].length + (x != 0) + (y != 0)) << (16 * i);
                }
                if (row == 6) cost |= (uint64_t)((x == 15) + (y == 15)) << 32;
                pair_cost[row][sym] = cost;
            }
        }
        for (int t = 0; t < 2; ++t) {
            HuffCode tree[16];
            WalkTree(huffman[32 + t], 0, 0, 0, tree, 16);
            for (int sym = 0; sym < 16; ++sym) {
                for (int signs = 0; signs < 16; ++signs) {
                    HuffCode code = tree[sym];
                    for (int i = 0; i < 4; ++i) {
                        if (sym & (8 >> i)) {
                            code.bits = (code.bits << 1) | ((signs >> i) & 1);
                            ++code.length;
                        }
                    }
                    quad_codes[t][sym * 16 + signs] = code;
                    if (!signs) quad_cost[sym] |= (uint32_t)code.length << (16 * t);
                }
            }
        }

        for (int idx = 0; idx < 512; ++idx) {
            const int g = idx - kGainBias;
            exp2_34[idx] = (float)std::exp2((210 - g) * 0.1875);
            exp2_inv[idx] = (float)std::exp2((g - 210) * 0.25);
        }

        const int per_ch = bitrate / channels;
        // Interpolate between sparse coding at low rates and finer amplitude
        // resolution when there are enough bits for several levels per line.
        density = std::clamp((per_ch - 48) / 112.0f, 0.0f, 1.0f);
        treble = std::clamp((48 - per_ch) / 16.0f, 0.0f, 1.0f);
        const double hz = per_ch <= 24 ? 14000.0 : per_ch <= 32 ? 18000.0 : per_ch <= 40 ? 18800.0 :
                          per_ch <= 48 ? 19200.0 : per_ch <= 64 ? 19600.0 : per_ch < 160 ? 20400.0 : 22050.0;
        max_lines = std::min(kGranuleSamples, ((int)(hz * 1152.0 / sample_rate) + 3) & ~3);
        max_short_bin = std::min(192, (int)(hz * 384.0 / sample_rate));
        auto set_layout = [&](Layout& layout, int windows, int count, const int* edges) {
            layout.count = count * windows;
            layout.windows = windows;
            auto center = [&](int b) {
                return (edges[b] + edges[b + 1]) * (double)sample_rate * windows / 2304.0;
            };
            for (int b = 0; b < count; ++b) {
                const double hz_mid = center(b);
                const double z = HzToBark(hz_mid);
                const int width = edges[b + 1] - edges[b];
                for (int w = 0; w < windows; ++w) {
                    Band& band = layout.bands[b * windows + w];
                    band.start = edges[b] * windows + w * width;
                    band.end = band.start + width;
                    if (windows == 1) band.end = std::min(max_lines, band.end);
                    band.width = (float)width;
                    band.log_width = (float)std::log2((double)width);
                    layout.inv_log_width[b * windows + w] = 1.0f / band.log_width;
                    // Keep near-silent bands from consuming the bit budget of
                    // a sparse frame. Lower the floor as precision increases.
                    const double threshold = AthDb(hz_mid) - 76.0 - 8.0 * density - 10.0 * treble;
                    band.ath = (float)(std::pow(10.0, threshold / 10.0) * width * windows * 0.001);
                    band.lower = b ? (float)std::pow(10.0, -1.2 * (z - HzToBark(center(b - 1)))) : 0.0f;
                    band.upper = b + 1 < count ? (float)std::pow(10.0, -2.7 * (HzToBark(center(b + 1)) - z)) : 0.0f;
                    // Protect the midrange without starving sparse treble at low rates.
                    const float khz = (float)hz_mid * 0.001f;
                    const float sparse = std::clamp((64 - per_ch) / 32.0f, 0.0f, 1.0f);
                    band.stereo_weight = sparse * std::clamp((khz - 4.0f) / 6.0f, 0.0f, 1.0f);
                    const float top = std::clamp((khz - 5.0f) / 7.0f, 0.0f, 1.0f);
                    band.tilt = (7.0f + density) * std::min(1.0f, khz * 0.16f)
                              - (3.6f + 1.4f * density) * top
                              + 2.0f * density * std::clamp((khz - 10.0f) * 0.25f, 0.0f, 1.0f);
                }
            }
        };
        set_layout(long_layout, 1, 22, kSfbLong[sr_index]);
        set_layout(short_layout, 3, 13, kSfbShort[sr_index]);
        out_bits.Reserve(36);
    }

    inline float Scale34(int g_eff) const {
        return exp2_34[std::clamp(g_eff + kGainBias, 0, 511)];
    }

    // 4-slot-parallel SSE2 float32 polyphase analysis filterbank (9 batched calls per 36 slots).
    void Analyze(const float* pcm, int ch, float out[36][kSubbands]) {
        float* hist = history[ch];
        int off = offset[ch];
        for (int ts = 0; ts < 36; ts += 4) {
            __m128 zv[64];
            alignas(16) float z4[4][64];
            for (int lane = 0; lane < 4; ++lane) {
                off = (off - 32) & 511;
                const float* src = pcm + (ts + lane) * 32;
                for (int i = 0; i < 32; i += 4) {
                    const __m128 v = _mm_loadu_ps(src + i);
                    const __m128 r = _mm_shuffle_ps(v, v, 0x1B);
                    _mm_storeu_ps(hist + off + 28 - i, r);
                    _mm_storeu_ps(hist + off + 540 - i, r);
                }
                const float* h = hist + off;
                float* dst = z4[lane];
                for (int j = 0; j < 64; j += 4) {
                    __m128 s0 = _mm_mul_ps(_mm_loadu_ps(h + j), _mm_loadu_ps(window + j));
                    __m128 s1 = _mm_mul_ps(_mm_loadu_ps(h + j + 64), _mm_loadu_ps(window + j + 64));
                    s0 = _mm_add_ps(s0, _mm_mul_ps(_mm_loadu_ps(h + j + 128), _mm_loadu_ps(window + j + 128)));
                    s1 = _mm_add_ps(s1, _mm_mul_ps(_mm_loadu_ps(h + j + 192), _mm_loadu_ps(window + j + 192)));
                    s0 = _mm_add_ps(s0, _mm_mul_ps(_mm_loadu_ps(h + j + 256), _mm_loadu_ps(window + j + 256)));
                    s1 = _mm_add_ps(s1, _mm_mul_ps(_mm_loadu_ps(h + j + 320), _mm_loadu_ps(window + j + 320)));
                    s0 = _mm_add_ps(s0, _mm_mul_ps(_mm_loadu_ps(h + j + 384), _mm_loadu_ps(window + j + 384)));
                    s1 = _mm_add_ps(s1, _mm_mul_ps(_mm_loadu_ps(h + j + 448), _mm_loadu_ps(window + j + 448)));
                    _mm_store_ps(dst + j, _mm_add_ps(s0, s1));
                }
            }
            for (int j = 0; j < 64; j += 4) {
                __m128 r0 = _mm_load_ps(z4[0] + j);
                __m128 r1 = _mm_load_ps(z4[1] + j);
                __m128 r2 = _mm_load_ps(z4[2] + j);
                __m128 r3 = _mm_load_ps(z4[3] + j);
                _MM_TRANSPOSE4_PS(r0, r1, r2, r3);
                zv[j] = r0; zv[j + 1] = r1; zv[j + 2] = r2; zv[j + 3] = r3;
            }
            dct3.Transform4(zv, out[ts], out[ts + 1], out[ts + 2], out[ts + 3]);
        }
        offset[ch] = off;
    }

    // Run four adjacent subbands through the long or short MDCT together.
    void Mdct(const float sub[36][kSubbands], int granule, int ch, int block_type, float* out) {
        const int base_t = granule * 18;
        if (block_type == 2) {
            float raw[kGranuleSamples];
            const __m128 neg = _mm_set1_ps(-0.0f);
            const __m128 odd = _mm_set_ps(-0.0f, 0.0f, -0.0f, 0.0f);
            for (int sb = 0; sb < kSubbands; sb += 4) {
                __m128 x[36];
                for (int i = 0; i < 18; ++i) {
                    __m128 v = _mm_loadu_ps(sub[base_t + i] + sb);
                    if (i & 1) v = _mm_xor_ps(v, odd);
                    x[i] = _mm_loadu_ps(prev_sub[ch][i] + sb);
                    x[18 + i] = v;
                    _mm_storeu_ps(prev_sub[ch][i] + sb, v);
                }
                for (int w = 0; w < 3; ++w) {
                    __m128 xw[12], u[6];
                    for (int i = 0; i < 12; ++i) xw[i] = _mm_mul_ps(x[6 + w * 6 + i], _mm_set1_ps(win_short[i]));
                    for (int m = 0; m < 3; ++m) {
                        u[m] = _mm_sub_ps(_mm_xor_ps(xw[9 + m], neg), xw[8 - m]);
                        u[3 + m] = _mm_sub_ps(xw[m], xw[5 - m]);
                    }
                    for (int k = 0; k < 6; ++k) {
                        __m128 sum = _mm_mul_ps(u[0], _mm_set1_ps(cos6[k][0]));
                        for (int m = 1; m < 6; ++m) sum = _mm_add_ps(sum, _mm_mul_ps(u[m], _mm_set1_ps(cos6[k][m])));
                        float a[4];
                        _mm_storeu_ps(a, sum);
                        for (int i = 0; i < 4; ++i) raw[w * 192 + (sb + i) * 6 + k] = a[i];
                    }
                }
            }
            const int* sfbs = kSfbShort[sr_index];
            int pos = 0;
            for (int b = 0; b < 13; ++b)
                for (int w = 0; w < 3; ++w)
                    for (int bin = sfbs[b]; bin < sfbs[b + 1]; ++bin)
                        out[pos++] = (bin < max_short_bin) ? raw[w * 192 + bin] : 0.0f;
            return;
        }

        const float* wlong = win_long[block_type];
        // Odd subbands (lanes 1 and 3) negate odd time slots (i & 1).
        const __m128 odd_sb_mask = _mm_set_ps(-0.0f, 0.0f, -0.0f, 0.0f);
        const __m128 sign_all = _mm_set1_ps(-0.0f);
        const __m128 tw0r = _mm_set1_ps(tw_r[0]), tw0i = _mm_set1_ps(tw_i[0]);
        const __m128 tw1r = _mm_set1_ps(tw_r[1]), tw1i = _mm_set1_ps(tw_i[1]);
        const __m128 tw2r = _mm_set1_ps(tw_r[2]), tw2i = _mm_set1_ps(tw_i[2]);

        for (int sb = 0; sb < kSubbands; sb += 4) {
            __m128 x[36];
            for (int i = 0; i < 18; ++i) {
                __m128 v = _mm_loadu_ps(sub[base_t + i] + sb);
                if (i & 1) v = _mm_xor_ps(v, odd_sb_mask);
                x[i] = _mm_mul_ps(_mm_loadu_ps(prev_sub[ch][i] + sb), _mm_set1_ps(wlong[i]));
                x[18 + i] = _mm_mul_ps(v, _mm_set1_ps(wlong[18 + i]));
                _mm_storeu_ps(prev_sub[ch][i] + sb, v);
            }
            __m128 u[18];
            for (int m = 0; m < 9; ++m) {
                u[m] = _mm_xor_ps(_mm_add_ps(x[27 + m], x[26 - m]), sign_all);
                u[9 + m] = _mm_sub_ps(x[m], x[17 - m]);
            }
            VecC w[9];
            for (int j = 0; j < 9; ++j) {
                const VecC z{u[2 * j], _mm_xor_ps(u[17 - 2 * j], sign_all)};
                w[j] = MulCScalar(z, _mm_set1_ps(pre_r[j]), _mm_set1_ps(pre_i[j]));
            }
            VecC a[3][3];
            Fft3V(w[0], w[3], w[6], a[0]);
            Fft3V(w[1], w[4], w[7], a[1]);
            Fft3V(w[2], w[5], w[8], a[2]);
            a[1][1] = MulCScalar(a[1][1], tw0r, tw0i);
            a[1][2] = MulCScalar(a[1][2], tw1r, tw1i);
            a[2][1] = MulCScalar(a[2][1], tw1r, tw1i);
            a[2][2] = MulCScalar(a[2][2], tw2r, tw2i);
            VecC dft[9];
            for (int k = 0; k < 3; ++k) {
                VecC col[3];
                Fft3V(a[0][k], a[1][k], a[2][k], col);
                dft[k] = col[0]; dft[k + 3] = col[1]; dft[k + 6] = col[2];
            }
            alignas(16) float lanes[18][4];
            for (int j = 0; j < 9; ++j) {
                const VecC v = MulCScalar(dft[j], _mm_set1_ps(post_r[j]), _mm_set1_ps(post_i[j]));
                _mm_store_ps(lanes[2 * j], v.r);
                _mm_store_ps(lanes[17 - 2 * j], v.i);
            }
            float* d0 = out + sb * 18;
            float* d1 = d0 + 18;
            float* d2 = d1 + 18;
            float* d3 = d2 + 18;
            for (int i = 0; i < 16; i += 4) {
                __m128 r0 = _mm_load_ps(lanes[i]), b = _mm_load_ps(lanes[i + 1]);
                __m128 c = _mm_load_ps(lanes[i + 2]), d = _mm_load_ps(lanes[i + 3]);
                _MM_TRANSPOSE4_PS(r0, b, c, d);
                _mm_storeu_ps(d0 + i, r0);
                _mm_storeu_ps(d1 + i, b);
                _mm_storeu_ps(d2 + i, c);
                _mm_storeu_ps(d3 + i, d);
            }
            for (int i = 16; i < 18; ++i) {
                d0[i] = lanes[i][0];
                d1[i] = lanes[i][1];
                d2[i] = lanes[i][2];
                d3[i] = lanes[i][3];
            }
        }
        // SSE2 4-wide alias-reduction butterflies (two 4-float passes per boundary).
        const __m128 cs0 = _mm_loadu_ps(kAliasCs), ca0 = _mm_loadu_ps(kAliasCa);
        const __m128 cs1 = _mm_loadu_ps(kAliasCs + 4), ca1 = _mm_loadu_ps(kAliasCa + 4);
        for (int sb = 0; sb < 31; ++sb) {
            float* const mid = out + (sb + 1) * 18;
            {
                __m128 a = _mm_shuffle_ps(_mm_loadu_ps(mid - 4), _mm_loadu_ps(mid - 4), 0x1B);
                __m128 b = _mm_loadu_ps(mid);
                __m128 lo = _mm_add_ps(_mm_mul_ps(a, cs0), _mm_mul_ps(b, ca0));
                __m128 hi = _mm_sub_ps(_mm_mul_ps(b, cs0), _mm_mul_ps(a, ca0));
                _mm_storeu_ps(mid - 4, _mm_shuffle_ps(lo, lo, 0x1B));
                _mm_storeu_ps(mid, hi);
            }
            {
                __m128 a = _mm_shuffle_ps(_mm_loadu_ps(mid - 8), _mm_loadu_ps(mid - 8), 0x1B);
                __m128 b = _mm_loadu_ps(mid + 4);
                __m128 lo = _mm_add_ps(_mm_mul_ps(a, cs1), _mm_mul_ps(b, ca1));
                __m128 hi = _mm_sub_ps(_mm_mul_ps(b, cs1), _mm_mul_ps(a, ca1));
                _mm_storeu_ps(mid - 8, _mm_shuffle_ps(lo, lo, 0x1B));
                _mm_storeu_ps(mid + 4, hi);
            }
        }
    }

    // Each short scalefactor band has three independently coded windows.
    // Flatten them in bitstream order so both block sizes use the same model.
    struct Spectrum {
        float energy[40];
        float peak[40];
        float root_sum[39];
        float crest[40];
        float threshold[39];
        float need[39];
        float rate[40];
        float scaled[kGranuleSamples];
    };

    void AnalyzeBands(const Layout& layout, const float* spec, Spectrum& a) const {
        const int stride = layout.windows;
        // Pad the final four-band SIMD group for either layout (22 or 39 bands).
        const int end = (layout.count + 3) & ~3;
        _mm_storeu_ps(a.energy + end - 4, _mm_setzero_ps());
        _mm_storeu_ps(a.peak + end - 4, _mm_setzero_ps());
        const __m128 sign = _mm_set1_ps(-0.0f);
        for (int b = 0; b < layout.count; ++b) {
            const Band& band = layout.bands[b];
            __m128 ve = _mm_setzero_ps(), vp = _mm_setzero_ps(), vs = _mm_setzero_ps();
            int i = band.start;
            for (; i + 4 <= band.end; i += 4) {
                const __m128 mag = _mm_andnot_ps(sign, _mm_loadu_ps(spec + i));
                const __m128 sq = _mm_sqrt_ps(mag);
                _mm_storeu_ps(a.scaled + i, _mm_sqrt_ps(_mm_mul_ps(mag, sq)));
                ve = _mm_add_ps(ve, _mm_mul_ps(mag, mag));
                vp = _mm_max_ps(vp, mag);
                vs = _mm_add_ps(vs, sq);
            }
            alignas(16) float te[4], tp[4], ts[4];
            _mm_store_ps(te, ve);
            _mm_store_ps(tp, vp);
            _mm_store_ps(ts, vs);
            float e = te[0] + te[1] + te[2] + te[3];
            float pk = std::max(std::max(tp[0], tp[1]), std::max(tp[2], tp[3]));
            float sh = ts[0] + ts[1] + ts[2] + ts[3];
            for (; i < band.end; ++i) {
                const float mag = std::abs(spec[i]);
                const float sq = std::sqrt(mag);
                a.scaled[i] = std::sqrt(mag * sq);
                e += mag * mag;
                pk = std::max(pk, mag);
                sh += sq;
            }
            a.energy[b] = e;
            a.peak[b] = pk;
            a.root_sum[b] = sh;
        }
        // Use the exponent and mantissa separately as in FastLog2. A single
        // peak in the band needs a lower noise floor than a spread of energy.
        for (int b = 0; b < layout.count; b += 4) {
            const __m128 tiny = _mm_set1_ps(1e-26f);
            const __m128 pk = _mm_loadu_ps(a.peak + b);
            const __m128 e = _mm_loadu_ps(a.energy + b);
            const __m128 x = _mm_div_ps(_mm_add_ps(tiny, _mm_mul_ps(pk, pk)), _mm_add_ps(tiny, e));
            const __m128i bits = _mm_castps_si128(x);
            const __m128 exponent = _mm_cvtepi32_ps(_mm_sub_epi32(_mm_srli_epi32(bits, 23), _mm_set1_epi32(127)));
            const __m128 m = _mm_or_ps(_mm_and_ps(x, _mm_castsi128_ps(_mm_set1_epi32(0x007fffff))), _mm_set1_ps(1.f));
            const __m128 p = _mm_sub_ps(_mm_set1_ps(2.02466578f), _mm_mul_ps(m, _mm_set1_ps(0.34484843f)));
            const __m128 crest = _mm_sub_ps(_mm_add_ps(exponent, _mm_mul_ps(m, p)), _mm_set1_ps(1.67487759f));
            _mm_storeu_ps(a.crest + b, crest);
            const __m128 tonal = _mm_add_ps(_mm_set1_ps(1.f), _mm_mul_ps(crest, _mm_loadu_ps(layout.inv_log_width + b)));
            // The exponent lies between -8.62 and -3.32. Split it into an
            // integer power of two and a cubic on the remaining unit interval.
            const __m128 t = _mm_sub_ps(_mm_set1_ps(-3.32f), _mm_mul_ps(tonal, _mm_set1_ps(5.3f)));
            const __m128i i = _mm_sub_epi32(_mm_cvttps_epi32(t), _mm_set1_epi32(1));
            const __m128 f = _mm_sub_ps(t, _mm_cvtepi32_ps(i));
            __m128 y = _mm_add_ps(_mm_set1_ps(0.2402265f), _mm_mul_ps(f, _mm_set1_ps(0.0555041f)));
            y = _mm_add_ps(_mm_set1_ps(0.6931472f), _mm_mul_ps(f, y));
            y = _mm_add_ps(_mm_set1_ps(1.f), _mm_mul_ps(f, y));
            const __m128 scale = _mm_castsi128_ps(_mm_slli_epi32(_mm_add_epi32(i, _mm_set1_epi32(127)), 23));
            _mm_storeu_ps(a.rate + b, _mm_mul_ps(e, _mm_mul_ps(scale, y)));
        }
        for (int b = 0; b < layout.count; ++b) {
            const Band& band = layout.bands[b];
            float spread = a.rate[b];
            if (b >= stride) spread += a.rate[b - stride] * band.lower;
            if (b + stride < layout.count) spread += a.rate[b + stride] * band.upper;
            a.threshold[b] = band.ath + spread;
        }
    }

    static constexpr float kInactive = -100.0f;

    void ShapeBands(const Layout& layout, Spectrum& a, const Spectrum* other, bool side,
                    float& center, float& width) const {
        for (int b = 0; b < layout.count; ++b) {
            const Band& band = layout.bands[b];
            const float e = a.energy[b];
            if (e <= band.ath) {
                a.need[b] = a.rate[b] = kInactive;
                continue;
            }
            // A loud center can mask more side noise than the reverse.
            float mask = a.threshold[b];
            if (other) mask = std::max(mask, other->threshold[b] * (side ? 0.35f : 0.1f));
            const float log_power = FastLog2(e) - band.log_width;
            const float flat = FastLog2(a.root_sum[b]) - band.log_width - 0.25f * log_power;
            // Relative precision in quarter-octave gain steps. Give a diffuse
            // band more room than an isolated peak of the same total energy.
            a.need[b] = -(0.95f - 0.23f * density) * log_power - FastLog2(mask / e)
                        - (0.65f + 0.25f * density) * a.crest[b] + (2.0f * density) * flat - band.tilt;
            // At low rates carry the top end mainly in the center, while
            // keeping original L/R coding for strongly separated channels.
            if (other) a.need[b] += band.stereo_weight * (side ? -6.0f : 1.5f);
            // log2 of the expected magnitude after the 3/4 power quantizer.
            a.rate[b] = 0.1875f * (2.2f * log_power + a.need[b]) + flat;
            center += a.rate[b] * band.width;
            width += band.width;
        }
    }

    // Estimate the bit cost and its slope at a common gain across the frame.
    static float EstimateBits(const Layout& layout, const Spectrum& a, float base_rate, float& slope) {
        float bits = 0.0f;
        for (int b = 0; b < layout.count; ++b) {
            const float value = a.rate[b] + base_rate;
            if (value > 0.0f && a.rate[b] != kInactive) {
                bits += layout.bands[b].width * value;
                slope += layout.bands[b].width;
            }
        }
        return bits > 0.0f ? bits + 50.0f : 1.0f;
    }

    int CountRegionBits(const int16_t* q, int start, int end, int& table) const {
        table = 0;
        if (start >= end) return 0;
        __m128i m = _mm_setzero_si128();
        int i = start;
        for (; i + 8 <= end; i += 8) m = _mm_max_epi16(m, _mm_loadu_si128((const __m128i*)(q + i)));
        m = _mm_max_epi16(m, _mm_srli_si128(m, 8));
        m = _mm_max_epi16(m, _mm_srli_si128(m, 4));
        m = _mm_max_epi16(m, _mm_srli_si128(m, 2));
        int peak = _mm_extract_epi16(m, 0);
        for (; i < end; ++i) peak = std::max(peak, (int)q[i]);
        if (peak == 0) return 0;

        static constexpr int rows[16] = {0, 0, 1, 2, 3, 3, 4, 4, 5, 5, 5, 5, 5, 5, 5, 5};
        const int row = peak < 16 ? rows[peak] : 6;
        const uint64_t* cost = pair_cost[row];
        uint64_t sum = 0;
        if (row == 6) {
            // Clamp four pairs to the escape symbol. Multiplying each
            // pair by (16, 1) gives four packed table indices.
            const __m128i clamp = _mm_set1_epi16(15), dots = _mm_set1_epi32((1 << 16) | 16);
            int j = start;
            for (; j + 8 <= end; j += 8) {
                const __m128i mag = _mm_min_epi16(_mm_loadu_si128((const __m128i*)(q + j)), clamp);
                const __m128i sym = _mm_madd_epi16(mag, dots);
                sum += cost[_mm_extract_epi16(sym, 0)] + cost[_mm_extract_epi16(sym, 2)] +
                       cost[_mm_extract_epi16(sym, 4)] + cost[_mm_extract_epi16(sym, 6)];
            }
            for (; j < end; j += 2)
                sum += cost[(std::min((int)q[j], 15) << 4) | std::min((int)q[j + 1], 15)];
            const int escapes = (int)(sum >> 32);
            int a = 16, b = 24;
            while (peak - 15 >= (1 << linbits[a])) ++a;
            while (peak - 15 >= (1 << linbits[b])) ++b;
            const int ca = (int)(sum & 65535) + escapes * linbits[a];
            const int cb = (int)((sum >> 16) & 65535) + escapes * linbits[b];
            table = ca <= cb ? a : b;
            return std::min(ca, cb);
        }
        for (int j = start; j < end; j += 2) sum += cost[(q[j] << 4) | q[j + 1]];
        table = kPairBooks[row][0];
        int bits = (int)(sum & 65535);
        for (int k = 1; k < 3; ++k) {
            sum >>= 16;
            if (kPairBooks[row][k] && (int)(sum & 65535) < bits) {
                bits = (int)(sum & 65535);
                table = kPairBooks[row][k];
            }
        }
        return bits;
    }

    int FitHuffman(const int16_t* q, int limit, int block_type, Coding& p) const {
        int end = limit;
        const __m128i zero = _mm_setzero_si128();
        const __m128i one = _mm_set1_epi16(1);
        while (end >= 8 && _mm_movemask_epi8(_mm_cmpeq_epi16(
               _mm_loadu_si128((const __m128i*)(q + end - 8)), zero)) == 65535) end -= 8;
        while (end && q[end - 1] == 0) --end;
        int big = end;
        while (big >= 8 && !_mm_movemask_epi8(_mm_cmpgt_epi16(
               _mm_loadu_si128((const __m128i*)(q + big - 8)), one))) big -= 8;
        while (big && q[big - 1] <= 1) --big;
        big = (big + 1) & ~1;
        // A count1 quad may not run past line 576. Move the first pair
        // into big_values if the last quad needs two more lines.
        if (big + ((end - big + 3) & ~3) > kGranuleSamples) big += 2;
        p.big_values = big / 2;
        p.count1 = (end - big + 3) / 4;
        uint32_t sum = 0;
        for (int i = big; i < end; i += 4) sum += quad_cost[QuadSymbol(q + i)];
        p.count1_table = (sum >> 16) < (sum & 65535);
        int bits = (int)std::min(sum >> 16, sum & 65535);
        const int* edges = kSfbLong[sr_index];
        int b0 = std::min(big, 36), b1 = big;
        if (!block_type) {
            // Split earlier in the bass, where an isolated peak can otherwise
            // force a large escape width on the whole middle region.
            static constexpr int8_t kSubR0[23] = {2,2,2,2,2,2,2,2,2,3,3,4,4,5,5,6,7,7,6,7,7,8,9};
            static constexpr int8_t kSubR1[23] = {0,0,0,0,0,1,1,1,2,2,3,3,3,3,4,4,4,5,5,5,5,6,6};
            int bands = 1;
            while (bands < 22 && edges[bands] < big) ++bands;
            p.region0 = kSubR0[bands];
            p.region1 = kSubR1[bands];
            b0 = std::min(big, edges[p.region0 + 1]);
            b1 = std::min(big, edges[p.region0 + p.region1 + 2]);
        }
        bits += CountRegionBits(q, 0, b0, p.table[0]);
        bits += CountRegionBits(q, b0, b1, p.table[1]);
        bits += CountRegionBits(q, b1, big, p.table[2]);
        p.huff_bits = bits;
        return bits;
    }

    void Quantize(const float* scaled, int gain, int limit, int16_t* q) const {
        const __m128 sc = _mm_set1_ps(Scale34(gain));
        // A wider zero interval makes isolated ones pay for their sign and
        // code. For larger values use nearly symmetric rounding.
        const __m128 bias = _mm_set1_ps(0.45f + 0.04f * density);
        const __m128 cutoff = _mm_set1_ps(0.645f + 0.025f * density);
        auto quant4 = [&](const float* v) {
            const __m128 x = _mm_mul_ps(_mm_loadu_ps(v), sc);
            const __m128 y = _mm_add_ps(x, bias);
            return _mm_cvttps_epi32(_mm_and_ps(_mm_cmpge_ps(x, cutoff),
                                                _mm_min_ps(y, _mm_set1_ps((float)kMaxQuant))));
        };
        for (int i = 0; i < limit; i += 8) {
            const __m128i x = quant4(scaled + i), y = quant4(scaled + i + 4);
            _mm_storeu_si128((__m128i*)(q + i), _mm_packs_epi32(x, y));
        }
    }

    void Fit(const float* scaled, int limit, int budget, int floor, int& hint, Plan& p, int16_t* q) const {
        int lo = std::clamp(floor, 0, 255), hi = 255;
        const int target = budget - p.sf_bits;
        int gain = std::clamp(hint, lo, hi);
        int last = 0, prev = 0;
        alignas(16) int16_t trial[kGranuleSamples];
        // A final count1 quad may straddle the cutoff by one pair.
        if (limit < kGranuleSamples) {
            trial[limit] = trial[limit + 1] = 0;
            q[limit] = q[limit + 1] = 0;
        }
        // Use the last gain as a predictor. Fall back to bisection when
        // changes of Huffman table make the local slope unreliable.
        Coding cand;
        bool found = false;
        for (int pass = 0; lo <= hi; ++pass) {
            Quantize(scaled, gain, limit, trial);
            const int bits = FitHuffman(trial, limit, p.block_type, cand);
            const int err = bits - target;
            if (err <= 0) {
                found = true;
                p.gain = gain;
                static_cast<Coding&>(p) = cand;
                std::memcpy(q, trial, limit * sizeof(int16_t));
                hi = gain - 1;
                if (-err < std::max(4, target / 64)) break;
            } else {
                lo = gain + 1;
            }
            if (lo > hi) break;
            int slope = std::max(10, (target + bits) / 42);
            if (pass && prev != gain) {
                const int measured = (err - last) / (prev - gain);
                if (measured > 0) slope = (2 * measured + slope) / 3;
            }
            prev = gain;
            last = err;
            const int delta = (std::abs(err) + slope / 2) / slope;
            gain = pass >= 5 ? (lo + hi) / 2 : std::clamp(gain + (err > 0 ? delta : -delta), lo, hi);
        }
        if (found) hint = p.gain;
        p.total_bits = p.sf_bits + p.huff_bits;
    }

    void EncodeGranule(const Layout& layout, const float* spec, Spectrum& a, int budget, int extra,
                       int block_type, int& hint, Plan& p, int16_t* q) const {
        const bool short_block = block_type == 2;
        const int count = layout.count - layout.windows;
        const int split = short_block ? 18 : 11;
        p = Plan{};
        p.block_type = block_type;
        float low = 1e6f, high = -1e6f;
        float window_min[3] = {1e6f, 1e6f, 1e6f};
        for (int b = 0; b < count; ++b) {
            const float n = a.need[b];
            if (n == kInactive) continue;
            low = std::min(low, n);
            high = std::max(high, n);
            if (short_block) window_min[b % 3] = std::min(window_min[b % 3], n);
        }
        if (budget < 8) return;
        if (low > high) {
            // The final band has no transmitted scalefactor. A high tone can
            // be the only signal in that band, so still fit its global gain.
            bool silent = true;
            for (int b = count; b < layout.count; ++b) if (a.peak[b] > 0.0f) silent = false;
            if (silent) return;
            low = high = 0.0f;
        }
        if (short_block) {
            for (int w = 0; w < 3; ++w) {
                if (window_min[w] <= high)
                    p.subblock_gain[w] = std::clamp((int)((window_min[w] - low) * 0.125f), 0, 7);
            }
        }
        p.sf_scale = high - low > 22.0f || budget < 520;
        const int step = p.sf_scale ? 4 : 2;
        if (high - low > 2.5f && budget > (short_block ? 160 : 90)) {
            const float inv_step = 1.0f / (float)step;
            // Leave the loudest bands at global gain in sparse frames.
            // With room for finer steps, reserve precision for quieter lines.
            const float base = low + 5.0f - 10.0f * density;
            // At low rates going above 3 can add a bit to every
            // scalefactor in the group. Keep the high bands independent.
            const int cap = budget < 1100 ? 3 : 15;
            for (int b = 0; b < count; ++b) {
                const int gain = short_block ? p.subblock_gain[b % 3] * 8 : 0;
                p.sf[b] = std::clamp((int)((a.need[b] - base - gain) * inv_step + 0.5f),
                                     0, b < split ? cap : (short_block ? 7 : 7 + kPretab[b]));
            }
            if (!short_block) {
                bool ok = true;
                for (int b = split; b < count; ++b) if (p.sf[b] < kPretab[b]) ok = false;
                if (ok) {
                    p.preflag = 1;
                    for (int b = split; b < count; ++b) p.sf[b] -= kPretab[b];
                }
            }
            const int high_cap = budget < 450 ? 3 : 7;
            for (int b = split; b < count; ++b) p.sf[b] = std::min(p.sf[b], high_cap);
            int max1 = 0, max2 = 0;
            for (int b = 0; b < split; ++b) max1 = std::max(max1, p.sf[b]);
            for (int b = split; b < count; ++b) max2 = std::max(max2, p.sf[b]);
            p.sf_compress = BestSfCompress(max1, max2, short_block, p.sf_bits);
        }
        // Apply per-band gain once. Each subsequent trial changes just
        // the global gain and can quantize eight consecutive lines at a time.
        float peak = 0.0f;
        for (int b = 0; b < layout.count; ++b) {
            const Band& band = layout.bands[b];
            const int adj = short_block ? 8 * p.subblock_gain[b % 3] + step * p.sf[b]
                                        : step * (p.sf[b] + p.preflag * kPretab[b]);
            const float factor = Scale34(210 - adj);
            peak = std::max(peak, a.peak[b] * exp2_inv[210 + adj + kGainBias]);
            const __m128 scale = _mm_set1_ps(factor);
            int i = band.start;
            for (; i + 4 <= band.end; i += 4)
                _mm_storeu_ps(a.scaled + i, _mm_mul_ps(_mm_loadu_ps(a.scaled + i), scale));
            for (; i < band.end; ++i) a.scaled[i] *= factor;
        }
        const int limit = short_block ? kGranuleSamples : (max_lines + 7) & ~7;
        if (!short_block && limit > max_lines) _mm_storeu_ps(a.scaled + max_lines, _mm_setzero_ps());
        // Before the power step the largest magnitude is kMaxQuant^(4/3).
        static const float gain_range = (16.0f / 3.0f) * std::log2((float)kMaxQuant);
        const int floor = (int)std::ceil(210.0f + 4.0f * FastLog2(peak) - gain_range);
        Fit(a.scaled, limit, budget, floor, hint, p, q);
        if (!short_block && budget <= 1100 && p.huff_bits)
            RestorePeaks(spec, a, limit, budget + std::min(extra, 28), p, q);
    }

    // Recover a peak lost to the zero interval only if its reconstructed
    // amplitude fits the original band and its actual coding cost fits too.
    void RestorePeaks(const float* spec, const Spectrum& a, int limit, int budget,
                      Plan& p, int16_t* q) const {
        const int spare = budget - p.total_bits;
        if (spare < 5) return;
        const int step = p.sf_scale ? 4 : 2;
        const int cap = (1 << kSlen2[p.sf_compress]) - 1;
        int added[8], num = 0, bits = 0;
        Plan cand = p;
        int head = p.big_values * 2 + p.count1 * 4;
        for (int b = 20; b >= 13; --b) {
            const Band& band = long_layout.bands[b];
            if (a.energy[b] <= band.ath) continue;
            const int g = p.gain - step * (p.sf[b] + p.preflag * kPretab[b]);
            const float delta = exp2_inv[g + kGainBias];
            if (a.peak[b] > 0.69f * delta) continue;
            int i = band.start;
            while (i < band.end && !q[i]) ++i;
            if (i < band.end) continue;
            const float norm = std::sqrt(a.energy[b]);
            const float desired = std::min(norm * 0.85f, a.peak[b] * 2.1f);
            const int adj = std::clamp((int)std::round(4.0f / step * FastLog2(delta / desired)),
                                       -p.sf[b], cap - p.sf[b]);
            if (exp2_inv[g - step * adj + kGainBias] > norm * 1.25f) continue;
            int j = band.start;
            for (i = j + 1; i < band.end; ++i)
                if (std::abs(spec[i]) > std::abs(spec[j])) j = i;
            const int add = 5 + std::max(0, (j + 4 - head) / 4);
            if (bits + add > spare) continue;
            bits += add;
            head = std::max(head, j + 1);
            cand.sf[b] += adj;
            q[j] = 1;
            added[num++] = j;
        }
        if (!num) return;
        cand.total_bits = cand.sf_bits + FitHuffman(q, limit, p.block_type, cand);
        if (cand.total_bits <= budget) p = cand;
        else for (int j = 0; j < num; ++j) q[added[j]] = 0;
    }

    void WriteGranule(MainData& bits, const Plan& p, const int16_t* q, const float* spec) const {
        const int s1 = kSlen1[p.sf_compress], s2 = kSlen2[p.sf_compress];
        const int split = p.block_type == 2 ? 18 : 11;
        const int count = p.block_type == 2 ? 36 : 21;
        if (s1) for (int b = 0; b < split; ++b) bits.PutMasked((uint32_t)p.sf[b], s1);
        if (s2) for (int b = split; b < count; ++b) bits.PutMasked((uint32_t)p.sf[b], s2);

        const int* sfbl = kSfbLong[sr_index];
        const int bv_lines = p.big_values * 2;
        int bounds[4];
        int nreg = 3;
        if (p.block_type != 0) {
            const int r0_end = std::min(bv_lines, (p.block_type == 2) ? 36 : sfbl[8]);
            bounds[0] = 0; bounds[1] = r0_end; bounds[2] = bv_lines; bounds[3] = bv_lines;
            nreg = 2;
        } else {
            const int r0_end = std::min(bv_lines, sfbl[p.region0 + 1]);
            const int r1_end = std::min(bv_lines, sfbl[std::min(22, p.region0 + p.region1 + 2)]);
            bounds[0] = 0; bounds[1] = r0_end; bounds[2] = r1_end; bounds[3] = bv_lines;
        }

        for (int reg = 0; reg < nreg; ++reg) {
            const int t = p.table[reg];
            if (t == 0 || bounds[reg] >= bounds[reg + 1]) continue;
            const auto* book = books[kTableBook[t]].data();
            const unsigned esc = linbits[t];
            for (int i = bounds[reg]; i < bounds[reg + 1]; i += 2) {
                const int x = q[i], y = q[i + 1];
                const int sx = std::min(15, x), sy = std::min(15, y);
                const auto& code = book[(sx << 4) | sy];
                uint32_t xx, yy;
                std::memcpy(&xx, spec + i, sizeof(xx));
                std::memcpy(&yy, spec + i + 1, sizeof(yy));
                const unsigned neg_x = xx >> 31;
                const unsigned neg_y = yy >> 31;
                const unsigned nx = x != 0, ny = y != 0;
                uint32_t word = code.bits;
                unsigned len = code.length;
                if (esc && (x >= 15 || y >= 15)) {
                    if (x >= 15) {
                        word = (word << esc) | (x - 15);
                        len += esc;
                    }
                    bits.PutMasked((word << nx) | (neg_x & nx), len + nx);
                    word = y >= 15 ? y - 15 : 0;
                    len = y >= 15 ? esc : 0;
                } else {
                    word = (word << nx) | (neg_x & nx);
                    len += nx;
                }
                bits.PutMasked((word << ny) | (neg_y & ny), len + ny);
            }
        }

        const auto* codes = quad_codes[p.count1_table];
        const int end = bv_lines + p.count1 * 4;
        for (int i = bv_lines; i < end; i += 4) {
            const int signs = _mm_movemask_ps(_mm_loadu_ps(spec + i));
            const auto& code = codes[QuadSymbol(q + i) * 16 + signs];
            bits.PutMasked(code.bits, code.length);
        }
    }

    // Borrow bits on a sudden rise in spectral complexity. Lookahead lets
    // quieter frames bank bits before the rise, even at the start of a track.
    int FrameBudget(int slot_bits, int available, float center, float width, float ratio) {
        const int bank = std::min(slot_bits, 2500);
        const int minimum = std::clamp(slot_bits + 8 * (res_avail - 511), 0, available);
        const float pressure = width < 10.0f ? 24.0f : (slot_bits - 100 * channels - center) / width;
        if (!rate_history) rate_history = pressure;
        const float delta = std::clamp(rate_history - pressure, -3.0f, 3.0f);
        rate_history -= delta * 0.16f;
        const float rise = std::clamp(0.2f * (ratio - 1.0f), -0.5f, 0.5f);
        const float extra = std::clamp((0.2f + 0.6f * density) * delta * width,
                                       -0.45f * slot_bits, 0.5f * slot_bits);
        // Allow for unused bits from byte alignment and discrete gain steps.
        const int target = slot_bits + (int)(slot_bits * (rise + 0.04f) + extra + (8 * res_avail - bank) * 0.3f);
        return std::clamp(target, minimum, available);
    }

    bool ProcessOneLookaheadFrame(std::vector<uint8_t>* popped_frame) {
        if (look_count == 0) return true;
        const QueuedFrame& cur = look_ring[look_head];
        const bool next_want_short = (look_count > 1) ? look_ring[(look_head + 1) & kLookMask].want_short[0] : false;

        int btype[2];
        for (int gr = 0; gr < 2; ++gr) {
            const bool cur_s = cur.want_short[gr];
            const bool nxt_s = (gr == 0) ? cur.want_short[1] : next_want_short;
            if (prev_block_type == 0 || prev_block_type == 3) {
                if (cur_s) btype[gr] = 2;
                else if (nxt_s) btype[gr] = 1;
                else btype[gr] = 0;
            } else if (prev_block_type == 1) {
                btype[gr] = 2;
            } else {
                if (cur_s || nxt_s) btype[gr] = 2;
                else btype[gr] = 3;
            }
            if (btype[gr] == 2 && (prev_block_type == 0 || prev_block_type == 3))
                btype[gr] = nxt_s ? 1 : 0;
            prev_block_type = btype[gr];
        }

        float avg_pe = 0.0f;
        for (int i = 0; i < look_count; ++i) avg_pe += look_ring[(look_head + i) & kLookMask].rough_pe;
        avg_pe = std::max(1.0f, avg_pe / (float)look_count);
        const float cur_ratio = cur.rough_pe / avg_pe;

        const int base = 144000 * bitrate / sample_rate;
        pad_acc += (uint64_t)(144000 * bitrate % sample_rate);
        int padding = 0;
        if (pad_acc >= (uint64_t)sample_rate) {
            padding = 1;
            pad_acc -= (uint64_t)sample_rate;
        }
        const int frame_bytes = base + padding;
        const int side_bytes = channels == 1 ? 17 : 32;
        const int slot_bytes = frame_bytes - 4 - side_bytes;
        if (slot_bytes <= 2) return false;

        alignas(16) float spec[2][2][kGranuleSamples];
        for (int gr = 0; gr < 2; ++gr)
            for (int ch = 0; ch < channels; ++ch)
                Mdct(cur.sub[ch], gr, ch, btype[gr], spec[gr][ch]);

        // Advance lookahead ring now that cur.sub has been consumed.
        look_head = (look_head + 1) & kLookMask;
        --look_count;

        bool use_ms = false;
        if (channels == 2) {
            const __m128 sign = _mm_set1_ps(-0.0f);
            __m128 vlr = _mm_setzero_ps(), vms = _mm_setzero_ps();
            for (int gr = 0; gr < 2; ++gr) {
                const int lim = (btype[gr] == 2) ? kGranuleSamples : max_lines;
                for (int i = 0; i < lim; i += 4) {
                    const __m128 l = _mm_loadu_ps(spec[gr][0] + i);
                    const __m128 r = _mm_loadu_ps(spec[gr][1] + i);
                    // |L+R| + |L-R| = 2 max(|L|, |R|).
                    const __m128 al = _mm_andnot_ps(sign, l), ar = _mm_andnot_ps(sign, r);
                    vlr = _mm_add_ps(vlr, _mm_add_ps(al, ar));
                    vms = _mm_add_ps(vms, _mm_max_ps(al, ar));
                }
            }
            alignas(16) float flr[4], fms[4];
            _mm_store_ps(flr, vlr); _mm_store_ps(fms, vms);
            if ((fms[0] + fms[1] + fms[2] + fms[3]) < (flr[0] + flr[1] + flr[2] + flr[3]) * (1.06f * kInvSqrt2))
                use_ms = true;
        }

        Spectrum analysis[2][2];
        const Layout* layouts[2];
        float center = 0.0f, width = 0.0f;
        for (int gr = 0; gr < 2; ++gr) {
            const Layout& layout = btype[gr] == 2 ? short_layout : long_layout;
            layouts[gr] = &layout;
            if (use_ms) {
                const __m128 invs = _mm_set1_ps(kInvSqrt2);
                for (int i = 0; i < kGranuleSamples; i += 4) {
                    const __m128 l = _mm_loadu_ps(spec[gr][0] + i);
                    const __m128 r = _mm_loadu_ps(spec[gr][1] + i);
                    _mm_storeu_ps(spec[gr][0] + i, _mm_mul_ps(_mm_add_ps(l, r), invs));
                    _mm_storeu_ps(spec[gr][1] + i, _mm_mul_ps(_mm_sub_ps(l, r), invs));
                }
            }
            for (int ch = 0; ch < channels; ++ch)
                AnalyzeBands(layout, spec[gr][ch], analysis[gr][ch]);
            for (int ch = 0; ch < channels; ++ch) {
                Spectrum& a = analysis[gr][ch];
                ShapeBands(layout, a, use_ms ? &analysis[gr][1 - ch] : nullptr, ch != 0, center, width);
            }
        }

        const int slot_bits = slot_bytes * 8;
        const int max_frame_bits = std::min(4095 * 2 * channels, (res_avail + slot_bytes) * 8);
        const int target_bits = FrameBudget(slot_bits, max_frame_bits, center, width, cur_ratio);
        float pe[2][2]{};
        float pe_sum = 0.0f;
        // Refine the common rate once after excluding bands below the zero
        // interval. Allow for about 50 scalefactor bits per granule/channel.
        float base_rate = (target_bits - 100 * channels - center) / std::max(1.0f, width);
        for (int pass = 0; pass < 2; ++pass) {
            pe_sum = 0.0f;
            float slope = 0.0f;
            for (int gr = 0; gr < 2; ++gr) {
                for (int ch = 0; ch < channels; ++ch) {
                    float bits = EstimateBits(*layouts[gr], analysis[gr][ch], base_rate, slope);
                    if (ch && use_ms) bits *= 0.87f + 0.12f * density;
                    pe[gr][ch] = bits;
                    pe_sum += bits;
                }
            }
            base_rate += (target_bits - pe_sum) / std::max(1.0f, slope);
        }

        int budgets[2][2]{};
        int assigned = 0;
        for (int gr = 0; gr < 2; ++gr) {
            for (int ch = 0; ch < channels; ++ch) {
                int b = std::clamp((int)(target_bits * (pe[gr][ch] / pe_sum)), 0, 4095);
                budgets[gr][ch] = b;
                assigned += b;
            }
        }
        int rem_bits = target_bits - assigned;
        for (int gr = 0; gr < 2 && rem_bits > 0; ++gr) {
            for (int ch = 0; ch < channels && rem_bits > 0; ++ch) {
                const int add = std::min(rem_bits, 4095 - budgets[gr][ch]);
                budgets[gr][ch] += add;
                rem_bits -= add;
            }
        }

        // Divide any remaining reservoir headroom equally. No granule may
        // borrow another's budget or exceed the 12-bit part2_3_length.
        const int extra = (max_frame_bits - target_bits) / (2 * channels);
        int used = 0;
        for (int gr = 0; gr < 2; ++gr) {
            for (int ch = 0; ch < channels; ++ch) {
                const int budget = budgets[gr][ch];
                EncodeGranule(*layouts[gr], spec[gr][ch], analysis[gr][ch], budget,
                               std::min(4095 - budget, extra), btype[gr], last_gain[ch], plans[gr][ch], quant[gr][ch]);
                used += plans[gr][ch].total_bits;
            }
        }

        MainData main_w;
        for (int gr = 0; gr < 2; ++gr)
            for (int ch = 0; ch < channels; ++ch)
                WriteGranule(main_w, plans[gr][ch], quant[gr][ch], spec[gr][ch]);
        if (main_w.used != (unsigned)used || used > max_frame_bits) return false;
        if (used & 31) main_w.PutMasked(0, 32 - (used & 31));
        const int main_used = (used + 7) / 8;
        if (main_used > res_avail + slot_bytes) return false;

        const int mdb = res_avail;
        out_bits.Clear();
        out_bits.Put(0x7FF, 11);
        out_bits.Put(3, 2);
        out_bits.Put(1, 2);
        out_bits.Put(1, 1);
        out_bits.Put((uint32_t)br_index, 4);
        out_bits.Put((uint32_t)sr_index, 2);
        out_bits.Put((uint32_t)padding, 1);
        out_bits.Put(0, 1);
        // Some demuxers reject the first frame if the next one changes
        // channel mode. Signal M/S only through the joint stereo extension.
        out_bits.Put(channels == 1 ? 3u : 1u, 2);
        out_bits.Put(use_ms ? 2u : 0u, 2);
        out_bits.Put(0, 1);
        out_bits.Put(1, 1);
        out_bits.Put(0, 2);

        out_bits.Put((uint32_t)mdb, 9);
        out_bits.Put(0, channels == 1 ? 5 : 3);
        out_bits.Put(0, 4 * channels);
        for (int gr = 0; gr < 2; ++gr) {
            for (int ch = 0; ch < channels; ++ch) {
                const Plan& p = plans[gr][ch];
                out_bits.Put((uint32_t)p.total_bits, 12);
                out_bits.Put((uint32_t)p.big_values, 9);
                out_bits.Put((uint32_t)p.gain, 8);
                out_bits.Put((uint32_t)p.sf_compress, 4);
                if (p.block_type != 0) {
                    out_bits.Put(1, 1);
                    out_bits.Put((uint32_t)p.block_type, 2);
                    out_bits.Put(0, 1);
                    out_bits.Put((uint32_t)p.table[0], 5);
                    out_bits.Put((uint32_t)p.table[1], 5);
                    out_bits.Put((uint32_t)p.subblock_gain[0], 3);
                    out_bits.Put((uint32_t)p.subblock_gain[1], 3);
                    out_bits.Put((uint32_t)p.subblock_gain[2], 3);
                } else {
                    out_bits.Put(0, 1);
                    out_bits.Put((uint32_t)p.table[0], 5);
                    out_bits.Put((uint32_t)p.table[1], 5);
                    out_bits.Put((uint32_t)p.table[2], 5);
                    out_bits.Put((uint32_t)p.region0, 4);
                    out_bits.Put((uint32_t)p.region1, 3);
                }
                out_bits.Put((uint32_t)p.preflag, 1);
                out_bits.Put((uint32_t)p.sf_scale, 1);
                out_bits.Put((uint32_t)p.count1_table, 1);
            }
        }
        if (out_bits.Bits() != (size_t)(4 + side_bytes) * 8) return false;

        OutFrame& of = out_ring[(out_head + out_count) & kOutMask];
        of.frame_bytes = frame_bytes;
        of.header_side = 4 + side_bytes;
        of.slot_bytes = slot_bytes;
        std::memcpy(of.bytes, out_bits.BytesVector().data(), (size_t)of.header_side);
        std::memset(of.bytes + of.header_side, 0, (size_t)slot_bytes);
        ++out_count;

        int skip_from_end = mdb + slot_bytes;
        int rel = out_count - 1;
        while (rel > 0 && skip_from_end > out_ring[(out_head + rel) & kOutMask].slot_bytes) {
            skip_from_end -= out_ring[(out_head + rel) & kOutMask].slot_bytes;
            --rel;
        }
        int soff = out_ring[(out_head + rel) & kOutMask].slot_bytes - skip_from_end;
        int src = 0;
        while (src < main_used) {
            OutFrame& dstf = out_ring[(out_head + rel) & kOutMask];
            const int avail = dstf.slot_bytes - soff;
            const int take = std::min(avail, main_used - src);
            std::memcpy(dstf.bytes + dstf.header_side + soff, main_w.data + src, (size_t)take);
            src += take;
            soff += take;
            if (soff == dstf.slot_bytes && src < main_used) {
                ++rel;
                soff = 0;
            }
        }

        res_avail = std::min(511, mdb + slot_bytes - main_used);

        if (popped_frame) popped_frame->clear();
        int tail_slots = 0;
        for (int i = 1; i < out_count; ++i) tail_slots += out_ring[(out_head + i) & kOutMask].slot_bytes;
        if (out_count > 1 && (tail_slots >= 511 || out_count >= kOutRing - 1)) {
            const OutFrame& front = out_ring[out_head];
            if (popped_frame) popped_frame->assign(front.bytes, front.bytes + front.frame_bytes);
            out_head = (out_head + 1) & kOutMask;
            --out_count;
        }
        return true;
    }

    bool EnqueueAndEncode(const float* const* pcm, std::vector<uint8_t>& frame) {
        frame.clear();
        QueuedFrame& qf = look_ring[(look_head + look_count) & kLookMask];
        for (int ch = 0; ch < channels; ++ch) Analyze(pcm[ch], ch, qf.sub[ch]);

        float frame_pe = 0.0f;
        for (int gr = 0; gr < 2; ++gr) {
            bool transient = late_attack;
            late_attack = false;
            for (int seg = 0; seg < 3; ++seg) {
                __m128 vhf = _mm_setzero_ps(), vlo = _mm_setzero_ps();
                for (int t = gr * 18 + seg * 6; t < gr * 18 + seg * 6 + 6; ++t) {
                    for (int ch = 0; ch < channels; ++ch) {
                        const float* row = qf.sub[ch][t];
                        const __m128 s0 = _mm_loadu_ps(row);
                        vlo = _mm_add_ps(vlo, _mm_mul_ps(s0, s0));
                        for (int sb = 4; sb < kSubbands; sb += 4) {
                            const __m128 s = _mm_loadu_ps(row + sb);
                            vhf = _mm_add_ps(vhf, _mm_mul_ps(s, s));
                        }
                    }
                }
                alignas(16) float fhf[4], flo[4];
                _mm_store_ps(fhf, vhf); _mm_store_ps(flo, vlo);
                const float hf = fhf[0] + fhf[1] + fhf[2] + fhf[3];
                const float tot = hf + flo[0] + flo[1] + flo[2] + flo[3];
                if (hf > prev_hf_e * (12.0f - 6.0f * density) && hf > 1.5e-3f) {
                    // The last six slots fall outside this short MDCT. They
                    // feed the first short window of the next granule.
                    if (seg == 2) late_attack = true;
                    else transient = true;
                }
                prev_hf_e = std::max(1e-7f, 0.45f * prev_hf_e + 0.55f * hf);
                if (tot > 1e-5f) frame_pe += FastLog2(tot * 1e5f);
            }
            qf.want_short[gr] = transient;
        }
        qf.rough_pe = std::max(0.05f, frame_pe);
        ++look_count;

        if (look_count >= kLookahead) {
            return ProcessOneLookaheadFrame(&frame);
        }
        return true;
    }

    void FlushAll(std::vector<std::vector<uint8_t>>& tail) {
        tail.clear();
        while (look_count > 0) {
            std::vector<uint8_t> popped;
            if (!ProcessOneLookaheadFrame(&popped)) break;
            if (!popped.empty()) tail.push_back(std::move(popped));
        }
        while (out_count > 0) {
            const OutFrame& front = out_ring[out_head];
            tail.emplace_back(front.bytes, front.bytes + front.frame_bytes);
            out_head = (out_head + 1) & kOutMask;
            --out_count;
        }
        res_avail = 0;
    }
};

Mp3Encoder::Mp3Encoder() : impl_(new Impl()) {}

Mp3Encoder::~Mp3Encoder() { delete impl_; }

bool Mp3Encoder::Open(int sample_rate, int channels, int bitrate) {
    ready_ = false;
    if (!impl_) impl_ = new Impl();
    if (sample_rate == 48000) impl_->sr_index = 1;
    else if (sample_rate == 44100) impl_->sr_index = 0;
    else if (sample_rate == 32000) impl_->sr_index = 2;
    else return false;
    if (channels < 1 || channels > 2) return false;
    int br_index = 0;
    for (int i = 1; i < 15; ++i)
        if (kBitrates[i] == bitrate) br_index = i;
    if (!br_index) return false;
    impl_->sample_rate = sample_rate;
    impl_->channels = channels;
    impl_->bitrate = bitrate;
    impl_->br_index = br_index;
    impl_->ready = true;
    impl_->InitTables();
    impl_->pad_acc = 0;
    impl_->res_avail = 0;
    impl_->late_attack = false;
    impl_->prev_hf_e = 1e-6f;
    impl_->rate_history = 0.0f;
    impl_->prev_block_type = 0;
    impl_->last_gain[0] = impl_->last_gain[1] = 140;
    impl_->look_head = 0;
    impl_->look_count = 0;
    impl_->out_head = 0;
    impl_->out_count = 0;
    std::memset(impl_->history, 0, sizeof impl_->history);
    std::memset(impl_->prev_sub, 0, sizeof impl_->prev_sub);
    impl_->offset[0] = impl_->offset[1] = 0;
    ready_ = true;
    return true;
}

bool Mp3Encoder::Encode(const float* const* channel_data, std::vector<uint8_t>& frame) {
    if (!ready_ || !impl_ || !channel_data || !channel_data[0] ||
        (impl_->channels == 2 && !channel_data[1]))
        return false;
    return impl_->EnqueueAndEncode(channel_data, frame);
}

void Mp3Encoder::Flush(std::vector<std::vector<uint8_t>>& tail) {
    if (!ready_ || !impl_) return;
    impl_->FlushAll(tail);
}

}  // namespace cordinal::encode
