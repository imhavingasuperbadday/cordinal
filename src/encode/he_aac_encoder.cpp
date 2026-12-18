// Native HE-AAC v1 (SBR) and HE-AAC v2 (SBR + PS) encoder (ISO/IEC 14496-3).
#include "he_aac_encoder.h"
#include "aac_lc_encoder.h"
#include "bitwriter.h"
#include "../audio_kernels.h"
#include "../audio_sbr_tables.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <deque>
#include <emmintrin.h>
#include <span>

namespace cordinal::encode {
namespace {

using namespace nativeaudio::sbrdata;

constexpr double kPi = 3.14159265358979323846;
constexpr int kQmfSlots = 32;
// 64-tap even-symmetric linear-phase FIR -> exact 31.5-sample delay at 48 kHz,
// cancelling the SBR complex QMF filterbank's half-sample delay so total delay is an integer.
constexpr int kDecimTaps = 64;

struct Complex {
    float r = 0, i = 0;
};

struct HuffCode {
    uint32_t bits = 0;
    uint8_t len = 0;
};

template <size_t N>
void BuildReverseBook(std::span<const uint16_t> leaves, std::array<HuffCode, N>& out) {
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

double BesselI0(double x) {
    double sum = 1.0, term = 1.0;
    const double xx = 0.25 * x * x;
    for (int k = 1; k <= 20; ++k) {
        term *= xx / ((double)k * k);
        sum += term;
        if (term < 1e-15 * sum) break;
    }
    return sum;
}

// Map QMF subband k (0..63) to its PS 20-band parameter index (or group for k=0..2).
// For k >= 3, ISO/IEC 14496-3 Table 8.21 uses kToI20[7 + k].
int PsBandForQmf(int k) {
    if (k == 0) return 2;
    if (k == 1) return 6;
    if (k == 2) return 8;
    return kToI20[7 + k];
}

}  // namespace

struct HeAacEncoder::Impl {
    AacLcEncoder core;
    bool ps = false;
    int bitrate = 64;
    bool flushed = false;
    uint64_t frames_in = 0;

    // SBR header parameters (48 kHz):
    //   v1: startFreq=12 (k0=22 = 8.25 kHz), stopFreq=14 (k2=44 = 16.5 kHz), 10 high bands, 2 noise bands.
    //   v2: startFreq=11 (k0=20 = 7.50 kHz), stopFreq=14 (k2=40 = 15.0 kHz), 10 high bands, 2 noise bands.
    unsigned start_freq = 12;
    unsigned stop_freq = 14;
    unsigned k0 = 22, k2 = 44;
    unsigned n_high = 0, n_q = 0;
    unsigned f_high[49]{};
    unsigned f_noise[6]{};

    // Reverse Huffman tables matching audio_sbr_tables.h.
    std::array<HuffCode, 121> f_env_1_5{};
    std::array<HuffCode, 63> f_env_3_0{};
    std::array<HuffCode, 29> ps_iid_df0{};
    std::array<HuffCode, 15> ps_icc_df{};

    // 64-band complex QMF analysis filterbank (128-point radix-2/AVX2 FFT + 640-tap prototype).
    // Doubled 640-sample ring avoids memmove on every 64-sample QMF slot.
    float proto[640]{};
    float qmf_ring[2][1280]{};
    int qmf_pos[2]{};
    unsigned rev128[128]{};
    Complex fft_roots[128]{};
    std::vector<Complex> fft_quad;
    Complex pre128[128]{};
    Complex post64[64]{};
    bool fast_fft = false;

    // 65-tap symmetric Kaiser-windowed sinc 2:1 lowpass decimator.
    float decim_fir[kDecimTaps]{};
    float decim_hist[2][kDecimTaps - 1]{};

    // Delay queue aligning SBR/PS payloads with AacLcEncoder's 3-frame core latency.
    std::deque<std::vector<uint8_t>> sbr_queue;
    std::vector<uint8_t> silent_sbr;

