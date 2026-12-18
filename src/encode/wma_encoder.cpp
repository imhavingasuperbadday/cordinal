// Native WMA Standard v2 (0x0161) encoder at 48 kHz stereo, VLC exponents, fixed 2048 blocks.
#include "wma_encoder.h"
#include "bitwriter.h"
#include "../audio_aac_tables.h"
#include "../audio_kernels.h"
#include "../audio_mdct.h"
#include "../audio_wma_tables.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <emmintrin.h>
#include <span>

namespace cordinal::encode {
namespace {

using namespace nativeaudio;

constexpr double kPi = 3.14159265358979323846;
constexpr unsigned kN = 2048;
constexpr unsigned kEndBin = kN - kN * 9 / 100;  // 1864 (matches WmaDecoder::Open)
constexpr unsigned kFrameBits = 11;

struct HuffCode {
    uint32_t bits = 0;
    uint8_t len = 0;
};

struct RunLevelBook {
    HuffCode esc{};
    HuffCode eob{};
    // Flat direct-index table: level in [1..max_level], run in [0..level_count[level]-1]
    // maps directly to entries[level_offset[level] + run] in O(1) with no hash map.
    std::vector<HuffCode> entries;
    std::vector<uint16_t> level_offset;
    std::vector<uint16_t> level_count;
    unsigned max_level = 0;

    void Init(std::span<const uint16_t> codes, std::span<const uint16_t> counts) {
        entries.assign(codes.size(), {});
        uint32_t pos = 0;
        for (uint16_t leaf : codes) {
            const unsigned n = leaf & 31u;
            const unsigned sym = leaf >> 5;
            const uint32_t code = n ? (pos >> (32 - n)) : 0;
            pos += n ? (1u << (32 - n)) : 0;
            if (sym < entries.size() && n) entries[sym] = {code, (uint8_t)n};
        }
        esc = entries[0];
        eob = entries[1];
        max_level = (unsigned)counts.size();
        level_offset.assign(max_level + 1, 0);
        level_count.assign(max_level + 1, 0);
        size_t at = 2;
        for (unsigned l = 0; l < counts.size(); ++l) {
            level_offset[l + 1] = (uint16_t)at;
            const size_t avail = at < entries.size() ? std::min<size_t>(counts[l], entries.size() - at) : 0;
            level_count[l + 1] = (uint16_t)avail;
            at += counts[l];
        }
    }

    __forceinline const HuffCode* Find(unsigned level, unsigned run) const {
        if (level == 0 || level > max_level || run >= level_count[level]) return nullptr;
        const HuffCode& hc = entries[level_offset[level] + run];
        return hc.len ? &hc : nullptr;
    }
};

struct WmaEncTables {
    std::array<HuffCode, 121> exp_book{};
    RunLevelBook book4;
    RunLevelBook book5;
    std::array<float, 156> exp_powers{};
    std::vector<unsigned> bands;
    std::array<float, kN> window{};

    WmaEncTables() {
        // Exponent VLC book (aacdata::codes0, symbols 0..120 -> delta = sym - 60).
        uint32_t pos = 0;
        for (uint16_t leaf : aacdata::codes0) {
            const unsigned n = leaf & 31u;
            const unsigned sym = leaf >> 5;
            const uint32_t code = n ? (pos >> (32 - n)) : 0;
            pos += n ? (1u << (32 - n)) : 0;
            if (sym < exp_book.size() && n) exp_book[sym] = {code, (uint8_t)n};
        }
        book4.Init(wmadata::coefficients4, wmadata::levels4);
        book5.Init(wmadata::coefficients5, wmadata::levels5);
        for (unsigned i = 0; i < exp_powers.size(); ++i)
            exp_powers[i] = (float)std::pow(10.0, ((int)i - 60) / 16.0);

        // Critical-band widths for WMA v2 at 48 kHz, n = 2048 (matches WmaDecoder::Open).
        static constexpr unsigned kCritical[] = {
            100, 200, 300, 400, 510, 630, 770, 920, 1080, 1270, 1480, 1720, 2000,
            2320, 2700, 3150, 3700, 4400, 5300, 6400, 7700, 9500, 12000, 15500, 24500};
        unsigned prev = 0;
        for (unsigned freq : kCritical) {
            unsigned p = ((kN * 2 * freq + 48000u * 2) / (48000u * 4)) * 4;
            p = std::min(p, kN);
            if (p > prev) bands.push_back(p - prev);
            prev = p;
            if (p == kN) break;
        }
        for (unsigned i = 0; i < kN; ++i)
            window[i] = (float)std::sin(kPi * (i + 0.5) / (2.0 * kN));
    }
};

const WmaEncTables& Tables() {
    static const WmaEncTables* const t = new WmaEncTables();
    return *t;
}

unsigned EscapeBitsForGain(unsigned gain) {
    return gain < 15 ? 13u : gain < 32 ? 12u : gain < 40 ? 11u : gain < 45 ? 10u : 9u;
}

}  // namespace

struct WmaEncoder::Impl {
    uint16_t block_align = 683;
    uint32_t avg_bytes_per_sec = 16008;
    Mdct mdct;
    BitWriter bw;
    float prev_pcm[2][kN]{};
    bool flushed = false;
    uint64_t frames_in = 0;

