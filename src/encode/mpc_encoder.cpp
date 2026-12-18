// Native Musepack SV8 (MPCK) encoder at 48 kHz stereo.
#include "mpc_encoder.h"
#include "bitwriter.h"
#include "../audio_bits.h"
#include "../audio_kernels.h"
#include "../audio_mpc_tables.h"
#include "../audio_mpeg_tables.h"
#include "../cord_codec.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <emmintrin.h>
#include <span>

namespace cordinal::encode {
namespace {

using namespace nativeaudio::mpc;
using nativeaudio::mpeg::synthesisWindow;

constexpr double kPi = 3.14159265358979323846;
constexpr int kSubbands = 32;
constexpr int kSlots = 36;
constexpr double kScfBase = 0.83298066476582673961;

struct HuffCode {
    uint32_t bits = 0;
    uint8_t len = 0;
};

template <size_t N>
void BuildBook(std::span<const uint16_t> leaves, std::array<HuffCode, N>& out) {
    out.fill({});
    uint32_t pos = 0;
    for (uint16_t leaf : leaves) {
        const unsigned n = leaf & 31u;
        const unsigned sym = leaf >> 5;
        const uint32_t code = n ? (pos >> (32 - n)) : 0;
        pos += n ? (1u << (32 - n)) : 0;
        if (sym < N && n) out[sym] = {code, (uint8_t)n};
    }
}

void AppendVarint(std::string& dst, uint64_t v) {
    uint8_t tmp[10];
    int n = 0;
    do {
        tmp[n++] = (uint8_t)(v & 127u);
        v >>= 7;
    } while (v && n < 10);
    for (int i = n - 1; i >= 0; --i)
        dst.push_back((char)(tmp[i] | (i > 0 ? 0x80u : 0u)));
}

std::string MakeSv8Packet(const char key[2], std::string_view payload) {
    // Total packet length = 2 (key) + varint_bytes(total) + payload.size().
    size_t sizeBytes = 1;
    for (;;) {
        const uint64_t total = 2 + sizeBytes + payload.size();
        size_t need = 1;
        for (uint64_t x = total >> 7; x; x >>= 7) ++need;
        if (need == sizeBytes) {
            std::string pkt;
            pkt.reserve((size_t)total);
            pkt.append(key, 2);
            AppendVarint(pkt, total);
            pkt.append(payload.data(), payload.size());
            return pkt;
        }
        sizeBytes = need;
    }
}

struct MpcEncTables {
    std::array<HuffCode, 33> bands{};
    std::array<HuffCode, 4> scfi1{};
    std::array<HuffCode, 16> scfi2{};
    std::array<HuffCode, 65> dscf1{};
    std::array<HuffCode, 65> dscf2{};
    std::array<HuffCode, 17> res1{};
    std::array<HuffCode, 17> res2{};
    std::array<HuffCode, 19> q1{};
    std::array<HuffCode, 125> q2[2]{};
    std::array<HuffCode, 256> q3{};
    std::array<HuffCode, 256> q4{};
    std::array<HuffCode, 15> q5[2]{};
    std::array<HuffCode, 31> q6[2]{};
    std::array<HuffCode, 63> q7[2]{};
    std::array<HuffCode, 127> q8[2]{};
    std::array<HuffCode, 256> q9{};

    uint32_t choose[33][17]{};
    double c_win[512]{};
    nativeaudio::mpeg::AnalysisDct3 dct3;
    double scale[256]{};
    double inv_scale[256]{};
    double step[19]{};
    double inv_step[19]{};
    int offset[19]{};
    double inv_log_scf = 0.0;

