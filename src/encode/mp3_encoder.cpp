// cordinal MP3 encoder: polyphase analysis, alias-reduced MDCT, iterative
// global-gain allocation and an own MPEG-1 Layer III frame writer.
#include "mp3_encoder.h"
#include "bitwriter.h"

#include "../audio_mpeg_tables.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <emmintrin.h>

namespace cordinal::encode {
namespace {

using nativeaudio::mpeg::HuffNode;
using nativeaudio::mpeg::huffman;
using nativeaudio::mpeg::linbits;
using nativeaudio::mpeg::synthesisWindow;

constexpr double kPi = 3.14159265358979323846;
constexpr int kSubbands = 32;
constexpr int kSlots = 18;
constexpr int kGranuleSamples = 576;

constexpr int kBitrates[15] = {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320};

constexpr float kAliasCs[8] = {0.8574929257f, 0.8817419973f, 0.9496286491f, 0.9833145925f,
                               0.9955178161f, 0.9991605582f, 0.9998991952f, 0.9999931551f};
constexpr float kAliasCa[8] = {-0.5144957554f, -0.4717319686f, -0.3133774542f, -0.1819131996f,
                               -0.0945741925f, -0.0409655829f, -0.0141985686f, -0.0036999747f};

struct HuffCode {
    uint32_t bits = 0;
    uint8_t length = 0;
};

void WalkTree(const HuffNode* tree, int node, uint32_t code, unsigned length, HuffCode* out) {
    if (node < 0) {
        const int symbol = -node - 1;
        if (symbol >= 0 && symbol < 256) out[symbol] = {code, (uint8_t)length};
        return;
    }
    WalkTree(tree, tree[node].child[0], code << 1, length + 1, out);
    WalkTree(tree, tree[node].child[1], (code << 1) | 1u, length + 1, out);
}

int TableForPeak(int peak) {
    if (peak <= 15) return 15;
    if (peak <= 30) return 24;
    return 31;
}

struct Complex {
    double r, i;
    Complex operator+(Complex b) const { return {r + b.r, i + b.i}; }
    Complex operator-(Complex b) const { return {r - b.r, i - b.i}; }
    Complex operator*(Complex b) const { return {r * b.r - i * b.i, r * b.i + i * b.r}; }
};

inline void Fft3(Complex a, Complex b, Complex c, Complex* out) {
    constexpr double h3 = 0.86602540378443864676;
    const Complex s = b + c, d = b - c;
    const Complex mid{a.r - 0.5 * s.r, a.i - 0.5 * s.i};
    out[0] = a + s;
    out[1] = {mid.r - h3 * d.i, mid.i + h3 * d.r};
    out[2] = {mid.r + h3 * d.i, mid.i - h3 * d.r};
}

}  // namespace

struct Mp3Encoder::Impl {
    int sample_rate = 0;
    int channels = 0;
    int bitrate = 0;
    int br_index = 0;
    int sr_index = 0;
    bool ready = false;

    double window[512]{};
    nativeaudio::mpeg::AnalysisDct3 dct3;
    double mdct_win[36]{};
    Complex mdct_pre[9]{}, mdct_post[9]{}, tw9[3]{};
    // Tables 24 and 31 share the same Huffman tree, with different escape widths.
    std::array<HuffCode, 256> codes[2]{};

    // Doubled 512-sample ring buffer so 8-tap polyphase window reads stay contiguous.
    double history[2][1024]{};
    int offset[2]{};
    double prev[2][kSubbands][kSlots]{};
    uint64_t pad_acc = 0;
    BitWriter out_bits;

    struct Plan {
        int gain = 255;
        int table = 15;
        int big_values = 0;
        int bits = 0;
    };
    Plan plans[2][2];
    int16_t quant[2][2][kGranuleSamples]{};