    // Exact forward MDCT matching WmaDecoder::Overlap with unity gain (fused SSE2 window+fold).
    void ForwardMdct(const float* prev, const float* cur, float out[kN]) {
        const auto& tbl = Tables();
        const float* win = tbl.window.data();
        alignas(16) float z[kN];
        constexpr unsigned kQ = kN / 2;
        const __m128 negZero = _mm_set1_ps(-0.0f);
        for (unsigned i = 0; i < kQ; i += 4) {
            const unsigned revQ = kQ - 4 - i;
            const __m128 wRevQ = _mm_loadu_ps(win + revQ);
            const __m128 wRevQr = _mm_shuffle_ps(wRevQ, wRevQ, _MM_SHUFFLE(0, 1, 2, 3));
            const __m128 cRevQ = _mm_loadu_ps(cur + revQ);
            const __m128 cRevQr = _mm_shuffle_ps(cRevQ, cRevQ, _MM_SHUFFLE(0, 1, 2, 3));
            const __m128 a = _mm_mul_ps(_mm_loadu_ps(cur + kQ + i), wRevQr);
            const __m128 b = _mm_mul_ps(cRevQr, _mm_loadu_ps(win + kQ + i));
            _mm_store_ps(z + i, _mm_xor_ps(_mm_add_ps(a, b), negZero));

            const unsigned revN = kN - 4 - i;
            const __m128 pLo = _mm_mul_ps(_mm_loadu_ps(prev + i), _mm_loadu_ps(win + i));
            const __m128 pHi = _mm_mul_ps(_mm_loadu_ps(prev + revN), _mm_loadu_ps(win + revN));
            const __m128 pHir = _mm_shuffle_ps(pHi, pHi, _MM_SHUFFLE(0, 1, 2, 3));
            _mm_store_ps(z + kQ + i, _mm_sub_ps(pLo, pHir));
        }
        mdct.Dct(z, out);
        const __m128 vScale = _mm_set1_ps(1.0f / (float)kQ);
        for (unsigned i = 0; i < kN; i += 4)
            _mm_storeu_ps(out + i, _mm_mul_ps(_mm_loadu_ps(out + i), vScale));
    }

    // Build smooth perceptual VLC exponents per critical band for one channel.
    void ComputeExponents(const float spec[kN], int exp_idx[32], float bin_env[kN],
                          float& max_env, unsigned& exp_bits) const {
        const auto& tbl = Tables();
        const size_t nb = tbl.bands.size();
        unsigned at = 0;
        double peak_rms = 0.0;
        double band_rms[32]{};
        for (size_t b = 0; b < nb; ++b) {
            exp_idx[b] = 36;
            const unsigned w = tbl.bands[b];
            double e = 0.0;
            for (unsigned i = 0; i < w; ++i) {
                const double v = spec[at + i];
                e += v * v;
            }
            band_rms[b] = std::sqrt(e / std::max(1u, w));
            peak_rms = std::max(peak_rms, band_rms[b]);
            at += w;
        }
        // Perceptual envelope shaping: mild power-law exponent tracking (~0.45) balances
        // precision across quiet and loud bands while keeping exponent VLC cost small.
        if (peak_rms > 1e-8) {
            const double inv_peak = 1.0 / peak_rms;
            for (size_t b = 0; b < nb; ++b) {
                const double rel = std::max(band_rms[b] * inv_peak, 1e-4);
                const int e = 36 + (int)std::lround(16.0 * 0.45 * std::log10(rel));
                exp_idx[b] = std::clamp(e, 4, 68);
            }
        }
        // Smooth big adjacent jumps to stay compact in codes0.
        int prev = 36;
        exp_bits = 0;
        max_env = 0.0f;
        at = 0;
        for (size_t b = 0; b < nb; ++b) {
            const int d = std::clamp(exp_idx[b] - prev, -60, 60);
            exp_idx[b] = prev + d;
            exp_bits += tbl.exp_book[(size_t)(d + 60)].len;
            prev = exp_idx[b];
            const float val = tbl.exp_powers[(size_t)(exp_idx[b] + 60)];
            max_env = std::max(max_env, val);
            for (unsigned i = 0; i < tbl.bands[b]; ++i) bin_env[at + i] = val;
            at += tbl.bands[b];
        }
    }

