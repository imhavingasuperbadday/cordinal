// cordinal AAC-LC encoder: MDCT, band quantization, codebook selection,
// Huffman emission and ADTS framing.
#include "aac_lc_encoder.h"
#include "bitwriter.h"

#include "../audio_aac_tables.h"
#include "../audio_bits.h"
#include "../audio_mdct.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <emmintrin.h>
#include <span>

namespace cordinal::encode {
namespace {

using namespace nativeaudio::aacdata;

constexpr double kPi = 3.14159265358979323846;
constexpr int kFrameLen = 1024;
constexpr int kMaxBands = 64;

const uint16_t* const kCodeTables[12] = {
    codes0, codes1, codes2, codes3, codes4, codes5,
    codes6, codes7, codes8, codes9, codes10, codes11,
};
constexpr size_t kCodeCounts[12] = {
    std::size(codes0), std::size(codes1), std::size(codes2), std::size(codes3),
    std::size(codes4), std::size(codes5), std::size(codes6), std::size(codes7),
    std::size(codes8), std::size(codes9), std::size(codes10), std::size(codes11),
};

// Each book numbers its symbols densely. Even the longest scale-factor
// code needs only 19 bits.
constexpr auto kOffsets = [] {
    std::array<size_t, 13> offsets{};
    for (size_t i = 0; i < 12; ++i) offsets[i + 1] = offsets[i] + kCodeCounts[i];
    return offsets;
}();

struct Code {
    uint32_t bits : 24;
    uint32_t length : 8;
};

// Books 1..10 come in pairs with identical symbol numbering. An offset
// encodes signed values directly, otherwise nonzero values carry sign bits.
struct BookShape {
    int dim, base, offset;
};
constexpr BookShape kShapes[] = {{4, 3, 1}, {4, 3, 0}, {2, 9, 4}, {2, 8, 0}, {2, 13, 0}, {2, 17, 0}};

int Symbol(const int16_t* q, BookShape shape) {
    int symbol = 0;
    for (int j = 0; j < shape.dim; ++j) {
        const int digit = shape.offset ? q[j] + shape.offset : std::min(16, std::abs((int)q[j]));
        symbol = symbol * shape.base + digit;
    }
    return symbol;
}

std::span<const uint16_t> LongBands(int sr_index) {
    if (sr_index < 2) return bands140;
    if (sr_index == 2) return bands138;
    if (sr_index < 5) return bands129;
    if (sr_index == 5) return bands131;
    if (sr_index < 8) return bands136;
    if (sr_index < 11) return bands134;
    return bands132;
}

inline double Pow34(double x) {
    if (x <= 0.0) return 0.0;
    if (x > 1.0e12) return 1.0e9;
    return std::sqrt(x * std::sqrt(x));
}

}  // namespace

struct AacLcEncoder::Impl {
    int sample_rate = 0;
    int channels = 0;
    int bitrate = 0;
    int sr_index = 0;
    bool ready = false;
    bool flushed = false;
    uint64_t received = 0;

    Code codes[kOffsets.back()]{};
    float taper[kFrameLen]{};
    nativeaudio::Mdct mdct;
    BitWriter out_bits;
    float history[2][3][kFrameLen]{};

    void InitTables() {
        for (int book = 0; book < 12; ++book) {
            uint32_t position = 0;
            const uint16_t* leaves = kCodeTables[book];
            for (size_t i = 0; i < kCodeCounts[book]; ++i) {
                const unsigned n = leaves[i] & 31u;
                const unsigned symbol = leaves[i] >> 5;
                const uint32_t code = n ? position >> (32 - n) : 0;
                position += n ? (1u << (32 - n)) : 0;
                if (symbol < kCodeCounts[book] && n) codes[kOffsets[book] + symbol] = {code, n};
            }
        }
        // The low-overlap sine window is signalled with window_shape 0, so the
        // filterbank and decoder use the same taper without a KBD table.
        for (int i = 0; i < kFrameLen; ++i)
            taper[i] = (float)std::sin(kPi * (i + 0.5) / (2.0 * kFrameLen));
        mdct.Init(2 * kFrameLen);
    }