    void InitTables() {
        for (int i = 0; i < 512; ++i) window[i] = (double)synthesisWindow[i];
        dct3.Init();
        for (int i = 0; i < 36; ++i) mdct_win[i] = std::sin(kPi / 36.0 * (i + 0.5));
        auto phase = [](double a) -> Complex { return {std::cos(a), std::sin(a)}; };
        for (int j = 0; j < 9; ++j) {
            mdct_pre[j] = phase(2.0 * kPi * j / 36.0);
            const Complex p = phase(2.0 * kPi * (j + 0.25) / 36.0);
            mdct_post[j] = {p.r / 288.0, p.i / 288.0};
        }
        tw9[0] = phase(2.0 * kPi / 9.0);
        tw9[1] = phase(4.0 * kPi / 9.0);
        tw9[2] = phase(8.0 * kPi / 9.0);
        WalkTree(huffman[15], 0, 0, 0, codes[0].data());
        WalkTree(huffman[24], 0, 0, 0, codes[1].data());
    }

    void Analyze(const float* pcm, int ch, double out[36][kSubbands]) {
        double* hist = history[ch];
        int off = offset[ch];
        for (int ts = 0; ts < 36; ++ts) {
            off = (off - 32) & 511;
            for (int i = 0; i < 32; ++i) {
                const double v = (double)pcm[ts * 32 + i];
                const int idx = off + 31 - i;
                hist[idx] = hist[idx + 512] = v;
            }
            const double* h = hist + off;
            double z[64];
            for (int j = 0; j < 64; j += 2) {
                __m128d s0 = _mm_mul_pd(_mm_loadu_pd(h + j), _mm_loadu_pd(window + j));
                __m128d s1 = _mm_mul_pd(_mm_loadu_pd(h + j + 64), _mm_loadu_pd(window + j + 64));
                s0 = _mm_add_pd(s0, _mm_mul_pd(_mm_loadu_pd(h + j + 128), _mm_loadu_pd(window + j + 128)));
                s1 = _mm_add_pd(s1, _mm_mul_pd(_mm_loadu_pd(h + j + 192), _mm_loadu_pd(window + j + 192)));
                s0 = _mm_add_pd(s0, _mm_mul_pd(_mm_loadu_pd(h + j + 256), _mm_loadu_pd(window + j + 256)));
                s1 = _mm_add_pd(s1, _mm_mul_pd(_mm_loadu_pd(h + j + 320), _mm_loadu_pd(window + j + 320)));
                s0 = _mm_add_pd(s0, _mm_mul_pd(_mm_loadu_pd(h + j + 384), _mm_loadu_pd(window + j + 384)));
                s1 = _mm_add_pd(s1, _mm_mul_pd(_mm_loadu_pd(h + j + 448), _mm_loadu_pd(window + j + 448)));
                _mm_storeu_pd(z + j, _mm_add_pd(s0, s1));
            }
            dct3.Transform(z, out[ts]);
        }
        offset[ch] = off;
    }