    void InitTables() {
        BuildReverseBook(fEnv1_5, f_env_1_5);
        BuildReverseBook(fEnv3_0, f_env_3_0);
        BuildReverseBook(psIidDf0, ps_iid_df0);
        BuildReverseBook(psIccDf, ps_icc_df);

        // Full 640-tap QMF prototype matching SbrDecoder::QmfTables.
        for (int i = 0; i <= 320; ++i) proto[i] = qmfHalf[i];
        for (int i = 321; i < 640; ++i)
            proto[i] = (i == 384 || i == 512) ? -qmfHalf[640 - i] : qmfHalf[640 - i];

        auto phase = [](double a) -> Complex { return {(float)std::cos(a), (float)std::sin(a)}; };
        for (unsigned i = 0; i < 128; ++i) {
            unsigned r = 0, v = i;
            for (int b = 0; b < 7; ++b) { r = (r << 1) | (v & 1); v >>= 1; }
            rev128[i] = r;
        }
        for (unsigned half = 1; half < 128; half *= 2)
            for (unsigned j = 0; j < half; ++j)
                fft_roots[half + j] = phase(2.0 * kPi * (j * (128.0 / (half * 2))) / 128.0);
        fast_fft = nativeaudio::FastAudioKernels();
        fft_quad.clear();
        if (fast_fft) {
            // Radix-4 twiddles for AudioFftAvx2(size=128): stages for 8..128 is 5 (odd),
            // so passes run at span = 16 and span = 64.
            for (unsigned span : {16u, 64u})
                for (unsigned j = 0; j < span / 2; j += 4)
                    for (unsigned power : {2u, 1u, 3u})
                        for (unsigned k = 0; k < 4; ++k)
                            fft_quad.push_back(phase(2.0 * kPi * power * (j + k) / (span * 2)));
        }
        for (int n = 0; n < 128; ++n) pre128[n] = phase(kPi * n / 128.0);
        for (int k = 0; k < 64; ++k) post64[k] = phase(-kPi * (k + 0.5) / 128.0);

        // 64-tap Kaiser (beta=7.5) windowed-sinc lowpass at fc = 0.215 * Fs (10.32 kHz)
        // for clean passband across 0..8.25 kHz and >75 dB stopband rejection above 12 kHz.
        const double beta = 7.5;
        const double inv_i0 = 1.0 / BesselI0(beta);
        const double fc = 0.215;
        const double center = 0.5 * (kDecimTaps - 1);  // 31.5
        double sum = 0.0;
        for (int i = 0; i < kDecimTaps; ++i) {
            const double m = (double)i - center;
            const double sinc = std::sin(2.0 * kPi * fc * m) / (kPi * m);
            const double u = m / (center + 0.5);
            const double w = BesselI0(beta * std::sqrt(std::max(0.0, 1.0 - u * u))) * inv_i0;
            decim_fir[i] = (float)(sinc * w);
            sum += decim_fir[i];
        }
        for (int i = 0; i < kDecimTaps; ++i) decim_fir[i] = (float)(decim_fir[i] / sum);
    }

