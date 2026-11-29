// Native WMA Standard v2 (0x0161) encoder at 48 kHz stereo, VLC exponents, fixed 2048 blocks.
#include "wma_encoder.h"
#include "bitwriter.h"
#include "../audio_aac_tables.h"
#include "../audio_mdct.h"
#include "../audio_wma_tables.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <span>
#include <unordered_map>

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
    // Map (level << 12) | run -> HuffCode (level >= 1, run >= 0)
    std::unordered_map<uint32_t, HuffCode> map;
    unsigned max_level = 0;

    void Init(std::span<const uint16_t> codes, std::span<const uint16_t> counts) {
        std::vector<HuffCode> by_sym(codes.size());
        uint32_t pos = 0;
        for (uint16_t leaf : codes) {
            const unsigned n = leaf & 31u;
            const unsigned sym = leaf >> 5;
            const uint32_t code = n ? (pos >> (32 - n)) : 0;
            pos += n ? (1u << (32 - n)) : 0;
            if (sym < by_sym.size() && n) by_sym[sym] = {code, (uint8_t)n};
        }
        esc = by_sym[0];
        eob = by_sym[1];
        map.clear();
        map.reserve(codes.size() * 2);
        size_t at = 2;
        max_level = (unsigned)counts.size();
        for (unsigned l = 0; l < counts.size(); ++l) {
            for (unsigned r = 0; r < counts[l]; ++r) {
                if (at < by_sym.size() && by_sym[at].len)
                    map[((l + 1) << 12) | r] = by_sym[at];
                ++at;
            }
        }
    }

    const HuffCode* Find(unsigned level, unsigned run) const {
        if (level == 0 || level > max_level || run >= 4096) return nullptr;
        auto it = map.find((level << 12) | run);
        return it != map.end() ? &it->second : nullptr;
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
    float prev_pcm[2][kN]{};
    bool flushed = false;
    uint64_t frames_in = 0;

    // Exact forward MDCT matching WmaDecoder::Overlap with unity gain.
    void ForwardMdct(const float* prev, const float* cur, float out[kN]) {
        const auto& tbl = Tables();
        float x[2 * kN];
        for (unsigned i = 0; i < kN; ++i) {
            x[i] = prev[i] * tbl.window[i];
            x[kN + i] = cur[i] * tbl.window[kN - 1 - i];
        }
        float z[kN];
        constexpr unsigned kQ = kN / 2;
        for (unsigned i = 0; i < kQ; ++i) {
            z[i] = -x[3 * kQ + i] - x[3 * kQ - 1 - i];
            z[kQ + i] = x[i] - x[2 * kQ - 1 - i];
        }
        mdct.Dct(z, out);
        constexpr float kScale = 1.0f / (float)kQ;
        for (unsigned i = 0; i < kN; ++i) out[i] *= kScale;
    }

    // Build smooth perceptual VLC exponents per critical band for one channel.
    void ComputeExponents(const float spec[kN], std::vector<int>& exp_idx, float bin_env[kN],
                          float& max_env, unsigned& exp_bits) const {
        const auto& tbl = Tables();
        const size_t nb = tbl.bands.size();
        exp_idx.assign(nb, 36);
        unsigned at = 0;
        double peak_rms = 0.0;
        std::vector<double> band_rms(nb, 0.0);
        for (size_t b = 0; b < nb; ++b) {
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
            for (size_t b = 0; b < nb; ++b) {
                const double rel = std::max(band_rms[b] / peak_rms, 1e-4);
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

    // Quantize channel spectrum for `gain` and count run/level Huffman bits (returning UINT32_MAX on overflow).
    unsigned QuantizeAndCount(const float spec[kN], const float bin_env[kN], float max_env,
                              unsigned gain, const RunLevelBook& book, int32_t q_out[kEndBin]) const {
        const unsigned esc_bits = EscapeBitsForGain(gain);
        const int32_t max_q = (1 << esc_bits) - 1;
        // WmaDecoder: norm = -(2.0 / 2048.0) / 32768.0, scale = 10^(gain/20) * norm / max_env
        constexpr double kNorm = -(2.0 / (double)kN) / 32768.0;
        const double scale = std::pow(10.0, (double)gain / 20.0) * kNorm / (double)max_env;
        const double inv_scale = 1.0 / scale;

        unsigned bits = 0;
        unsigned run = 0;
        for (unsigned i = 0; i < kEndBin; ++i) {
            const double val = (double)spec[i] * inv_scale / (double)bin_env[i];
            const int64_t q = std::llround(val);
            if (std::llabs(q) > max_q) return 0xFFFFFFFFu;
            q_out[i] = (int32_t)q;
            if (q == 0) {
                ++run;
            } else {
                const unsigned mag = (unsigned)std::abs((int32_t)q);
                if (const HuffCode* hc = book.Find(mag, run)) {
                    bits += hc->len + 1;  // +1 sign bit
                } else {
                    bits += book.esc.len + esc_bits + kFrameBits + 1;
                }
                run = 0;
            }
        }
        bits += book.eob.len;
        return bits;
    }

    void WriteChannelLevels(BitWriter& bw, const int32_t q[kEndBin], unsigned gain, const RunLevelBook& book) const {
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
                bw.Put(hc->bits, hc->len);
            } else {
                bw.Put(book.esc.bits, book.esc.len);
                bw.Put(mag, esc_bits);
                bw.Put(run, kFrameBits);
            }
            bw.Put(sign_bit, 1);
            run = 0;
        }
        bw.Put(book.eob.bits, book.eob.len);
    }

    bool EncodeSpectrum(const float spec_lr[2][kN], std::vector<uint8_t>& out_frame) {
        const auto& tbl = Tables();
        const unsigned budget_bits = (unsigned)block_align * 8;

        // Decide mid/side vs independent stereo by comparing spectral L1/L2 energy.
        float spec_ms[2][kN];
        double e_lr = 0.0, e_ms = 0.0;
        for (unsigned i = 0; i < kEndBin; ++i) {
            const float l = spec_lr[0][i], r = spec_lr[1][i];
            const float m = 0.5f * (l + r), s = 0.5f * (l - r);
            spec_ms[0][i] = m;
            spec_ms[1][i] = s;
            e_lr += std::sqrt(std::fabs((double)l)) + std::sqrt(std::fabs((double)r));
            e_ms += std::sqrt(std::fabs((double)m)) + std::sqrt(std::fabs((double)s));
        }
        const bool mid_side = e_ms < e_lr * 0.98;
        const float (*spec)[kN] = mid_side ? spec_ms : spec_lr;

        // Check whether each channel has any meaningful energy.
        bool coded[2]{};
        for (int ch = 0; ch < 2; ++ch) {
            float peak = 0.0f;
            for (unsigned i = 0; i < kEndBin; ++i) peak = std::max(peak, std::fabs(spec[ch][i]));
            coded[ch] = peak > 1e-7f;
        }

        BitWriter bw;
        bw.Put(mid_side ? 1u : 0u, 1);
        bw.Put(coded[0] ? 1u : 0u, 1);
        bw.Put(coded[1] ? 1u : 0u, 1);

        if (coded[0] || coded[1]) {
            std::vector<int> exp_idx[2];
            float bin_env[2][kN]{};
            float max_env[2]{1.0f, 1.0f};
            unsigned exp_bits[2]{};
            for (int ch = 0; ch < 2; ++ch)
                if (coded[ch]) ComputeExponents(spec[ch], exp_idx[ch], bin_env[ch], max_env[ch], exp_bits[ch]);

            const RunLevelBook& book0 = tbl.book4;
            const RunLevelBook& book1 = mid_side ? tbl.book5 : tbl.book4;

            int32_t q_tmp[2][kEndBin]{};
            auto evalGain = [&](unsigned gain) -> unsigned {
                unsigned g_bits = 7 * (1 + (gain - 1) / 127);
                unsigned total = 3 + g_bits;
                if (coded[0]) {
                    const unsigned c0 = QuantizeAndCount(spec[0], bin_env[0], max_env[0], gain, book0, q_tmp[0]);
                    if (c0 == 0xFFFFFFFFu) return 0xFFFFFFFFu;
                    total += exp_bits[0] + c0;
                }
                if (coded[1]) {
                    const unsigned c1 = QuantizeAndCount(spec[1], bin_env[1], max_env[1], gain, book1, q_tmp[1]);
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
            for (int ch = 0; ch < 2; ++ch) {
                if (!coded[ch]) continue;
                int prev = 36;
                for (int e : exp_idx[ch]) {
                    const int d = std::clamp(e - prev, -60, 60);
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
            cur[0][i] = std::isfinite(l) ? std::clamp(l, -1.0f, 1.0f) : 0.0f;
            cur[1][i] = std::isfinite(r) ? std::clamp(r, -1.0f, 1.0f) : 0.0f;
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