    MpcEncTables() {
        BuildBook(sv8Bands, bands);
        BuildBook(sv8Scfi1, scfi1);
        BuildBook(sv8Scfi2, scfi2);
        BuildBook(sv8Dscf1, dscf1);
        BuildBook(sv8Dscf2, dscf2);
        BuildBook(sv8Res1, res1);
        BuildBook(sv8Res2, res2);
        BuildBook(sv8Q1, q1);
        BuildBook(sv8Q2a, q2[0]);
        BuildBook(sv8Q2b, q2[1]);
        BuildBook(sv8Q3, q3);
        BuildBook(sv8Q4, q4);
        BuildBook(sv8Q5a, q5[0]);
        BuildBook(sv8Q5b, q5[1]);
        BuildBook(sv8Q6a, q6[0]);
        BuildBook(sv8Q6b, q6[1]);
        BuildBook(sv8Q7a, q7[0]);
        BuildBook(sv8Q7b, q7[1]);
        BuildBook(sv8Q8a, q8[0]);
        BuildBook(sv8Q8b, q8[1]);
        BuildBook(sv8Q9, q9);

        for (unsigned n = 0; n <= 32; ++n)
            for (unsigned k = 0; k <= 16 && k <= n; ++k)
                choose[n][k] = (k == 0 || k == n) ? 1u : (choose[n - 1][k - 1] + choose[n - 1][k]);

        // MPEG-1 polyphase analysis prototype C[i] = D[i] / 32 (matches audio_mpeg.cpp:Synthesis).
        for (int i = 0; i < 512; ++i) c_win[i] = (double)synthesisWindow[i] / 32.0;
        dct3.Init();

        for (int r = 1; r <= 17; ++r) {
            offset[r + 1] = r <= 4 ? r : (1 << (r - 2)) - 1;
            step[r + 1] = 65536.0 / (2 * offset[r + 1] + 1);
            inv_step[r + 1] = 1.0 / step[r + 1];
        }
        for (int i = 0; i < 256; ++i) {
            scale[i] = std::pow(kScfBase, (int8_t)(uint8_t)(i - 1)) / 32768.0;
            inv_scale[i] = 1.0 / scale[i];
        }
        inv_log_scf = 1.0 / std::log(kScfBase);
    }
};

const MpcEncTables& Tables() {
    static const MpcEncTables* const t = new MpcEncTables();
    return *t;
}

void WriteBounded(BitWriter& bw, uint32_t val, unsigned count) {
    if (count <= 1) return;
    const unsigned bits = nativeaudio::BitWidth32(count - 1u);
    const unsigned lost = (1u << bits) - count;
    if (val < lost) {
        if (bits > 1) bw.PutMasked(val, bits - 1);
    } else {
        const uint32_t v = val + lost;
        if (bits > 1) bw.PutMasked(v >> 1, bits - 1);
        bw.PutMasked(v & 1u, 1);
    }
}

void WriteChoose(BitWriter& bw, uint32_t mask, unsigned k, unsigned n) {
    const auto& tbl = Tables();
    uint32_t code = 0;
    unsigned rem_k = k;
    for (int bit = (int)n - 1; bit >= 0 && rem_k > 0; --bit) {
        if ((mask >> bit) & 1u) {
            code += tbl.choose[bit][rem_k];
            --rem_k;
        }
    }
    WriteBounded(bw, code, tbl.choose[n][k]);
}

unsigned BoundedBits(uint32_t val, unsigned count) {
    if (count <= 1) return 0;
    const unsigned bits = nativeaudio::BitWidth32(count - 1u);
    const unsigned lost = (1u << bits) - count;
    return val < lost ? (bits - 1) : bits;
}

}  // namespace

struct MpcEncoder::Impl {
    int bitrate = 160;
    double history[2][1024]{};
    int hist_off[2]{};

    // SV8 carry state within an AP packet (reset on each keyframe).
    int last_bands = 0;
    int16_t prev_scf[2][kSubbands]{};
    bool absolute[2][kSubbands]{};

    BitWriter pkt_bits;
    int frames_in_pkt = 0;