    void Mdct(const float* previous, const float* current, float* out) {
        constexpr int kHalfLen = kFrameLen / 2;
        float x[2 * kFrameLen];
        for (int i = 0; i < kFrameLen; ++i) {
            x[i] = previous[i] * taper[i];
            x[kFrameLen + i] = current[i] * taper[kFrameLen - 1 - i];
        }
        float z[kFrameLen];
        for (int r = 0; r < kHalfLen; ++r) {
            z[r] = -x[3 * kHalfLen + r] - x[3 * kHalfLen - 1 - r];
            z[kHalfLen + r] = x[r] - x[2 * kHalfLen - 1 - r];
        }
        mdct.Dct(z, out);
        const __m128 two = _mm_set1_ps(2.0f);
        for (int i = 0; i < kFrameLen; i += 4)
            _mm_storeu_ps(out + i, _mm_mul_ps(_mm_loadu_ps(out + i), two));
    }

    int MaxSfb(const std::span<const uint16_t>& bands, const float* spec) const {
        const int count = (int)bands.size() - 1;
        float peak = 0.0f;
        for (int i = 0; i < kFrameLen; ++i) peak = std::max(peak, std::fabs(spec[i]));
        if (peak < 1.0e-7f) return 0;
        const float floor = peak * 1.0e-5f;
        int last = 0;
        for (int b = 0; b < count; ++b)
            for (int i = bands[b]; i < bands[b + 1]; ++i)
                if (std::fabs(spec[i]) > floor) {
                    last = b + 1;
                    break;
                }
        return std::min(last, count);
    }

    void Quantize(const float* spec, const float* mag34, int count, int gain, int16_t* q) const {
        const float scale = (float)std::exp2((100 - gain) * 0.1875);
        const __m128 vscale = _mm_set1_ps(scale);
        const __m128 vbias = _mm_set1_ps(0.4054f);
        const __m128 vcap = _mm_set1_ps(8190.0f);
        const __m128 vzero = _mm_setzero_ps();
        int i = 0;
        for (; i + 4 <= count; i += 4) {
            const __m128 m = _mm_min_ps(_mm_add_ps(_mm_mul_ps(_mm_loadu_ps(mag34 + i), vscale), vbias), vcap);
            __m128i qi = _mm_cvttps_epi32(m);
            const __m128i neg = _mm_castps_si128(_mm_cmplt_ps(_mm_loadu_ps(spec + i), vzero));
            qi = _mm_sub_epi32(_mm_xor_si128(qi, neg), neg);
            const __m128i packed = _mm_packs_epi32(qi, qi);
            _mm_storel_epi64((__m128i*)(q + i), packed);
        }
        for (; i < count; ++i) {
            int value = (int)(mag34[i] * scale + 0.4054f);
            if (value > 8190) value = 8190;
            q[i] = (int16_t)(spec[i] < 0.0f ? -value : value);
        }
    }

    int ChooseBook(const int16_t* q, int start, int end, int& out_cost) const {
        __m128i peaks = _mm_setzero_si128();
        int at = start;
        for (; at + 8 <= end; at += 8) {
            const __m128i v = _mm_loadu_si128((const __m128i*)(q + at));
            peaks = _mm_max_epi16(peaks, _mm_max_epi16(v, _mm_sub_epi16(_mm_setzero_si128(), v)));
        }
        peaks = _mm_max_epi16(peaks, _mm_srli_si128(peaks, 8));
        peaks = _mm_max_epi16(peaks, _mm_srli_si128(peaks, 4));
        peaks = _mm_max_epi16(peaks, _mm_srli_si128(peaks, 2));
        int peak = _mm_extract_epi16(peaks, 0);
        for (; at < end; ++at) peak = std::max(peak, (int)std::abs(q[at]));
        if (!peak) { out_cost = 0; return 0; }
        int first = 11;
        if (peak <= 2 && (end - start) % 4 == 0) first = peak == 1 ? 1 : 3;
        else if (peak <= 4) first = 5;
        else if (peak <= 7) first = 7;
        else if (peak <= 12) first = 9;

        const BookShape shape = kShapes[first / 2];
        const Code* a = codes + kOffsets[first];
        const Code* b = a + kCodeCounts[first];
        int costA = 0, costB = 0;
        for (int i = start; i < end; i += shape.dim) {
            const int symbol = Symbol(q + i, shape);
            costA += a[symbol].length;
            if (first != 11) costB += b[symbol].length;
        }
        const bool second = first != 11 && costB < costA;
        out_cost = second ? costB : costA;
        if (!shape.offset) {
            for (int i = start; i < end; ++i) {
                out_cost += q[i] != 0;
                const unsigned m = std::abs((int)q[i]);
                if (m >= 16) out_cost += 2 * (int)nativeaudio::HighestBit(m) - 3;
            }
        }
        return first + second;
    }