    void InitFrequencyTables() {
        // Mirrors SbrElement::BuildTables(48000) with freqScale=2, alterScale=1, noiseBands=2, xoverBand=0.
        start_freq = ps ? 11u : 12u;
        stop_freq = 14u;
        const int start_min = (int)std::lround(4000.0 * 128.0 / 48000.0);  // 11
        k0 = (unsigned)(start_min + sbrOffset[4][start_freq]);             // 20 (v2) or 22 (v1)
        k2 = std::min(64u, 2u * k0);                                       // 40 (v2) or 44 (v1)

        // Single region (k2 / k0 == 2.0 <= 2.2449), freqScale=2 -> 10 bands/octave.
        const int num_bands = std::max(2, (int)(2 * std::lround(10.0 * std::log2((double)k2 / k0) / 2.0)));
        std::vector<int> vdk((size_t)num_bands);
        for (int i = 0; i < num_bands; ++i) {
            const int a = (int)std::lround(k0 * std::pow((double)k2 / k0, (double)i / num_bands));
            const int b = (int)std::lround(k0 * std::pow((double)k2 / k0, (double)(i + 1) / num_bands));
            vdk[i] = b - a;
        }
        for (int i = 1; i < num_bands; ++i) {
            int v = vdk[i], j = i;
            while (j > 0 && vdk[j - 1] > v) { vdk[j] = vdk[j - 1]; --j; }
            vdk[j] = v;
        }
        n_high = (unsigned)num_bands;
        f_high[0] = k0;
        for (unsigned i = 0; i < n_high; ++i) f_high[i + 1] = f_high[i] + (unsigned)vdk[i];

        const unsigned n_low = n_high / 2 + (n_high & 1);
        unsigned f_low[49]{};
        f_low[0] = f_high[0];
        for (unsigned i = 1; i <= n_low; ++i) f_low[i] = f_high[(n_high & 1) ? (2 * i - 1) : (2 * i)];

        n_q = std::clamp((unsigned)std::lround(2.0 * std::log2((double)k2 / k0)), 1u, 5u);
        n_q = std::min(n_q, n_low);
        f_noise[0] = f_low[0];
        unsigned idx = 0;
        for (unsigned q = 1; q <= n_q; ++q) {
            idx += (n_low - idx) / (n_q + 1 - q);
            f_noise[q] = f_low[idx];
        }
    }

    void Fft128(Complex* work) const {
        for (unsigned span = 2; span <= 128; span *= 2) {
            const unsigned half = span / 2;
            for (unsigned at = 0; at < 128; at += span) {
                const Complex a0 = work[at], b0 = work[at + half];
                work[at] = {a0.r + b0.r, a0.i + b0.i};
                work[at + half] = {a0.r - b0.r, a0.i - b0.i};
                for (unsigned j = 1; j < half; ++j) {
                    const Complex w = fft_roots[half + j];
                    const Complex x = work[at + j + half];
                    const Complex b = {x.r * w.r - x.i * w.i, x.r * w.i + x.i * w.r};
                    const Complex a = work[at + j];
                    work[at + j] = {a.r + b.r, a.i + b.i};
                    work[at + j + half] = {a.r - b.r, a.i - b.i};
                }
            }
        }
    }

    void Analyze64(const float* in64, int ch, Complex* out64) {
        float* ring = qmf_ring[ch];
        int pos = qmf_pos[ch] - 64;
        if (pos < 0) pos += 640;
        qmf_pos[ch] = pos;
        for (int i = 0; i < 64; ++i) {
            const float v = in64[i] * 32768.0f;
            const int idx = pos + 63 - i;
            ring[idx] = ring[idx + 640] = v;
        }
        const float* r = ring + pos;
        float u[128];
        for (int n = 0; n < 128; n += 4) {
            __m128 s = _mm_mul_ps(_mm_loadu_ps(r + n), _mm_loadu_ps(proto + n));
            s = _mm_add_ps(s, _mm_mul_ps(_mm_loadu_ps(r + 128 + n), _mm_loadu_ps(proto + 128 + n)));
            s = _mm_add_ps(s, _mm_mul_ps(_mm_loadu_ps(r + 256 + n), _mm_loadu_ps(proto + 256 + n)));
            s = _mm_add_ps(s, _mm_mul_ps(_mm_loadu_ps(r + 384 + n), _mm_loadu_ps(proto + 384 + n)));
            s = _mm_add_ps(s, _mm_mul_ps(_mm_loadu_ps(r + 512 + n), _mm_loadu_ps(proto + 512 + n)));
            _mm_storeu_ps(u + n, s);
        }
        Complex work[128];
        for (int n = 0; n < 128; ++n)
            work[rev128[n]] = {u[n] * pre128[n].r, u[n] * pre128[n].i};
        if (fast_fft)
            nativeaudio::AudioFftAvx2(reinterpret_cast<float*>(work), reinterpret_cast<const float*>(fft_roots),
                                      reinterpret_cast<const float*>(fft_quad.data()), 128, false);
        else
            Fft128(work);
        for (int k = 0; k < 64; ++k) {
            const Complex a = work[k], p = post64[k];
            out64[k] = {a.r * p.r - a.i * p.i, a.r * p.i + a.i * p.r};
        }
    }