    // Exact 36-point forward MDCT via 36->18 fold and 9-point (3x3) FFT DCT-IV.
    void Mdct(const double sub[36][kSubbands], int granule, int ch, double* out) {
        for (int sb = 0; sb < kSubbands; ++sb) {
            double x[36];
            for (int i = 0; i < 18; ++i) {
                const double v = sub[granule * 18 + i][sb];
                x[i] = prev[ch][sb][i] * mdct_win[i];
                x[18 + i] = ((sb & i & 1) ? -v : v) * mdct_win[18 + i];
                prev[ch][sb][i] = v;
            }
            double u[18];
            for (int m = 0; m < 9; ++m) {
                u[m] = -x[27 + m] - x[26 - m];
                u[9 + m] = x[m] - x[17 - m];
            }
            Complex w[9];
            for (int j = 0; j < 9; ++j)
                w[j] = Complex{u[2 * j], -u[17 - 2 * j]} * mdct_pre[j];
            Complex a[3][3];
            Fft3(w[0], w[3], w[6], a[0]);
            Fft3(w[1], w[4], w[7], a[1]);
            Fft3(w[2], w[5], w[8], a[2]);
            a[1][1] = a[1][1] * tw9[0]; a[1][2] = a[1][2] * tw9[1];
            a[2][1] = a[2][1] * tw9[1]; a[2][2] = a[2][2] * tw9[2];
            Complex dft[9];
            for (int k = 0; k < 3; ++k) {
                Complex col[3];
                Fft3(a[0][k], a[1][k], a[2][k], col);
                dft[k] = col[0]; dft[k + 3] = col[1]; dft[k + 6] = col[2];
            }
            double* dst = out + sb * 18;
            for (int j = 0; j < 9; ++j) {
                const Complex v = dft[j] * mdct_post[j];
                dst[2 * j] = v.r;
                dst[17 - 2 * j] = v.i;
            }
        }
        for (int sb = 0; sb < 31; ++sb) {
            for (int i = 0; i < 8; ++i) {
                const int lo = sb * 18 + 17 - i, hi = (sb + 1) * 18 + i;
                const double a = out[lo], b = out[hi];
                out[lo] = a * kAliasCs[i] + b * kAliasCa[i];
                out[hi] = b * kAliasCs[i] - a * kAliasCa[i];
            }
        }
    }

    int CodedLines() const {
        const int per_channel = bitrate / std::max(1, channels);
        double hz;
        if (per_channel <= 64) hz = 11000.0;
        else if (per_channel <= 96) hz = 14000.0;
        else if (per_channel <= 128) hz = 16000.0;
        else if (per_channel <= 192) hz = 18500.0;
        else hz = 20000.0;
        return std::min(kGranuleSamples, (int)(hz * 1152.0 / sample_rate));
    }

    // Precompute signed |spec|^(3/4) once per granule so binary search only multiplies by scale^(3/4).
    int QuantizePre(const double* spec34, int count, int gain, int16_t* q) const {
        const __m128d scale34 = _mm_set1_pd(std::exp2((210 - gain) * 0.1875));
        const __m128d sign = _mm_set1_pd(-0.0);
        const __m128d cap = _mm_set1_pd(8206.0);
        __m128i peak = _mm_setzero_si128();
        for (int i = 0; i < count; i += 2) {
            const __m128d pair = _mm_loadu_pd(spec34 + i);
            const __m128d mag = _mm_min_pd(_mm_mul_pd(_mm_andnot_pd(sign, pair), scale34), cap);
            const __m128i integers = _mm_cvttpd_epi32(_mm_or_pd(mag, _mm_and_pd(sign, pair)));
            const __m128i packed = _mm_packs_epi32(integers, integers);
            peak = _mm_max_epi16(peak, _mm_max_epi16(packed, _mm_sub_epi16(_mm_setzero_si128(), packed)));
            const int two = _mm_cvtsi128_si32(packed);
            std::memcpy(q + i, &two, sizeof(two));
        }
        return std::max(_mm_extract_epi16(peak, 0), _mm_extract_epi16(peak, 1));
    }

    int CountBits(const int16_t* q, int count, int table, int& big_values) const {
        int last = count - 1;
        while (last >= 0 && q[last] == 0) --last;
        big_values = last < 0 ? 0 : (last + 2) / 2;
        const auto* book = codes[table != 15].data();
        const int esc = (int)linbits[table];
        int bits = 0;
        for (int i = 0; i < big_values; ++i) {
            const int x = q[i * 2], y = q[i * 2 + 1];
            const int ax = std::abs(x), ay = std::abs(y);
            const int sx = ax < 15 ? ax : 15, sy = ay < 15 ? ay : 15;
            bits += book[(sx << 4) | sy].length;
            if (sx == 15) bits += esc;
            bits += x != 0;
            if (sy == 15) bits += esc;
            bits += y != 0;
            if (bits > 4095) return bits;
        }
        return bits;
    }