    void Analyze(const float* pcm, int ch, double out[kSubbands][kSlots]) {
        const auto& tbl = Tables();
        double* hist = history[ch];
        int off = hist_off[ch];
        for (int ts = 0; ts < kSlots; ++ts) {
            off = (off - 32) & 511;
            for (int i = 0; i < 32; ++i) {
                const double v = (double)pcm[ts * 32 + i];
                const int idx = off + 31 - i;
                hist[idx] = hist[idx + 512] = v;
            }
            const double* h = hist + off;
            double z[64], bands[kSubbands];
            for (int j = 0; j < 64; j += 2) {
                __m128d s0 = _mm_mul_pd(_mm_loadu_pd(h + j), _mm_loadu_pd(tbl.c_win + j));
                __m128d s1 = _mm_mul_pd(_mm_loadu_pd(h + j + 64), _mm_loadu_pd(tbl.c_win + j + 64));
                s0 = _mm_add_pd(s0, _mm_mul_pd(_mm_loadu_pd(h + j + 128), _mm_loadu_pd(tbl.c_win + j + 128)));
                s1 = _mm_add_pd(s1, _mm_mul_pd(_mm_loadu_pd(h + j + 192), _mm_loadu_pd(tbl.c_win + j + 192)));
                s0 = _mm_add_pd(s0, _mm_mul_pd(_mm_loadu_pd(h + j + 256), _mm_loadu_pd(tbl.c_win + j + 256)));
                s1 = _mm_add_pd(s1, _mm_mul_pd(_mm_loadu_pd(h + j + 320), _mm_loadu_pd(tbl.c_win + j + 320)));
                s0 = _mm_add_pd(s0, _mm_mul_pd(_mm_loadu_pd(h + j + 384), _mm_loadu_pd(tbl.c_win + j + 384)));
                s1 = _mm_add_pd(s1, _mm_mul_pd(_mm_loadu_pd(h + j + 448), _mm_loadu_pd(tbl.c_win + j + 448)));
                _mm_storeu_pd(z + j, _mm_add_pd(s0, s1));
            }
            tbl.dct3.Transform(z, bands);
            for (int sb = 0; sb < kSubbands; ++sb) out[sb][ts] = bands[sb];
        }
        hist_off[ch] = off;
    }

    static int PickScaleFactor(double peak) {
        const auto& tbl = Tables();
        if (peak < 1e-10) return 120;
        // Ensure scale[scf] * 32768 >= peak * 1.06 so even res=1 (step*offset = 2/3 * 32768)
        // never clips; fine-grained clamping happens during quantization.
        const int idx = (int)std::floor(1.0 + std::log(peak * 1.06) * tbl.inv_log_scf);
        return std::clamp(idx, -6, 121);
    }

    static void QuantizeSubband(const double samples[kSlots], int res, const int scf[3], int16_t q[kSlots]) {
        const auto& tbl = Tables();
        const int off = tbl.offset[res + 1];
        const double inv_st = tbl.inv_step[res + 1];
        for (int part = 0; part < 3; ++part) {
            const double inv_f = inv_st * tbl.inv_scale[scf[part] & 255];
            for (int s = part * 12; s < part * 12 + 12; ++s) {
                const double x = samples[s] * inv_f;
                const int v = (int)(x >= 0.0 ? (x + 0.5) : (x - 0.5));
                q[s] = (int16_t)std::clamp(v, -off, off);
            }
        }
    }