    // Quantize pre-normalized spectrum (spec[i] / bin_env[i]) for `gain` and count run/level Huffman bits.
    unsigned QuantizeAndCount(const float norm_spec[kEndBin], float peak_norm, float max_env,
                              unsigned gain, const RunLevelBook& book, int32_t q_out[kEndBin]) const {
        const unsigned esc_bits = EscapeBitsForGain(gain);
        const int32_t max_q = (1 << esc_bits) - 1;
        // WmaDecoder: norm = -(2.0 / 2048.0) / 32768.0, scale = 10^(gain/20) * norm / max_env
        constexpr double kNorm = -(2.0 / (double)kN) / 32768.0;
        const float inv_scale = (float)((double)max_env / (std::pow(10.0, (double)gain / 20.0) * kNorm));
        if (peak_norm * std::fabs(inv_scale) > (float)max_q + 0.5f) return 0xFFFFFFFFu;
        const unsigned esc_total = book.esc.len + esc_bits + kFrameBits + 1;

        const __m128 vInv = _mm_set1_ps(inv_scale);
        const __m128i vZero = _mm_setzero_si128();
        unsigned bits = 0;
        unsigned run = 0;
        for (unsigned i = 0; i < kEndBin; i += 4) {
            const __m128i qi = _mm_cvtps_epi32(_mm_mul_ps(_mm_load_ps(norm_spec + i), vInv));
            _mm_storeu_si128(reinterpret_cast<__m128i*>(q_out + i), qi);
            if (_mm_movemask_epi8(_mm_cmpeq_epi32(qi, vZero)) == 0xFFFF) {
                run += 4;
                continue;
            }
            for (unsigned lane = 0; lane < 4; ++lane) {
                const int32_t q = q_out[i + lane];
                if (q == 0) {
                    ++run;
                } else {
                    const uint32_t mag = q < 0 ? (0u - (uint32_t)q) : (uint32_t)q;
                    if (mag > (uint32_t)max_q) return 0xFFFFFFFFu;
                    const HuffCode* hc = book.Find(mag, run);
                    bits += hc ? (hc->len + 1u) : esc_total;
                    run = 0;
                }
            }
        }
        bits += book.eob.len;
        return bits;
    }

    void WriteChannelLevels(BitWriter& out, const int32_t q[kEndBin], unsigned gain, const RunLevelBook& book) const {
        const unsigned esc_bits = EscapeBitsForGain(gain);
        unsigned run = 0;
        for (unsigned i = 0; i < kEndBin; ++i) {
            if (q[i] == 0) {
                ++run;
                continue;
            }
            const unsigned mag = (unsigned)std::abs(q[i]);
            const uint32_t sign_bit = q[i] > 0 ? 1u : 0u;  // WMA: 1 = positive, 0 = negative!
            if (const HuffCode* hc = book.Find(mag, run)) {
                out.Put(hc->bits, hc->len);
            } else {
                out.Put(book.esc.bits, book.esc.len);
                out.Put(mag, esc_bits);
                out.Put(run, kFrameBits);
            }
            out.Put(sign_bit, 1);
            run = 0;
        }
        out.Put(book.eob.bits, book.eob.len);
    }