    int AnalyzeBands(const int16_t* q, const std::span<const uint16_t>& bands, int max_sfb,
                     uint8_t* books) const {
        int spectral = 0;
        for (int b = 0; b < max_sfb; ++b) {
            int cost = 0;
            books[b] = (uint8_t)ChooseBook(q, bands[b], bands[b + 1], cost);
            spectral += cost;
        }
        return spectral;
    }

    void WriteSections(BitWriter& bits, const uint8_t* books, int max_sfb) const {
        for (int b = 0; b < max_sfb;) {
            const int book = books[b];
            int run = 1;
            while (b + run < max_sfb && books[b + run] == book) ++run;
            bits.Put((uint32_t)book, 4);
            int left = run;
            while (left >= 31) {
                bits.Put(31, 5);
                left -= 31;
            }
            bits.Put((uint32_t)left, 5);
            b += run;
        }
    }

    void WriteScaleFactors(BitWriter& bits, const uint8_t* books, int max_sfb) const {
        // All bands share global_gain, so every transmitted delta is zero; the
        // scalefactor codebook maps zero to symbol 60.
        const Code zero = codes[60];
        for (int b = 0; b < max_sfb; ++b)
            if (books[b]) bits.Put(zero.bits, zero.length);
    }

    void WriteSpectral(BitWriter& bits, const int16_t* q, const std::span<const uint16_t>& bands,
                       int max_sfb, const uint8_t* books) const {
        for (int b = 0; b < max_sfb; ++b) {
            const int book = books[b];
            if (!book) continue;
            const BookShape s = kShapes[(book - 1) / 2];
            for (int at = bands[b]; at < bands[b + 1]; at += s.dim) {
                const int16_t* values = q + at;
                const Code code = codes[kOffsets[book] + Symbol(values, s)];
                bits.Put(code.bits, code.length);
                if (!s.offset) {
                    for (int j = 0; j < s.dim; ++j)
                        if (values[j]) bits.Put(values[j] < 0 ? 1u : 0u, 1);
                }
                if (book == 11) {
                    for (int j = 0; j < s.dim; ++j) {
                        const int m = std::abs(values[j]);
                        if (m >= 16) {
                            const unsigned n = nativeaudio::HighestBit((unsigned)m);
                            bits.Put(((1u << (n - 4)) - 1) << 1, n - 3);
                            bits.Put((uint32_t)m, n);
                        }
                    }
                }
            }
        }
    }

    void WriteIcs(BitWriter& bits, int max_sfb) const {
        bits.Put(0, 1);              // ics_reserved_bit
        bits.Put(0, 2);              // window_sequence: only long blocks
        bits.Put(0, 1);              // window_shape: sine (matches the filterbank)
        bits.Put((uint32_t)max_sfb, 6);
        bits.Put(0, 1);              // predictor_data_present
    }

    void WriteChannel(BitWriter& bits, int gain, const int16_t* q,
                      const std::span<const uint16_t>& bands, int max_sfb,
                      const uint8_t* books, bool write_ics = false) const {
        bits.Put((uint32_t)gain, 8);
        if (write_ics) WriteIcs(bits, max_sfb);
        WriteSections(bits, books, max_sfb);
        WriteScaleFactors(bits, books, max_sfb);
        bits.Put(0, 1);              // pulse_data_present
        bits.Put(0, 1);              // tns_data_present
        bits.Put(0, 1);              // gain_control_data_present (SSR only)
        WriteSpectral(bits, q, bands, max_sfb, books);
    }

    int EstimateRawBytes(const float spec[2][kFrameLen], const float mag34[2][kFrameLen],
                         const std::span<const uint16_t>& bands, int max_sfb, int gain) const {
        int bits = channels == 1 ? 18 : 21;
        const int zero_len = codes[60].length;
        const int line_count = max_sfb ? bands[max_sfb] : 0;
        int16_t q[kFrameLen];
        uint8_t books[kMaxBands]{};
        for (int ch = 0; ch < channels; ++ch) {
            Quantize(spec[ch], mag34[ch], line_count, gain, q);
            bits += 11 + AnalyzeBands(q, bands, max_sfb, books);
            for (int b = 0; b < max_sfb;) {
                const int book = books[b];
                int run = 1;
                while (b + run < max_sfb && books[b + run] == book) ++run;
                bits += 4 + 5 * (run / 31 + 1);
                if (book) bits += run * zero_len;
                b += run;
            }
        }
        return (bits + 3 + 7) / 8;
    }