    static unsigned SampleBits(int res, const int16_t q[kSlots]) {
        const auto& tbl = Tables();
        unsigned bits = 0;
        if (res == 1) {
            for (int half = 0; half < kSlots; half += 18) {
                unsigned cnt = 0;
                uint32_t set = 0;
                for (int i = 0; i < 18; ++i)
                    if (q[half + i] != 0) { set |= 1u << (17 - i); ++cnt; }
                bits += tbl.q1[cnt].len + cnt;
                if (cnt > 0 && cnt < 18) {
                    const unsigned k = std::min(cnt, 18u - cnt);
                    const uint32_t m = cnt > 9 ? (~set & 0x3FFFFu) : set;
                    uint32_t code = 0;
                    unsigned rk = k;
                    for (int bit = 17; bit >= 0 && rk > 0; --bit)
                        if ((m >> bit) & 1u) { code += tbl.choose[bit][rk]; --rk; }
                    bits += BoundedBits(code, tbl.choose[18][k]);
                }
            }
        } else if (res == 2) {
            unsigned ctx = 6;
            for (int i = 0; i < kSlots; i += 3) {
                const int a = q[i], c = q[i + 1], d = q[i + 2];
                const int v = (a + 2) + (c + 2) * 5 + (d + 2) * 25;
                bits += tbl.q2[ctx > 3][v].len;
                ctx = (ctx >> 1) + (unsigned)(std::abs(a) + std::abs(c) + std::abs(d));
            }
        } else if (res == 3 || res == 4) {
            const auto& book = (res == 3) ? tbl.q3 : tbl.q4;
            for (int i = 0; i < kSlots; i += 2) {
                const unsigned sym = (((unsigned)q[i + 1] & 15u) << 4) | ((unsigned)q[i] & 15u);
                bits += book[sym].len;
            }
        } else if (res <= 8) {
            static constexpr unsigned kThresh[4] = {1, 3, 4, 8};
            const unsigned limit = kThresh[res - 5];
            const int off = (1 << (res - 2)) - 1;
            unsigned ctx = 2 * limit;
            for (int i = 0; i < kSlots; ++i) {
                const int sym = q[i] + off;
                const int idx = ctx > limit ? 1 : 0;
                if (res == 5) bits += tbl.q5[idx][sym].len;
                else if (res == 6) bits += tbl.q6[idx][sym].len;
                else if (res == 7) bits += tbl.q7[idx][sym].len;
                else bits += tbl.q8[idx][sym].len;
                ctx = (ctx >> 1) + (unsigned)std::abs(q[i]);
            }
        } else {
            const int off = tbl.offset[res + 1];
            const unsigned extra = (unsigned)(res - 9);
            for (int i = 0; i < kSlots; ++i) {
                const unsigned u = (unsigned)(q[i] + off);
                bits += tbl.q9[u >> extra].len + extra;
            }
        }
        return bits;
    }

    static void WriteSamples(BitWriter& bw, int res, const int16_t q[kSlots]) {
        const auto& tbl = Tables();
        if (res == 1) {
            for (int half = 0; half < kSlots; half += 18) {
                unsigned cnt = 0;
                uint32_t set = 0;
                for (int i = 0; i < 18; ++i)
                    if (q[half + i] != 0) { set |= 1u << (17 - i); ++cnt; }
                bw.Put(tbl.q1[cnt].bits, tbl.q1[cnt].len);
                if (cnt > 0 && cnt < 18) {
                    const unsigned k = std::min(cnt, 18u - cnt);
                    const uint32_t m = cnt > 9 ? (~set & 0x3FFFFu) : set;
                    WriteChoose(bw, m, k, 18);
                }
                for (int i = 0; i < 18; ++i)
                    if (q[half + i] != 0) bw.Put(q[half + i] > 0 ? 1u : 0u, 1);
            }
        } else if (res == 2) {
            unsigned ctx = 6;
            for (int i = 0; i < kSlots; i += 3) {
                const int a = q[i], c = q[i + 1], d = q[i + 2];
                const int v = (a + 2) + (c + 2) * 5 + (d + 2) * 25;
                const HuffCode hc = tbl.q2[ctx > 3][v];
                bw.Put(hc.bits, hc.len);
                ctx = (ctx >> 1) + (unsigned)(std::abs(a) + std::abs(c) + std::abs(d));
            }
        } else if (res == 3 || res == 4) {
            const auto& book = (res == 3) ? tbl.q3 : tbl.q4;
            for (int i = 0; i < kSlots; i += 2) {
                const unsigned sym = (((unsigned)q[i + 1] & 15u) << 4) | ((unsigned)q[i] & 15u);
                bw.Put(book[sym].bits, book[sym].len);
            }
        } else if (res <= 8) {
            static constexpr unsigned kThresh[4] = {1, 3, 4, 8};
            const unsigned limit = kThresh[res - 5];
            const int off = (1 << (res - 2)) - 1;
            unsigned ctx = 2 * limit;
            for (int i = 0; i < kSlots; ++i) {
                const int sym = q[i] + off;
                const int idx = ctx > limit ? 1 : 0;
                HuffCode hc{};
                if (res == 5) hc = tbl.q5[idx][sym];
                else if (res == 6) hc = tbl.q6[idx][sym];
                else if (res == 7) hc = tbl.q7[idx][sym];
                else hc = tbl.q8[idx][sym];
                bw.Put(hc.bits, hc.len);
                ctx = (ctx >> 1) + (unsigned)std::abs(q[i]);
            }
        } else {
            const int off = tbl.offset[res + 1];
            const unsigned extra = (unsigned)(res - 9);
            for (int i = 0; i < kSlots; ++i) {
                const unsigned u = (unsigned)(q[i] + off);
                const HuffCode hc = tbl.q9[u >> extra];
                bw.Put(hc.bits, hc.len);
                if (extra) bw.Put(u & ((1u << extra) - 1u), extra);
            }
        }
    }