    // Symmetry-folded SSE2 64-tap even-symmetric FIR 2:1 decimator (32 folded pairs = 8 SSE2 iterations).
    void Decimate2x(int ch, const float* in2048, float* out1024) {
        float buf[kDecimTaps - 1 + kFrameSamples];
        std::memcpy(buf, decim_hist[ch], (kDecimTaps - 1) * sizeof(float));
        std::memcpy(buf + kDecimTaps - 1, in2048, kFrameSamples * sizeof(float));
        for (int i = 0; i < 1024; ++i) {
            const float* src = buf + 2 * i;
            __m128 a0 = _mm_setzero_ps(), a1 = a0;
            for (int t = 0; t < kDecimTaps / 2; t += 8) {
                const __m128 lo0 = _mm_loadu_ps(src + t);
                const __m128 hi0 = _mm_shuffle_ps(_mm_loadu_ps(src + kDecimTaps - 4 - t), _mm_loadu_ps(src + kDecimTaps - 4 - t), 0x1B);
                a0 = _mm_add_ps(a0, _mm_mul_ps(_mm_add_ps(lo0, hi0), _mm_loadu_ps(decim_fir + t)));
                const __m128 lo1 = _mm_loadu_ps(src + t + 4);
                const __m128 hi1 = _mm_shuffle_ps(_mm_loadu_ps(src + kDecimTaps - 8 - t), _mm_loadu_ps(src + kDecimTaps - 8 - t), 0x1B);
                a1 = _mm_add_ps(a1, _mm_mul_ps(_mm_add_ps(lo1, hi1), _mm_loadu_ps(decim_fir + t + 4)));
            }
            const __m128 sum = _mm_add_ps(a0, a1);
            const __m128 shuf = _mm_add_ps(sum, _mm_movehl_ps(sum, sum));
            out1024[i] = _mm_cvtss_f32(_mm_add_ss(shuf, _mm_shuffle_ps(shuf, shuf, 1)));
        }
        std::memcpy(decim_hist[ch], buf + kFrameSamples, (kDecimTaps - 1) * sizeof(float));
    }

    void EstimateSbrChannel(const Complex (*qmf)[64], int* env_out, int* noise_out, int* invf_out) const {
        for (unsigned b = 0; b < n_high; ++b) {
            const unsigned lo = f_high[b], hi = f_high[b + 1];
            double energy = 0.0;
            for (int t = 0; t < kQmfSlots; ++t)
                for (unsigned k = lo; k < hi; ++k)
                    energy += (double)qmf[t][k].r * qmf[t][k].r + (double)qmf[t][k].i * qmf[t][k].i;
            const double mean_e = energy / (double)(kQmfSlots * std::max(1u, hi - lo));
            if (mean_e <= 64.0) {
                env_out[b] = 0;
            } else {
                const int e = (int)std::lround(2.0 * (std::log2(mean_e) - 6.0));
                env_out[b] = std::clamp(e, 0, 127);
            }
        }
        // Estimate noise floor per noise band from spectral flatness across subbands/time.
        for (unsigned g = 0; g < n_q; ++g) {
            const unsigned lo = f_noise[g], hi = f_noise[g + 1];
            double sum_e = 0.0, sum_log = 0.0;
            int count = 0;
            for (int t = 0; t < kQmfSlots; ++t) {
                for (unsigned k = lo; k < hi; ++k) {
                    const double e = (double)qmf[t][k].r * qmf[t][k].r + (double)qmf[t][k].i * qmf[t][k].i;
                    sum_e += e;
                    sum_log += std::log(std::max(e, 1e-6));
                    ++count;
                }
            }
            const double arith = sum_e / std::max(1, count);
            const double geom = std::exp(sum_log / std::max(1, count));
            const double sfm = arith > 100.0 ? std::clamp(geom / arith, 0.0, 1.0) : 0.0;
            // Tonal high-band (sfm near 0) -> high qv (low noise injection, e.g. 20..24);
            // noise-like high-band (sfm near 1) -> moderate qv (10..14) and low inverse filtering.
            const int qv = std::clamp((int)std::lround(24.0 - 12.0 * sfm), 10, 26);
            noise_out[g] = qv;
            invf_out[g] = sfm > 0.55 ? 1 : 0;
        }
    }