    bool EncodeSpectrum(const float spec_lr[2][kN], std::vector<uint8_t>& out_frame) {
        const auto& tbl = Tables();
        const unsigned budget_bits = (unsigned)block_align * 8;

        // Decide mid/side vs independent stereo by comparing spectral L0.5 energy (SSE2).
        float spec_ms[2][kN];
        const __m128 vHalf = _mm_set1_ps(0.5f);
        const __m128 vAbs = _mm_castsi128_ps(_mm_set1_epi32(0x7FFFFFFF));
        __m128 vElr = _mm_setzero_ps(), vEms = _mm_setzero_ps();
        for (unsigned i = 0; i < kEndBin; i += 4) {
            const __m128 l = _mm_loadu_ps(spec_lr[0] + i);
            const __m128 r = _mm_loadu_ps(spec_lr[1] + i);
            const __m128 m = _mm_mul_ps(_mm_add_ps(l, r), vHalf);
            const __m128 s = _mm_mul_ps(_mm_sub_ps(l, r), vHalf);
            _mm_storeu_ps(spec_ms[0] + i, m);
            _mm_storeu_ps(spec_ms[1] + i, s);
            vElr = _mm_add_ps(vElr, _mm_add_ps(_mm_sqrt_ps(_mm_and_ps(l, vAbs)), _mm_sqrt_ps(_mm_and_ps(r, vAbs))));
            vEms = _mm_add_ps(vEms, _mm_add_ps(_mm_sqrt_ps(_mm_and_ps(m, vAbs)), _mm_sqrt_ps(_mm_and_ps(s, vAbs))));
        }
        auto hsum4 = [](__m128 v) -> float {
            v = _mm_add_ps(v, _mm_movehl_ps(v, v));
            return _mm_cvtss_f32(_mm_add_ss(v, _mm_shuffle_ps(v, v, 1)));
        };
        const bool mid_side = hsum4(vEms) < hsum4(vElr) * 0.98f;
        const float (*spec)[kN] = mid_side ? spec_ms : spec_lr;

        // Check whether each channel has any meaningful energy.
        bool coded[2]{};
        for (int ch = 0; ch < 2; ++ch) {
            __m128 vPk = _mm_setzero_ps();
            for (unsigned i = 0; i < kEndBin; i += 4)
                vPk = _mm_max_ps(vPk, _mm_and_ps(_mm_loadu_ps(spec[ch] + i), vAbs));
            vPk = _mm_max_ps(vPk, _mm_movehl_ps(vPk, vPk));
            vPk = _mm_max_ss(vPk, _mm_shuffle_ps(vPk, vPk, 1));
            coded[ch] = _mm_cvtss_f32(vPk) > 1e-7f;
        }

        bw.Clear();
        bw.Reserve(block_align + 16);
        bw.Put(mid_side ? 1u : 0u, 1);
        bw.Put(coded[0] ? 1u : 0u, 1);
        bw.Put(coded[1] ? 1u : 0u, 1);

        if (coded[0] || coded[1]) {
            int exp_idx[2][32]{};
            float bin_env[2][kN]{};
            alignas(16) float norm_spec[2][kEndBin]{};
            float peak_norm[2]{};
            float max_env[2]{1.0f, 1.0f};
            unsigned exp_bits[2]{};
            for (int ch = 0; ch < 2; ++ch) {
                if (!coded[ch]) continue;
                ComputeExponents(spec[ch], exp_idx[ch], bin_env[ch], max_env[ch], exp_bits[ch]);
                __m128 vPk = _mm_setzero_ps();
                for (unsigned i = 0; i < kEndBin; i += 4) {
                    const __m128 q = _mm_div_ps(_mm_loadu_ps(spec[ch] + i), _mm_loadu_ps(bin_env[ch] + i));
                    _mm_store_ps(norm_spec[ch] + i, q);
                    vPk = _mm_max_ps(vPk, _mm_and_ps(q, vAbs));
                }
                vPk = _mm_max_ps(vPk, _mm_movehl_ps(vPk, vPk));
                vPk = _mm_max_ss(vPk, _mm_shuffle_ps(vPk, vPk, 1));
                peak_norm[ch] = _mm_cvtss_f32(vPk);
            }

            const RunLevelBook& book0 = tbl.book4;
            const RunLevelBook& book1 = mid_side ? tbl.book5 : tbl.book4;

            int32_t q_tmp[2][kEndBin]{};
            auto evalGain = [&](unsigned gain) -> unsigned {
                unsigned g_bits = 7 * (1 + (gain - 1) / 127);
                unsigned total = 3 + g_bits;
                if (coded[0]) {
                    const unsigned c0 = QuantizeAndCount(norm_spec[0], peak_norm[0], max_env[0], gain, book0, q_tmp[0]);
                    if (c0 == 0xFFFFFFFFu) return 0xFFFFFFFFu;
                    total += exp_bits[0] + c0;
                }
                if (coded[1]) {
                    const unsigned c1 = QuantizeAndCount(norm_spec[1], peak_norm[1], max_env[1], gain, book1, q_tmp[1]);
                    if (c1 == 0xFFFFFFFFu) return 0xFFFFFFFFu;
                    total += exp_bits[1] + c1;
                }
                return total;
            };

            // Binary search smallest valid gain in [1..300] that fits inside budget_bits.
            unsigned lo = 1, hi = 300, best_gain = 300;
            while (lo <= hi) {
                const unsigned mid = (lo + hi) / 2;
                if (evalGain(mid) <= budget_bits) {
                    best_gain = mid;
                    if (mid == 1) break;
                    hi = mid - 1;
                } else {
                    lo = mid + 1;
                }
            }
            if (evalGain(best_gain) > budget_bits) return false;

            // Emit gain (7-bit chunks of 127, value = gain - 1).
            unsigned rem = best_gain - 1;
            while (rem >= 127) {
                bw.Put(127, 7);
                rem -= 127;
            }
            bw.Put(rem, 7);

            // Emit VLC exponents for coded channels (current_ == 0 -> no fresh bit).
            const size_t nb = tbl.bands.size();
            for (int ch = 0; ch < 2; ++ch) {
                if (!coded[ch]) continue;
                int prev = 36;
                for (size_t b = 0; b < nb; ++b) {
                    const int d = std::clamp(exp_idx[ch][b] - prev, -60, 60);
                    const HuffCode hc = tbl.exp_book[(size_t)(d + 60)];
                    bw.Put(hc.bits, hc.len);
                    prev += d;
                }
            }

            // Emit quantized run/level spectra.
            if (coded[0]) WriteChannelLevels(bw, q_tmp[0], best_gain, book0);
            if (coded[1]) WriteChannelLevels(bw, q_tmp[1], best_gain, book1);
        }

        bw.Align();
        const auto& raw = bw.BytesVector();
        if (raw.size() > block_align) return false;
        out_frame.assign(block_align, 0);
        std::memcpy(out_frame.data(), raw.data(), raw.size());
        return true;
    }