    bool EncodeFrame(const float* interleaved_1152, std::string& ap_packet) {
        ap_packet.clear();
        const auto& tbl = Tables();

        // 1. Deinterleave & run 32-band MPEG-1 polyphase analysis filterbank.
        float pcm[2][kFrameSamples];
        for (int i = 0; i < kFrameSamples; ++i) {
            const float l = interleaved_1152[i * 2], r = interleaved_1152[i * 2 + 1];
            pcm[0][i] = nativeaudio::Finite(l) ? std::clamp(l, -1.0f, 1.0f) : 0.0f;
            pcm[1][i] = nativeaudio::Finite(r) ? std::clamp(r, -1.0f, 1.0f) : 0.0f;
        }
        double sub_lr[2][kSubbands][kSlots];
        Analyze(pcm[0], 0, sub_lr[0]);
        Analyze(pcm[1], 1, sub_lr[1]);

        // 2. Per-subband Mid/Side selection and 3-part scale factors.
        double sub[2][kSubbands][kSlots];
        bool ms[kSubbands]{};
        int scf[2][kSubbands][3]{};
        double band_peak[2][kSubbands]{};
        double frame_peak = 0.0;

        for (int n = 0; n < kSubbands; ++n) {
            double e_lr = 0.0, e_ms = 0.0;
            double m_buf[kSlots], s_buf[kSlots];
            for (int s = 0; s < kSlots; ++s) {
                const double l = sub_lr[0][n][s], r = sub_lr[1][n][s];
                m_buf[s] = 0.5 * (l + r);
                s_buf[s] = 0.5 * (l - r);
                e_lr += std::fabs(l) + std::fabs(r);
                e_ms += std::fabs(m_buf[s]) + std::fabs(s_buf[s]);
            }
            ms[n] = e_ms < e_lr * 0.95;
            for (int s = 0; s < kSlots; ++s) {
                sub[0][n][s] = ms[n] ? m_buf[s] : sub_lr[0][n][s];
                sub[1][n][s] = ms[n] ? s_buf[s] : sub_lr[1][n][s];
            }
            for (int ch = 0; ch < 2; ++ch) {
                double bp = 0.0;
                for (int p = 0; p < 3; ++p) {
                    double pp = 0.0;
                    for (int s = p * 12; s < p * 12 + 12; ++s) pp = std::max(pp, std::fabs(sub[ch][n][s]));
                    scf[ch][n][p] = PickScaleFactor(pp);
                    bp = std::max(bp, pp);
                }
                // Merge nearly-identical adjacent scale factors (within 1 step, keeping the smaller index = larger scale)
                // to make SCFI compact without losing dynamic range.
                if (std::abs(scf[ch][n][1] - scf[ch][n][0]) <= 1) {
                    const int mn = std::min(scf[ch][n][0], scf[ch][n][1]);
                    scf[ch][n][0] = scf[ch][n][1] = mn;
                }
                if (std::abs(scf[ch][n][2] - scf[ch][n][1]) <= 1) {
                    const int mn = std::min(scf[ch][n][1], scf[ch][n][2]);
                    scf[ch][n][1] = scf[ch][n][2] = mn;
                    if (std::abs(scf[ch][n][1] - scf[ch][n][0]) <= 1)
                        scf[ch][n][0] = scf[ch][n][1] = scf[ch][n][2] = std::min(scf[ch][n][0], mn);
                }
                band_peak[ch][n] = bp;
                frame_peak = std::max(frame_peak, bp);
            }
        }

        // 3. Perceptual resolution allocation via threshold bisection to target bitrate.
        //    Cap active bands to 30 (0..22.5 kHz at 48 kHz) so maxBand=31 stays below FFmpeg's < 32
        //    limit and Bounded(32) matches cordinal's Bounded(33) bit-for-bit on keyframes.
        constexpr int kMaxCodedBands = 30;
        const unsigned target_bits = (unsigned)std::lround((double)bitrate * 1000.0 * kFrameSamples / kSampleRate);
        int res[2][kSubbands]{};
        int16_t q_buf[2][kSubbands][kSlots]{};
        double max_sc[2][kMaxCodedBands]{};
        for (int n = 0; n < kMaxCodedBands; ++n)
            for (int ch = 0; ch < 2; ++ch)
                max_sc[ch][n] = std::max({tbl.scale[scf[ch][n][0] & 255],
                                          tbl.scale[scf[ch][n][1] & 255],
                                          tbl.scale[scf[ch][n][2] & 255]});
        // Cache exact SampleBits per (ch, band, res) across the 14-step threshold bisection.
        uint16_t bits_cache[2][kMaxCodedBands][16];
        std::memset(bits_cache, 0xFF, sizeof(bits_cache));

        auto evalThresh = [&](double thresh) -> unsigned {
            unsigned bits = 48;  // side-info estimate
            for (int n = 0; n < kMaxCodedBands; ++n) {
                // Mild high-frequency weighting above ~15 kHz (band 20 = 15..15.75 kHz).
                const double hf = n < 18 ? 1.0 : (1.0 + 0.25 * (n - 17));
                const double band_t = thresh * hf;
                for (int ch = 0; ch < 2; ++ch) {
                    const double peak = band_peak[ch][n];
                    if (peak <= band_t * 0.5 || peak < 1e-7) {
                        res[ch][n] = 0;
                        continue;
                    }
                    // Pick smallest resolution r in 1..15 whose quantization step <= band_t.
                    const double msc = max_sc[ch][n];
                    int chosen = 15;
                    for (int r = 1; r <= 15; ++r) {
                        if (tbl.step[r + 1] * msc <= band_t) { chosen = r; break; }
                    }
                    res[ch][n] = chosen;
                    uint16_t sb = bits_cache[ch][n][chosen];
                    if (sb == 0xFFFFu) {
                        int16_t qtmp[kSlots];
                        QuantizeSubband(sub[ch][n], chosen, scf[ch][n], qtmp);
                        sb = (uint16_t)SampleBits(chosen, qtmp);
                        bits_cache[ch][n][chosen] = sb;
                    }
                    bits += 16u + sb;
                }
            }
            return bits;
        };

        if (frame_peak > 1e-7) {
            // Bisect noise threshold in log-space; quiet frames stay below target naturally (VBR).
            double lo = std::max(frame_peak * 1e-5, 1e-7);
            double hi = frame_peak * 2.0;
            double best_t = lo;
            if (evalThresh(lo) > target_bits) {
                for (int iter = 0; iter < 14; ++iter) {
                    const double mid = std::sqrt(lo * hi);
                    if (evalThresh(mid) <= target_bits) {
                        best_t = mid;
                        hi = mid;
                    } else {
                        lo = mid;
                    }
                }
                (void)evalThresh(best_t);
            }
            for (int n = 0; n < kMaxCodedBands; ++n)
                for (int ch = 0; ch < 2; ++ch)
                    if (res[ch][n]) QuantizeSubband(sub[ch][n], res[ch][n], scf[ch][n], q_buf[ch][n]);
        }

        // 4. Write SV8 frame into the current AP packet BitWriter.
        const bool key = (frames_in_pkt == 0);
        if (key) {
            for (int ch = 0; ch < 2; ++ch)
                for (int n = 0; n < kSubbands; ++n) absolute[ch][n] = true;
        }

        int used = 0;
        for (int n = kMaxCodedBands - 1; n >= 0; --n)
            if (res[0][n] || res[1][n]) { used = n + 1; break; }

        if (key) {
            // For used in 0..30, Bounded(32) and Bounded(33) emit the identical 5-bit unsigned code.
            WriteBounded(pkt_bits, (unsigned)used, 32);
        } else {
            int delta = used - last_bands;
            if (delta < 0) delta += 33;
            const HuffCode hc = tbl.bands[(size_t)delta];
            pkt_bits.Put(hc.bits, hc.len);
        }
        last_bands = used;

        if (used > 0) {
            // Resolutions: top band first, then top-down differential.
            for (int ch = 0; ch < 2; ++ch) {
                const HuffCode hc = tbl.res1[(size_t)res[ch][used - 1]];
                pkt_bits.Put(hc.bits, hc.len);
            }
            for (int n = used - 2; n >= 0; --n) {
                for (int ch = 0; ch < 2; ++ch) {
                    const int prev_r = res[ch][n + 1];
                    int d = res[ch][n] - prev_r;
                    if (d < 0) d += 17;
                    const HuffCode hc = (prev_r > 2) ? tbl.res2[(size_t)d] : tbl.res1[(size_t)d];
                    pkt_bits.Put(hc.bits, hc.len);
                }
            }

            // MS flags across active bands (MSB = lowest active band, LSB = highest active band).
            unsigned total_active = 0;
            uint32_t ms_mask = 0;
            unsigned ms_count = 0;
            for (int n = 0; n < used; ++n) {
                if (res[0][n] || res[1][n]) {
                    ms_mask = (ms_mask << 1) | (ms[n] ? 1u : 0u);
                    if (ms[n]) ++ms_count;
                    ++total_active;
                }
            }
            WriteBounded(pkt_bits, ms_count, total_active + 1);
            if (ms_count > 0 && ms_count < total_active) {
                const uint32_t all_bits = (total_active == 32) ? 0xFFFFFFFFu : ((1u << total_active) - 1u);
                const uint32_t m = (ms_count * 2 > total_active) ? (~ms_mask & all_bits) : ms_mask;
                WriteChoose(pkt_bits, m, std::min(ms_count, total_active - ms_count), total_active);
            }

            // SCFI per active band.
            int scfi[2][kSubbands]{};
            for (int n = 0; n < used; ++n) {
                const int cnt = (res[0][n] != 0) + (res[1][n] != 0);
                if (!cnt) continue;
                for (int ch = 0; ch < 2; ++ch) {
                    if (!res[ch][n]) continue;
                    const int same01 = (scf[ch][n][1] == scf[ch][n][0]) ? 2 : 0;
                    const int same12 = (scf[ch][n][2] == scf[ch][n][1]) ? 1 : 0;
                    scfi[ch][n] = same01 | same12;
                }
                if (cnt == 1) {
                    const int v = res[0][n] ? scfi[0][n] : scfi[1][n];
                    pkt_bits.Put(tbl.scfi1[(size_t)v].bits, tbl.scfi1[(size_t)v].len);
                } else {
                    const int v = (scfi[0][n] << 2) | scfi[1][n];
                    pkt_bits.Put(tbl.scfi2[(size_t)v].bits, tbl.scfi2[(size_t)v].len);
                }
            }

            // Scale factors (absolute on first active occurrence since keyframe, else DSCF).
            for (int n = 0; n < used; ++n) {
                for (int ch = 0; ch < 2; ++ch) {
                    if (!res[ch][n]) continue;
                    if (absolute[ch][n]) {
                        pkt_bits.Put((uint32_t)(scf[ch][n][0] + 6), 7);
                        absolute[ch][n] = false;
                    } else {
                        const int d = ((scf[ch][n][0] + 6) - (prev_scf[ch][n] - 25)) & 127;
                        if (d < 64) {
                            pkt_bits.Put(tbl.dscf2[(size_t)d].bits, tbl.dscf2[(size_t)d].len);
                        } else {
                            pkt_bits.Put(tbl.dscf2[64].bits, tbl.dscf2[64].len);
                            pkt_bits.Put((uint32_t)(d - 64), 6);
                        }
                    }
                    for (int m = 0; m < 2; ++m) {
                        if ((scfi[ch][n] << m) & 2) continue;
                        const int d = ((scf[ch][n][m + 1] + 6) - (scf[ch][n][m] - 25)) & 127;
                        if (d < 64) {
                            pkt_bits.Put(tbl.dscf1[(size_t)d].bits, tbl.dscf1[(size_t)d].len);
                        } else {
                            pkt_bits.Put(tbl.dscf1[31].bits, tbl.dscf1[31].len);
                            pkt_bits.Put((uint32_t)(d - 64), 6);
                        }
                    }
                    prev_scf[ch][n] = (int16_t)scf[ch][n][2];
                }
            }

            // Quantized subband samples.
            for (int n = 0; n < used; ++n)
                for (int ch = 0; ch < 2; ++ch)
                    if (res[ch][n]) WriteSamples(pkt_bits, res[ch][n], q_buf[ch][n]);
        }

        ++frames_in_pkt;
        if (frames_in_pkt == kFramesPerPacket) FlushPacket(ap_packet);
        return true;
    }