    void EstimatePs(const Complex (*qmf_l)[64], const Complex (*qmf_r)[64],
                    int iid_out[20], int icc_out[20]) const {
        double el[20]{}, er[20]{}, corr[20]{};
        for (int t = 0; t < kQmfSlots; ++t) {
            for (int k = 0; k < 64; ++k) {
                const Complex l = qmf_l[t][k], r = qmf_r[t][k];
                const double pl = (double)l.r * l.r + (double)l.i * l.i;
                const double pr = (double)r.r * r.r + (double)r.i * r.i;
                const double cr = (double)l.r * r.r + (double)l.i * r.i;
                if (k == 0) {
                    for (int b = 0; b <= 5; ++b) { el[b] += pl; er[b] += pr; corr[b] += cr; }
                } else if (k == 1) {
                    for (int b = 6; b <= 7; ++b) { el[b] += pl; er[b] += pr; corr[b] += cr; }
                } else if (k == 2) {
                    for (int b = 8; b <= 9; ++b) { el[b] += pl; er[b] += pr; corr[b] += cr; }
                } else {
                    const int b = PsBandForQmf(k);
                    el[b] += pl;
                    er[b] += pr;
                    corr[b] += cr;
                }
            }
        }
        for (int b = 0; b < 20; ++b) {
            if (el[b] + er[b] < 100.0) {
                iid_out[b] = 0;
                icc_out[b] = 0;
                continue;
            }
            const double c_ratio = std::sqrt((el[b] + 1e-6) / (er[b] + 1e-6));
            const double log_c = std::log(c_ratio);
            int best_iid = 7;
            double best_err = 1e30;
            for (int i = 0; i < 15; ++i) {
                const double err = std::fabs(log_c - std::log((double)iidDequant[i]));
                if (err < best_err) { best_err = err; best_iid = i; }
            }
            iid_out[b] = best_iid - 7;

            const double rho = std::clamp(corr[b] / std::sqrt((el[b] * er[b]) + 1e-6), -1.0, 1.0);
            int best_icc = 0;
            best_err = 1e30;
            for (int i = 0; i < 8; ++i) {
                const double err = std::fabs(rho - (double)iccDequant[i]);
                if (err < best_err) { best_err = err; best_icc = i; }
            }
            icc_out[b] = best_icc;
        }
    }

    void WriteEnvelope15(BitWriter& bw, const int* env) const {
        const int e0 = std::clamp(env[0], 0, 127);
        bw.Put((uint32_t)e0, 7);
        int prev = e0;
        for (unsigned m = 1; m < n_high; ++m) {
            const int target = std::clamp(env[m], 0, 127);
            const int delta = std::clamp(target - prev, -60, 60);
            const HuffCode hc = f_env_1_5[(size_t)(delta + 60)];
            bw.Put(hc.bits, hc.len);
            prev += delta;
        }
    }

    void WriteNoise30(BitWriter& bw, const int* noise) const {
        const int n0 = std::clamp(noise[0], 0, 30);
        bw.Put((uint32_t)n0, 5);
        int prev = n0;
        for (unsigned m = 1; m < n_q; ++m) {
            const int target = std::clamp(noise[m], 0, 30);
            const int delta = std::clamp(target - prev, -31, 31);
            const HuffCode hc = f_env_3_0[(size_t)(delta + 31)];
            bw.Put(hc.bits, hc.len);
            prev += delta;
        }
    }