    void BuildElements(BitWriter& bits, const float spec[2][kFrameLen], const float mag34[2][kFrameLen],
                       int max_sfb, int gain, bool ms, int16_t q[2][kFrameLen], uint8_t books[2][kMaxBands]) const {
        const auto bands = LongBands(sr_index);
        const int line_count = max_sfb ? bands[max_sfb] : 0;
        for (int ch = 0; ch < channels; ++ch) {
            Quantize(spec[ch], mag34[ch], line_count, gain, q[ch]);
            AnalyzeBands(q[ch], bands, max_sfb, books[ch]);
        }
        if (channels == 1) {
            bits.Put(0, 3);          // ID_SCE
            bits.Put(0, 4);          // element_instance_tag
            WriteChannel(bits, gain, q[0], bands, max_sfb, books[0], true);
        } else {
            bits.Put(1, 3);          // ID_CPE
            bits.Put(0, 4);
            bits.Put(1, 1);          // common_window
            WriteIcs(bits, max_sfb);
            bits.Put(ms ? 2 : 0, 2); // Use the same channel basis in every band.
            WriteChannel(bits, gain, q[0], bands, max_sfb, books[0]);
            WriteChannel(bits, gain, q[1], bands, max_sfb, books[1]);
        }
    }

    // Smallest global gain that does not clamp the largest coded line. A lower
    // gain looks cheaper only because every oversized value stops growing at 8190,
    // so the rate search must not choose one.
    int LowestGain(const float spec[2][kFrameLen], const std::span<const uint16_t>& bands, int max_sfb) const {
        float peak = 0.0f;
        for (int ch = 0; ch < channels; ++ch)
            for (int b = 0; b < max_sfb; ++b)
                for (int i = bands[b]; i < bands[b + 1]; ++i) peak = std::max(peak, std::fabs(spec[ch][i]));
        if (!(peak > 0.0f)) return 0;
        const double limit = std::pow(8190.0, 4.0 / 3.0);
        const double step = (double)peak * 32768.0 / limit;
        return std::clamp((int)std::ceil(100.0 + 4.0 * std::log2(std::max(step, 1.0e-9))), 0, 255);
    }

    // A common window lets the two channels share a center signal. Keep L/R
    // for wide mixes and panned sources where the difference is substantial.
    static bool MidSide(float* left, float* right) {
        const __m128 sign = _mm_set1_ps(-0.0f);
        __m128 mid = _mm_setzero_ps(), side = _mm_setzero_ps();
        for (int i = 0; i < kFrameLen; i += 4) {
            const __m128 l = _mm_loadu_ps(left + i), r = _mm_loadu_ps(right + i);
            mid = _mm_add_ps(mid, _mm_andnot_ps(sign, _mm_add_ps(l, r)));
            side = _mm_add_ps(side, _mm_andnot_ps(sign, _mm_sub_ps(l, r)));
        }
        auto sum = [](__m128 v) {
            float a[4];
            _mm_storeu_ps(a, v);
            return a[0] + a[1] + a[2] + a[3];
        };
        const float m = sum(mid), s = sum(side);
        if (std::min(m, s) >= 0.35f * std::max(m, s)) return false;
        const __m128 half = _mm_set1_ps(0.5f);
        for (int i = 0; i < kFrameLen; i += 4) {
            const __m128 l = _mm_loadu_ps(left + i), r = _mm_loadu_ps(right + i);
            _mm_storeu_ps(left + i, _mm_mul_ps(_mm_add_ps(l, r), half));
            _mm_storeu_ps(right + i, _mm_mul_ps(_mm_sub_ps(l, r), half));
        }
        return true;
    }