    void FlushPacket(std::string& ap_packet) {
        ap_packet.clear();
        if (!frames_in_pkt) return;
        pkt_bits.Align();
        const auto& bytes = pkt_bits.BytesVector();
        ap_packet = MakeSv8Packet("AP", std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
        pkt_bits = BitWriter{};
        frames_in_pkt = 0;
    }
};

MpcEncoder::MpcEncoder() : impl_(new Impl()) {}
MpcEncoder::~MpcEncoder() { delete impl_; }

bool MpcEncoder::Open(int bitrate_kbps) {
    ready_ = false;
    if (!impl_) impl_ = new Impl();
    if (bitrate_kbps < 64 || bitrate_kbps > 512) return false;
    impl_->bitrate = bitrate_kbps;
    std::memset(impl_->history, 0, sizeof(impl_->history));
    std::memset(impl_->hist_off, 0, sizeof(impl_->hist_off));
    impl_->last_bands = 0;
    std::memset(impl_->prev_scf, 0, sizeof(impl_->prev_scf));
    for (int ch = 0; ch < 2; ++ch)
        for (int n = 0; n < kSubbands; ++n) impl_->absolute[ch][n] = true;
    impl_->pkt_bits = BitWriter{};
    impl_->frames_in_pkt = 0;
    (void)Tables();
    ready_ = true;
    return true;
}

std::string MpcEncoder::StreamHeaderPacket(uint64_t total_samples) const {
    std::string body;
    body.push_back(8);                      // StreamVersion 8
    AppendVarint(body, total_samples);      // exact sample count
    AppendVarint(body, 0);                  // beg_silence = 0
    // Sample rate index 1 (48000 Hz) in bits 7..5, maxBand - 1 = 30 (maxBand = 31) in bits 4..0 -> 0x3E.
    body.push_back((char)((1u << 5) | 30u));
    // Channels - 1 = 1 in bits 7..4, MS = 1 in bit 3, perPacketLog4 = 2 (16 frames) in bits 2..0 -> 0x1A.
    body.push_back((char)((1u << 4) | (1u << 3) | 2u));

    const uint32_t crc = cord::Crc32(reinterpret_cast<const uint8_t*>(body.data()), body.size());
    std::string payload;
    payload.reserve(4 + body.size());
    payload.push_back((char)((crc >> 24) & 0xFF));
    payload.push_back((char)((crc >> 16) & 0xFF));
    payload.push_back((char)((crc >> 8) & 0xFF));
    payload.push_back((char)(crc & 0xFF));
    payload += body;
    return MakeSv8Packet("SH", payload);
}

std::string MpcEncoder::StreamEndPacket() { return MakeSv8Packet("SE", {}); }

bool MpcEncoder::EncodeFrame(const float* interleaved_1152, std::string& ap_packet) {
    if (!ready_ || !impl_ || !interleaved_1152) return false;
    return impl_->EncodeFrame(interleaved_1152, ap_packet);
}

bool MpcEncoder::FinishPacket(std::string& ap_packet) {
    if (!ready_ || !impl_) return false;
    impl_->FlushPacket(ap_packet);
    return true;
}

}  // namespace cordinal::encode