    std::vector<uint8_t> BuildSbrPayload(const int env[2][48], const int noise[2][5], const int invf[2][5],
                                         const int ps_iid[20], const int ps_icc[20]) const {
        BitWriter bw;
        bw.Put(13, 4);  // EXT_SBR_DATA (no CRC)

        // SBR header on every frame (16 bits) for instant sync on seek.
        bw.Put(1, 1);            // bs_header_flag
        bw.Put(1, 1);            // bs_amp_res = 1 (1.5 dB; FIXFIX L_E=1 also forces 1.5 dB)
        bw.Put(start_freq, 4);   // bs_start_freq
        bw.Put(stop_freq, 4);    // bs_stop_freq
        bw.Put(0, 3);            // bs_xover_band
        bw.Put(0, 2);            // bs_reserved
        bw.Put(0, 1);            // bs_header_extra_1 (defaults: freqScale=2, alterScale=1, noiseBands=2)
        bw.Put(0, 1);            // bs_header_extra_2 (defaults: limBands=2, limGains=2, interp=1, smooth=1)

        if (ps) {
            // sbr_single_channel_element
            bw.Put(0, 1);        // bs_data_extra
            // sbr_grid: FIXFIX (0), L_E=1 (0 -> 1<<0), r[0]=1 (high res)
            bw.Put(0, 2);
            bw.Put(0, 2);
            bw.Put(1, 1);
            bw.Put(0, 1);        // dfEnv[0] = frequency delta
            bw.Put(0, 1);        // dfNoise[0] = frequency delta
            for (unsigned g = 0; g < n_q; ++g) bw.Put((uint32_t)invf[0][g], 2);
            WriteEnvelope15(bw, env[0]);
            WriteNoise30(bw, noise[0]);
            bw.Put(0, 1);        // bs_add_harmonic_flag

            // Extended data: Parametric Stereo (ext_id = 2)
            BitWriter ps_bw;
            ps_bw.Put(2, 2);     // EXTENSION_ID_PS
            ps_bw.Put(1, 1);     // enable_ps_header
            ps_bw.Put(1, 1);     // enable_iid
            ps_bw.Put(1, 3);     // iid_mode = 1 (20 bands, coarse 15 levels)
            ps_bw.Put(1, 1);     // enable_icc
            ps_bw.Put(1, 3);     // icc_mode = 1 (20 bands, mixing mode A)
            ps_bw.Put(0, 1);     // enable_ext = 0
            ps_bw.Put(0, 1);     // frame_class = 0 (FIXFIX)
            ps_bw.Put(1, 2);     // num_env_idx = 1 -> 1 envelope covering slots 0..32
            // IID frequency delta
            ps_bw.Put(0, 1);     // dt_iid = 0
            int prev_iid = 0;
            for (int b = 0; b < 20; ++b) {
                const int target = std::clamp(ps_iid[b], -7, 7);
                const int delta = std::clamp(target - prev_iid, -14, 14);
                const HuffCode hc = ps_iid_df0[(size_t)(delta + 14)];
                ps_bw.Put(hc.bits, hc.len);
                prev_iid += delta;
            }
            // ICC frequency delta
            ps_bw.Put(0, 1);     // dt_icc = 0
            int prev_icc = 0;
            for (int b = 0; b < 20; ++b) {
                const int target = std::clamp(ps_icc[b], 0, 7);
                const int delta = std::clamp(target - prev_icc, -7, 7);
                const HuffCode hc = ps_icc_df[(size_t)(delta + 7)];
                ps_bw.Put(hc.bits, hc.len);
                prev_icc += delta;
            }
            ps_bw.Align();
            const auto& ps_bytes = ps_bw.BytesVector();

            bw.Put(1, 1);        // bs_extended_data = 1
            if (ps_bytes.size() < 15) {
                bw.Put((uint32_t)ps_bytes.size(), 4);
            } else {
                bw.Put(15, 4);
                bw.Put((uint32_t)(ps_bytes.size() - 15), 8);
            }
            for (uint8_t byte : ps_bytes) bw.Put(byte, 8);
        } else {
            // sbr_channel_pair_element (independent L/R)
            bw.Put(0, 1);        // bs_data_extra
            bw.Put(0, 1);        // bs_coupling = 0
            for (int ch = 0; ch < 2; ++ch) {
                bw.Put(0, 2);    // FIXFIX
                bw.Put(0, 2);    // L_E = 1
                bw.Put(1, 1);    // r[0] = high res
            }
            for (int ch = 0; ch < 2; ++ch) {
                bw.Put(0, 1);    // dfEnv[0] = freq delta
                bw.Put(0, 1);    // dfNoise[0] = freq delta
            }
            for (int ch = 0; ch < 2; ++ch)
                for (unsigned g = 0; g < n_q; ++g) bw.Put((uint32_t)invf[ch][g], 2);
            WriteEnvelope15(bw, env[0]);
            WriteEnvelope15(bw, env[1]);
            WriteNoise30(bw, noise[0]);
            WriteNoise30(bw, noise[1]);
            bw.Put(0, 1);        // ch 0 hasHarmonic
            bw.Put(0, 1);        // ch 1 hasHarmonic
            bw.Put(0, 1);        // bs_extended_data = 0
        }

        bw.Align();
        return bw.BytesVector();
    }