    Plan ChoosePlan(const double* spec, int count, int budget, int16_t* q) {
        // Binary search for the finest (lowest) global gain whose Huffman
        // payload still fits. A gain of 255 zeroes the granule, so a fit always
        // exists unless the caller's budget is smaller than a single code.
        Plan best;
        double spec34[kGranuleSamples];
        const __m128d sign = _mm_set1_pd(-0.0);
        __m128d peakVec = _mm_setzero_pd();
        for (int i = 0; i < count; i += 2) {
            const __m128d pair = _mm_loadu_pd(spec + i);
            const __m128d mag = _mm_andnot_pd(sign, pair);
            peakVec = _mm_max_pd(peakVec, mag);
            const __m128d p34 = _mm_sqrt_pd(_mm_mul_pd(mag, _mm_sqrt_pd(mag)));
            _mm_storeu_pd(spec34 + i, _mm_or_pd(p34, _mm_and_pd(sign, pair)));
        }
        double peakPair[2];
        _mm_storeu_pd(peakPair, peakVec);
        const double peak = std::max(peakPair[0], peakPair[1]);
        int lo = 0;
        if (peak > 0.0) {
            const double limit = std::pow(8206.0, 4.0 / 3.0);
            lo = std::clamp((int)std::ceil(210.0 - 4.0 * std::log2(limit / peak)), 0, 255);
        }
        int hi = 255;
        int16_t trial[kGranuleSamples];
        while (lo <= hi) {
            const int mid = (lo + hi) / 2;
            const int quantizedPeak = QuantizePre(spec34, count, mid, trial);
            Plan candidate;
            candidate.gain = mid;
            candidate.table = TableForPeak(quantizedPeak);
            candidate.bits = CountBits(trial, count, candidate.table, candidate.big_values);
            if (candidate.bits <= budget) {
                best = candidate;
                std::copy_n(trial, 2 * best.big_values, q);
                hi = mid - 1;
            } else {
                lo = mid + 1;
            }
        }
        if (lo > 255) {
            QuantizePre(spec34, count, best.gain, q);
            best.bits = CountBits(q, count, best.table, best.big_values);
        }
        return best;
    }

    void WriteHuffman(BitWriter& bits, const int16_t* q, int table, int big_values) const {
        for (int i = 0; i < big_values; ++i) {
            const int x = q[i * 2], y = q[i * 2 + 1];
            const int sx = std::min(15, std::abs(x)), sy = std::min(15, std::abs(y));
            const auto& code = codes[table != 15][(sx << 4) | sy];
            bits.Put(code.bits, code.length);
            if (sx == 15 && linbits[table]) bits.Put((uint32_t)(std::abs(x) - 15), linbits[table]);
            if (x) bits.Put(x < 0 ? 1u : 0u, 1);
            if (sy == 15 && linbits[table]) bits.Put((uint32_t)(std::abs(y) - 15), linbits[table]);
            if (y) bits.Put(y < 0 ? 1u : 0u, 1);
        }
    }