    bool EncodeBlock(float spec[2][kFrameLen], std::vector<uint8_t>& frame,
                     const uint8_t* ext_payload = nullptr, size_t ext_bytes = 0, bool raw_only = false) {
        const auto bands = LongBands(sr_index);
        const bool ms = channels == 2 && MidSide(spec[0], spec[1]);
        int max_sfb = 0;
        for (int ch = 0; ch < channels; ++ch) max_sfb = std::max(max_sfb, MaxSfb(bands, spec[ch]));

        const int target_bytes =
            (int)(((uint64_t)bitrate * 1000 * kFrameLen + 8ull * sample_rate - 1) / (8ull * sample_rate));
        if (target_bytes <= 8) return false;
        const int ext_hdr_bits = ext_bytes ? (ext_bytes < 15 ? 7 : 15) : 0;
        const int ext_cost_bytes = ext_bytes ? (int)((ext_hdr_bits + ext_bytes * 8 + 7) / 8) : 0;
        const int target_raw = std::max(16, (raw_only ? target_bytes : target_bytes - 7) - ext_cost_bytes);
        float mag34[2][kFrameLen]{};
        const int active = max_sfb ? bands[max_sfb] : 0;
        const __m128 absMask = _mm_castsi128_ps(_mm_set1_epi32(0x7FFFFFFF));
        const __m128 gain32k = _mm_set1_ps(32768.0f);
        const __m128 limit12 = _mm_set1_ps(1.0e12f);
        for (int ch = 0; ch < channels; ++ch) {
            int i = 0;
            for (; i + 4 <= active; i += 4) {
                const __m128 v = _mm_loadu_ps(spec[ch] + i);
                const __m128 finite = _mm_cmpeq_ps(v, v);
                const __m128 x = _mm_min_ps(_mm_mul_ps(_mm_and_ps(_mm_and_ps(v, absMask), finite), gain32k), limit12);
                _mm_storeu_ps(mag34[ch] + i, _mm_sqrt_ps(_mm_mul_ps(x, _mm_sqrt_ps(x))));
            }
            for (; i < active; ++i)
                mag34[ch][i] = (float)Pow34(std::fabs((double)spec[ch][i]) * 32768.0);
        }

        // Drop high scalefactor bands only if the requested rate cannot fit the
        // full band at maximum gain.
        int chosen_gain = -1, chosen_sfb = max_sfb;
        for (int sfb = max_sfb; sfb >= 0 && chosen_gain < 0; --sfb) {
            int lo = LowestGain(spec, bands, sfb), hi = 255, best = -1;
            while (lo <= hi) {
                const int mid = (lo + hi) / 2;
                if (EstimateRawBytes(spec, mag34, bands, sfb, mid) <= target_raw) {
                    best = mid;
                    hi = mid - 1;
                } else {
                    lo = mid + 1;
                }
            }
            if (best >= 0) {
                chosen_gain = best;
                chosen_sfb = sfb;
            }
        }
        if (chosen_gain < 0) return false;
        int16_t q[2][kFrameLen];
        uint8_t books[2][kMaxBands]{};
        out_bits.Clear();
        out_bits.Reserve((size_t)target_raw + 32);
        BuildElements(out_bits, spec, mag34, chosen_sfb, chosen_gain, ms, q, books);

        if (ext_payload && ext_bytes > 0) {
            if (ext_bytes > 269) return false;
            out_bits.Put(6, 3);  // ID_FIL
            if (ext_bytes < 15) {
                out_bits.Put((uint32_t)ext_bytes, 4);
            } else {
                out_bits.Put(15, 4);
                out_bits.Put((uint32_t)(ext_bytes - 14), 8);
            }
            for (size_t i = 0; i < ext_bytes; ++i) out_bits.Put(ext_payload[i], 8);
        }

        if (!raw_only) {
            // Choose the largest fill payload that still leaves the ADTS frame at
            // or below the target size. A fill element is legal before ID_END and
            // keeps the stream close to the requested constant rate.
            // Reserve the end marker and the short header. Extended fills
            // spend another byte on length, including at the 15-byte boundary.
            const int spare = target_raw * 8 - (int)out_bits.Bits() - 3 - 7;
            const int bytes = std::max(0, spare / 8);
            const int best_fill = std::min(269, bytes - (bytes >= 15));
            if (best_fill) {
                out_bits.Put(6, 3);  // ID_FIL
                if (best_fill < 15) {
                    out_bits.Put((uint32_t)best_fill, 4);
                } else {
                    out_bits.Put(15, 4);
                    out_bits.Put((uint32_t)(best_fill - 14), 8);
                }
                out_bits.PutZeros((uint32_t)best_fill * 8u);
            }
        }
        out_bits.Put(7, 3);              // ID_END
        out_bits.Align();
        const std::vector<uint8_t>& raw = out_bits.BytesVector();
        if (raw_only) {
            frame = raw;
            return true;
        }

        const size_t total = 7 + raw.size();
        if (total >= (1u << 13)) return false;
        frame.assign(total, 0);
        frame[0] = 0xFF;
        frame[1] = 0xF1;             // MPEG-4, Layer 0, no CRC
        frame[2] = (uint8_t)((1 << 6) | (sr_index << 2) | ((channels >> 2) & 1));
        frame[3] = (uint8_t)(((channels & 3) << 6) | ((total >> 11) & 3));
        frame[4] = (uint8_t)((total >> 3) & 0xFF);
        frame[5] = (uint8_t)(((total & 7) << 5) | 0x1F);
        frame[6] = 0xFC;
        std::copy(raw.begin(), raw.end(), frame.begin() + 7);
        return true;
    }