    std::vector<uint8_t> AnalyzeFrameSbr(const float* left2048, const float* right2048) {
        Complex qmf_l[kQmfSlots][64]{};
        Complex qmf_r[kQmfSlots][64]{};
        for (int s = 0; s < kQmfSlots; ++s) {
            Analyze64(left2048 + s * 64, 0, qmf_l[s]);
            Analyze64(right2048 + s * 64, 1, qmf_r[s]);
        }

        int env[2][48]{};
        int noise[2][5]{};
        int invf[2][5]{};
        int ps_iid[20]{};
        int ps_icc[20]{};

        if (ps) {
            Complex qmf_m[kQmfSlots][64]{};
            for (int s = 0; s < kQmfSlots; ++s)
                for (int k = 0; k < 64; ++k)
                    qmf_m[s][k] = {0.5f * (qmf_l[s][k].r + qmf_r[s][k].r),
                                   0.5f * (qmf_l[s][k].i + qmf_r[s][k].i)};
            EstimateSbrChannel(qmf_m, env[0], noise[0], invf[0]);
            EstimatePs(qmf_l, qmf_r, ps_iid, ps_icc);
        } else {
            EstimateSbrChannel(qmf_l, env[0], noise[0], invf[0]);
            EstimateSbrChannel(qmf_r, env[1], noise[1], invf[1]);
        }
        return BuildSbrPayload(env, noise, invf, ps_iid, ps_icc);
    }

    bool EncodeBlock(const float* interleaved_2048, std::vector<uint8_t>& raw_frame) {
        float left[kFrameSamples], right[kFrameSamples];
        for (int i = 0; i < kFrameSamples; ++i) {
            const float l = interleaved_2048[i * 2];
            const float r = interleaved_2048[i * 2 + 1];
            left[i] = nativeaudio::Finite(l) ? std::clamp(l, -1.0f, 1.0f) : 0.0f;
            right[i] = nativeaudio::Finite(r) ? std::clamp(r, -1.0f, 1.0f) : 0.0f;
        }

        // Compute SBR (+PS) payload for this 2048-sample 48 kHz block and queue it behind the
        // 3-frame AAC-LC core latency so each decoded core frame pairs with its own SBR envelope.
        sbr_queue.push_back(AnalyzeFrameSbr(left, right));
        std::vector<uint8_t> sbr = std::move(sbr_queue.front());
        sbr_queue.pop_front();

        float core_l[1024], core_r[1024];
        if (ps) {
            float mono[kFrameSamples];
            for (int i = 0; i < kFrameSamples; ++i) mono[i] = 0.5f * (left[i] + right[i]);
            Decimate2x(0, mono, core_l);
            const float* chans[2] = {core_l, nullptr};
            ++frames_in;
            return core.EncodeRaw(chans, sbr.data(), sbr.size(), raw_frame);
        } else {
            Decimate2x(0, left, core_l);
            Decimate2x(1, right, core_r);
            const float* chans[2] = {core_l, core_r};
            ++frames_in;
            return core.EncodeRaw(chans, sbr.data(), sbr.size(), raw_frame);
        }
    }