    bool EncodeFrame(const float* const* pcm, std::vector<uint8_t>& frame) {
        // CBR frame size, with the standard fractional padding accumulator.
        const int base = 144000 * bitrate / sample_rate;
        pad_acc += (uint64_t)(144000 * bitrate % sample_rate);
        int padding = 0;
        if (pad_acc >= (uint64_t)sample_rate) {
            padding = 1;
            pad_acc -= (uint64_t)sample_rate;
        }
        const int frame_bytes = base + padding;

        double sub[2][36][kSubbands];
        for (int ch = 0; ch < channels; ++ch) Analyze(pcm[ch], ch, sub[ch]);

        const int side_bytes = channels == 1 ? 17 : 32;
        const int main_bytes = frame_bytes - 4 - side_bytes;
        if (main_bytes <= 2) return false;
        // Leave two bytes of slack so that rounding each fit up to a byte can
        // never spill into the ancillary area.
        const int main_bits = (main_bytes - 2) * 8;
        const int per_granule = std::min(4095, main_bits / (2 * channels));

        const int lines = CodedLines();
        for (int gr = 0; gr < 2; ++gr) {
            for (int ch = 0; ch < channels; ++ch) {
                double spec[kGranuleSamples];
                Mdct(sub[ch], gr, ch, spec);
                // Quantization and Huffman coding both work in pairs.
                if (lines & 1) spec[lines] = 0;
                plans[gr][ch] = ChoosePlan(spec, lines + (lines & 1), per_granule, quant[gr][ch]);
            }
        }

        out_bits.Clear();
        out_bits.Reserve((size_t)frame_bytes);
        out_bits.Put(0x7FF, 11);       // sync
        out_bits.Put(3, 2);            // MPEG-1
        out_bits.Put(1, 2);            // Layer III
        out_bits.Put(1, 1);            // no CRC
        out_bits.Put((uint32_t)br_index, 4);
        out_bits.Put((uint32_t)sr_index, 2);
        out_bits.Put((uint32_t)padding, 1);
        out_bits.Put(0, 1);            // private
        out_bits.Put(channels == 1 ? 3u : 0u, 2);  // mono / stereo
        out_bits.Put(0, 2);            // mode extension
        out_bits.Put(0, 1);            // copyright
        out_bits.Put(1, 1);            // original
        out_bits.Put(0, 2);            // emphasis

        out_bits.Put(0, 9);              // main_data_begin: no reservoir
        out_bits.Put(0, channels == 1 ? 5 : 3);
        out_bits.Put(0, 4 * channels);   // four scalefactor reuse flags per channel
        for (int gr = 0; gr < 2; ++gr) {
            for (int ch = 0; ch < channels; ++ch) {
                const Plan& p = plans[gr][ch];
                out_bits.Put((uint32_t)p.bits, 12);
                out_bits.Put((uint32_t)p.big_values, 9);
                out_bits.Put((uint32_t)p.gain, 8);
                out_bits.Put(0, 4);      // scalefac_compress: all scalefactors zero
                out_bits.Put(0, 1);      // window_switching_flag: long blocks
                out_bits.Put((uint32_t)p.table, 5);
                out_bits.Put((uint32_t)p.table, 5);
                out_bits.Put((uint32_t)p.table, 5);
                out_bits.Put(0, 4);      // region0_count
                out_bits.Put(0, 3);      // region1_count
                out_bits.Put(0, 1);      // preflag
                out_bits.Put(0, 1);      // scalefac_scale
                out_bits.Put(0, 1);      // count1table_select
            }
        }
        if (out_bits.Bits() != (size_t)(4 + side_bytes) * 8) return false;
        for (int gr = 0; gr < 2; ++gr)
            for (int ch = 0; ch < channels; ++ch)
                WriteHuffman(out_bits, quant[gr][ch], plans[gr][ch].table, plans[gr][ch].big_values);
        if (out_bits.Bits() > (size_t)frame_bytes * 8) return false;
        const auto& bytes = out_bits.BytesVector();
        frame.assign(bytes.begin(), bytes.end());
        frame.resize(frame_bytes, 0);
        return true;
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
    if (channels == 1 && bitrate > 160) return false;
    impl_->sample_rate = sample_rate;
    impl_->channels = channels;
    impl_->bitrate = bitrate;
    impl_->br_index = br_index;
    impl_->ready = true;
    impl_->InitTables();
    impl_->pad_acc = 0;
    std::memset(impl_->history, 0, sizeof impl_->history);
    std::memset(impl_->prev, 0, sizeof impl_->prev);
    impl_->offset[0] = impl_->offset[1] = 0;
    ready_ = true;
    return true;
}

bool Mp3Encoder::Encode(const float* const* channel_data, std::vector<uint8_t>& frame) {
    if (!ready_ || !impl_ || !channel_data || !channel_data[0]) return false;
    return impl_->EncodeFrame(channel_data, frame);
}

}  // namespace cordinal::encode