    bool EncodeBlock(const float* interleaved_2048, std::vector<uint8_t>& frame) {
        float cur[2][kN];
        for (unsigned i = 0; i < kN; ++i) {
            const float l = interleaved_2048[i * 2], r = interleaved_2048[i * 2 + 1];
            cur[0][i] = Finite(l) ? std::clamp(l, -1.0f, 1.0f) : 0.0f;
            cur[1][i] = Finite(r) ? std::clamp(r, -1.0f, 1.0f) : 0.0f;
        }
        float spec[2][kN];
        for (int ch = 0; ch < 2; ++ch) {
            ForwardMdct(prev_pcm[ch], cur[ch], spec[ch]);
            std::memcpy(prev_pcm[ch], cur[ch], sizeof(prev_pcm[ch]));
        }
        ++frames_in;
        return EncodeSpectrum(spec, frame);
    }
};

WmaEncoder::WmaEncoder() : impl_(new Impl()) {}
WmaEncoder::~WmaEncoder() { delete impl_; }

bool WmaEncoder::Open(int bitrate_kbps) {
    ready_ = false;
    if (!impl_) impl_ = new Impl();
    if (bitrate_kbps < 96 || bitrate_kbps > 320) return false;
    // Exact block_align for fixed 2048-sample frames at 48 kHz (no bit reservoir):
    // avg_bytes_per_sec = round(block_align * 48000 / 2048), keeping bitrate >= 96 kbps -> book 4/5, no noise coding.
    const uint32_t align = (uint32_t)std::lround((double)bitrate_kbps * 1000.0 * kFrameSamples / (8.0 * kSampleRate));
    if (align < 256 || align > 8192) return false;
    impl_->block_align = (uint16_t)align;
    impl_->avg_bytes_per_sec = (uint32_t)std::lround((double)align * kSampleRate / (double)kFrameSamples);
    impl_->mdct.Init(2 * kN);
    std::memset(impl_->prev_pcm, 0, sizeof(impl_->prev_pcm));
    impl_->flushed = false;
    impl_->frames_in = 0;
    (void)Tables();
    ready_ = true;
    return true;
}

uint16_t WmaEncoder::BlockAlign() const { return ready_ && impl_ ? impl_->block_align : 0; }
uint32_t WmaEncoder::AvgBytesPerSec() const { return ready_ && impl_ ? impl_->avg_bytes_per_sec : 0; }

bool WmaEncoder::EncodePriming(std::vector<uint8_t>& frame) {
    if (!ready_ || !impl_) return false;
    float zero[2][kN]{};
    return impl_->EncodeSpectrum(zero, frame);
}

bool WmaEncoder::Encode(const float* interleaved_2048, std::vector<uint8_t>& frame) {
    if (!ready_ || !impl_ || !interleaved_2048) return false;
    return impl_->EncodeBlock(interleaved_2048, frame);
}

bool WmaEncoder::Flush(std::vector<uint8_t>& frame) {
    if (!ready_ || !impl_ || impl_->flushed) return false;
    impl_->flushed = true;
    if (!impl_->frames_in) {
        frame.clear();
        return true;
    }
    std::vector<float> zero(kFrameSamples * 2, 0.0f);
    return impl_->EncodeBlock(zero.data(), frame);
}

}  // namespace cordinal::encode