    bool Flush(std::vector<std::vector<uint8_t>>& frames) {
        if (flushed) return true;
        flushed = true;
        if (!frames_in) return true;
        // Feed 2 silent 2048-sample frames to push the decimator & SBR/PS synthesis tail through.
        std::vector<float> silence(kFrameSamples * 2, 0.0f);
        for (int i = 0; i < 2; ++i) {
            std::vector<uint8_t> raw;
            if (!EncodeBlock(silence.data(), raw)) return false;
            frames.push_back(std::move(raw));
        }
        for (int b = 0; b < 3; ++b) {
            std::vector<uint8_t> sbr;
            if (!sbr_queue.empty()) {
                sbr = std::move(sbr_queue.front());
                sbr_queue.pop_front();
            } else {
                sbr = silent_sbr;
            }
            std::vector<uint8_t> raw;
            if (!core.FlushRawFrame(b, sbr.data(), sbr.size(), raw)) return false;
            frames.push_back(std::move(raw));
        }
        return true;
    }
};

HeAacEncoder::HeAacEncoder() : impl_(new Impl()) {}
HeAacEncoder::~HeAacEncoder() { delete impl_; }

bool HeAacEncoder::Open(int bitrate_kbps, bool parametric_stereo) {
    ready_ = false;
    ps_ = parametric_stereo;
    if (!impl_) impl_ = new Impl();
    impl_->ps = parametric_stereo;
    impl_->bitrate = bitrate_kbps;
    impl_->flushed = false;
    impl_->frames_in = 0;
    std::memset(impl_->qmf_ring, 0, sizeof(impl_->qmf_ring));
    impl_->qmf_pos[0] = impl_->qmf_pos[1] = 0;
    std::memset(impl_->decim_hist, 0, sizeof(impl_->decim_hist));
    impl_->InitTables();
    impl_->InitFrequencyTables();

    const int core_channels = parametric_stereo ? 1 : 2;
    if (!impl_->core.Open(kCoreRate, core_channels, std::clamp(bitrate_kbps, 24, 256))) return false;

    int z_env[2][48]{};
    int z_noise[2][5] = {{26, 26, 26, 26, 26}, {26, 26, 26, 26, 26}};
    int z_invf[2][5]{};
    int z_iid[20]{}, z_icc[20]{};
    impl_->silent_sbr = impl_->BuildSbrPayload(z_env, z_noise, z_invf, z_iid, z_icc);
    impl_->sbr_queue.clear();
    // Pre-fill 3 silent SBR payloads for AacLcEncoder's 3-frame core priming delay.
    for (int i = 0; i < 3; ++i) impl_->sbr_queue.push_back(impl_->silent_sbr);

    ready_ = true;
    return true;
}

uint32_t HeAacEncoder::DelaySamples() const {
    // 6144 (AAC-LC 3072 core samples * 2) + 31.5 (64-tap decimator) + 962.5 (SBR QMF) [+ 384 (PS hybrid)].
    return ps_ ? (6144u + 994u + 384u) : (6144u + 994u);
}

std::string HeAacEncoder::AudioSpecificConfig() const {
    if (ps_) {
        // Explicit hierarchical HE-AAC v2: AAC-LC 24 kHz mono + SBR 48 kHz + PS.
        static constexpr uint8_t kAscV2[7] = {0x13, 0x08, 0x56, 0xE5, 0x9D, 0x48, 0x80};
        return std::string(reinterpret_cast<const char*>(kAscV2), sizeof(kAscV2));
    }
    // Explicit hierarchical HE-AAC v1: AAC-LC 24 kHz stereo + SBR 48 kHz.
    static constexpr uint8_t kAscV1[5] = {0x13, 0x10, 0x56, 0xE5, 0x98};
    return std::string(reinterpret_cast<const char*>(kAscV1), sizeof(kAscV1));
}

bool HeAacEncoder::Encode(const float* interleaved_2048, std::vector<uint8_t>& raw_frame) {
    if (!ready_ || !impl_ || !interleaved_2048) return false;
    return impl_->EncodeBlock(interleaved_2048, raw_frame);
}

bool HeAacEncoder::Flush(std::vector<std::vector<uint8_t>>& frames) {
    if (!ready_ || !impl_) return false;
    return impl_->Flush(frames);
}

}  // namespace cordinal::encode