    bool Encode(const float* const* pcm, std::vector<uint8_t>& frame,
                const uint8_t* ext_payload = nullptr, size_t ext_bytes = 0, bool raw_only = false) {
        float spec[2][kFrameLen];
        for (int ch = 0; ch < channels; ++ch)
            Mdct(history[ch][0], history[ch][1], spec[ch]);
        for (int ch = 0; ch < channels; ++ch) {
            std::memcpy(history[ch][0], history[ch][1], sizeof history[ch][0]);
            std::memcpy(history[ch][1], history[ch][2], sizeof history[ch][1]);
            for (int i = 0; i < kFrameLen; ++i) history[ch][2][i] = pcm[ch][i];
        }
        ++received;
        return EncodeBlock(spec, frame, ext_payload, ext_bytes, raw_only);
    }

    bool FlushFrame(int block, const uint8_t* ext_payload, size_t ext_bytes, bool raw_only,
                    std::vector<uint8_t>& frame) {
        if (!received || block < 0 || block > 2) return false;
        float zero[kFrameLen]{};
        float spec[2][kFrameLen];
        for (int ch = 0; ch < channels; ++ch)
            Mdct(history[ch][block], block < 2 ? history[ch][block + 1] : zero, spec[ch]);
        return EncodeBlock(spec, frame, ext_payload, ext_bytes, raw_only);
    }

    void Flush(std::vector<std::vector<uint8_t>>& frames) {
        if (flushed) return;
        flushed = true;
        if (!received) return;
        // The three held blocks are B[N-2], B[N-1] and the final input block.
        // Three tail frames finish the transform and leave enough media for the
        // M4A edit list to trim both the priming and the final partial frame.
        for (int block = 0; block < 3; ++block) {
            std::vector<uint8_t> frame;
            if (FlushFrame(block, nullptr, 0, false, frame) && !frame.empty()) frames.push_back(std::move(frame));
        }
    }
};

AacLcEncoder::AacLcEncoder() : impl_(new Impl()) {}

AacLcEncoder::~AacLcEncoder() { delete impl_; }

bool AacLcEncoder::Open(int sample_rate, int channels, int bitrate) {
    ready_ = false;
    if (!impl_) impl_ = new Impl();
    if (sample_rate == 48000) impl_->sr_index = 3;
    else if (sample_rate == 44100) impl_->sr_index = 4;
    else if (sample_rate == 32000) impl_->sr_index = 5;
    else if (sample_rate == 24000) impl_->sr_index = 6;
    else return false;
    if (channels < 1 || channels > 2) return false;
    if (bitrate < 16 || bitrate > 512) return false;
    impl_->sample_rate = sample_rate;
    impl_->channels = channels;
    impl_->bitrate = bitrate;
    impl_->flushed = false;
    impl_->received = 0;
    impl_->InitTables();
    std::memset(impl_->history, 0, sizeof impl_->history);
    ready_ = true;
    return true;
}

bool AacLcEncoder::Encode(const float* const* channel_data, std::vector<uint8_t>& frame) {
    if (!ready_ || !impl_ || !channel_data || !channel_data[0]) return false;
    if (impl_->channels == 2 && !channel_data[1]) return false;
    return impl_->Encode(channel_data, frame);
}

bool AacLcEncoder::EncodeRaw(const float* const* channel_data, const uint8_t* ext_payload, size_t ext_bytes,
                             std::vector<uint8_t>& raw_frame) {
    if (!ready_ || !impl_ || !channel_data || !channel_data[0]) return false;
    if (impl_->channels == 2 && !channel_data[1]) return false;
    return impl_->Encode(channel_data, raw_frame, ext_payload, ext_bytes, true);
}

void AacLcEncoder::Flush(std::vector<std::vector<uint8_t>>& frames) {
    if (ready_ && impl_) impl_->Flush(frames);
}

bool AacLcEncoder::FlushRawFrame(int tail_index, const uint8_t* ext_payload, size_t ext_bytes,
                                 std::vector<uint8_t>& raw_frame) {
    if (!ready_ || !impl_) return false;
    return impl_->FlushFrame(tail_index, ext_payload, ext_bytes, true, raw_frame);
}

}  // namespace cordinal::encode
