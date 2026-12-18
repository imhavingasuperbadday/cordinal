// cordinal Opus (CELT-only fullband) encoder, RFC 6716 sections 4.1 and 4.3.
// Produces standard 48 kHz, 20 ms CELT packets (TOC 0xF8 mono / 0xFC stereo) with
// pre-emphasis, 960-point MDCT (via the shared DCT-IV), coarse/fine log-energy coding,
// stereo mid/side rotation, recursive band splitting and PVQ pulse search.
#include "opus_encoder.h"
#include "../audio_bits.h"
#include "../audio_kernels.h"
#include "../audio_mdct.h"
#include "../audio_opus_celt.h"
#include "../audio_opus_tables.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <emmintrin.h>
#include <numeric>
#include <span>

namespace cordinal::encode {
namespace {

namespace d = nativeaudio::opusdata;
#ifdef _MSC_VER
#define OPUS_NOINLINE __declspec(noinline)
#else
#define OPUS_NOINLINE __attribute__((noinline))
#endif
constexpr double kPi = 3.14159265358979323846;
constexpr int kFrameLen = OpusEncoder::kFrameSamples;  // 960
constexpr int kOverlap = OpusEncoder::kEncoderDelay;   // 120
constexpr int kLm = 3;                                 // 120 << 3 = 960
constexpr int kBands = 21;
constexpr float kPreEmph = 0.850006103515625f;

using Bands = nativeaudio::CeltBands;
using PulseTable = nativeaudio::CeltPulseTable;

inline int Width(int band) { return d::bands[band + 1] - d::bands[band]; }
inline int RoundedProduct(int a, int b) { return (int)((int64_t(a) * b + 16384) >> 15); }

// RFC 6716 section 4.1 carry-propagating range encoder with backwards raw-bit packing.
// Fixed 1280-byte inline buffers avoid heap allocations and unwind bloat (RFC 6716 caps
// a single frame at 1275 bytes). Bit-exact dual of nativeaudio::OpusRange.
class RangeEncoder {
public:
    void Reset() {
        frontN_ = 0;
        backN_ = 0;
        val_ = 0;
        rng_ = 0x80000000u;
        rem_ = -1;
        ext_ = 0;
        total_ = 33;
        endWindow_ = 0;
        endBits_ = 0;
    }

    OPUS_NOINLINE void Encode(uint32_t fl, uint32_t fh, uint32_t ft) {
        const uint32_t r = rng_ / ft;
        if (fl > 0) {
            val_ += rng_ - r * (ft - fl);
            rng_ = r * (fh - fl);
        } else {
            rng_ -= r * (ft - fh);
        }
        Normalize();
    }

    OPUS_NOINLINE void EncodeBit(bool bit, unsigned logp) {
        const uint32_t s = rng_ >> logp;
        if (bit) {
            val_ += rng_ - s;
            rng_ = s;
        } else {
            rng_ -= s;
        }
        Normalize();
    }

    OPUS_NOINLINE void EncodeIcdf(unsigned sym, std::span<const uint8_t> icdf, unsigned ftb = 8) {
        const uint32_t r = rng_ >> ftb;
        if (sym > 0) {
            val_ += rng_ - r * icdf[sym - 1];
            rng_ = r * (icdf[sym - 1] - icdf[sym]);
        } else {
            rng_ -= r * icdf[0];
        }
        Normalize();
    }

    OPUS_NOINLINE void EncodeRaw(uint32_t v, unsigned count) {
        endWindow_ |= (uint64_t)(v & ((1ull << count) - 1u)) << endBits_;
        endBits_ += count;
        while (endBits_ >= 8) {
            if (backN_ < sizeof(back_)) back_[backN_++] = (uint8_t)endWindow_;
            endWindow_ >>= 8;
            endBits_ -= 8;
        }
        total_ += (int)count;
    }

    OPUS_NOINLINE void EncodeUniform(uint32_t value, uint32_t count) {
        if (count < 2) return;
        const unsigned width = nativeaudio::HighestBit(count - 1u) + 1u;
        const unsigned extra = width > 8 ? width - 8 : 0;
        const uint32_t high = extra ? ((count - 1) >> extra) + 1 : count;
        const uint32_t prefix = value >> extra;
        Encode(prefix, prefix + 1, high);
        if (extra) EncodeRaw(value & ((1u << extra) - 1u), extra);
    }

    int Tell() const { return total_ - ((int)nativeaudio::HighestBit(rng_) + 1); }

    OPUS_NOINLINE int TellFraction() const {
        const unsigned l = nativeaudio::HighestBit(rng_) + 1u;
        const unsigned r = rng_ >> (l - 16);
        const unsigned fraction = r >= 46341 ? (r >= 55110 ? (r >= 60098 ? 7 : 6) : (r >= 50536 ? 5 : 4))
                                             : (r >= 38968 ? (r >= 42496 ? 3 : 2) : (r >= 35734 ? 1 : 0));
        return total_ * 8 - (int)(l * 8 + fraction);
    }

    // Finalize the range stream and merge with the raw-bit tail into `targetBytes` appended to `out`.
    OPUS_NOINLINE bool Finish(size_t targetBytes, std::vector<uint8_t>& out) {
        unsigned l = 31u - nativeaudio::HighestBit(rng_);
        uint64_t msk = (uint64_t(1) << (31 - l)) - 1u;
        uint64_t end = (uint64_t(val_) + msk) & ~msk;
        if ((end | msk) >= uint64_t(val_) + rng_) {
            ++l;
            msk >>= 1;
            end = (uint64_t(val_) + msk) & ~msk;
        }
        for (int n = (int)l; n > 0; n -= 8) {
            CarryOut((int)(end >> 23));
            end = (end << 8) & 0x7FFFFFFFull;
        }
        if (rem_ > 0 || ext_ > 0) CarryOut(0);
        if (frontN_ + backN_ > targetBytes) return false;
        const size_t base = out.size();
        out.resize(base + targetBytes, 0);
        if (frontN_) memcpy(out.data() + base, front_, frontN_);
        for (size_t i = 0; i < backN_; ++i)
            out[base + targetBytes - 1 - i] |= back_[i];
        if (endBits_) {
            if (backN_ >= targetBytes) return false;
            out[base + targetBytes - 1 - backN_] |= (uint8_t)endWindow_;
        }
        return true;
    }

private:
    OPUS_NOINLINE void CarryOut(int c) {
        if (c != 0xFF) {
            const int carry = c >> 8;
            if (rem_ >= 0 && frontN_ < sizeof(front_)) front_[frontN_++] = (uint8_t)(rem_ + carry);
            if (ext_ > 0) {
                const uint8_t fill = carry ? 0x00 : 0xFF;
                const size_t n = std::min<size_t>((size_t)ext_, sizeof(front_) - frontN_);
                memset(front_ + frontN_, fill, n);
                frontN_ += n;
                ext_ = 0;
            }
            rem_ = c & 0xFF;
        } else {
            ++ext_;
        }
    }

    OPUS_NOINLINE void Normalize() {
        while (rng_ <= 0x800000u) {
            CarryOut((int)(val_ >> 23));
            val_ = (val_ << 8) & 0x7FFFFFFFu;
            rng_ <<= 8;
            total_ += 8;
        }
    }

    uint8_t front_[1280]{}, back_[1280]{};
    size_t frontN_ = 0, backN_ = 0;
    uint32_t val_ = 0, rng_ = 0x80000000u;
    int rem_ = -1, ext_ = 0, total_ = 33;
    uint64_t endWindow_ = 0;
    unsigned endBits_ = 0;
};

// Encodes a signed Laplace residual and clamps `value` to the representable range so
// encoder and decoder stay synchronized.
OPUS_NOINLINE void EncodeLaplace(RangeEncoder& range, int& value, unsigned zero, unsigned decay) {
    if (value == 0) {
        range.Encode(0, zero, 32768);
        return;
    }
    const bool positive = value > 0;
    const unsigned mag = (unsigned)(positive ? value : -value);
    unsigned low = zero;
    unsigned mass = ((32736 - zero) * (16384 - decay) >> 15) + 1;
    if (low + (positive ? mass : 0) >= 32768) {
        value = 0;
        range.Encode(0, zero, 32768);
        return;
    }
    unsigned cur = 1;
    while (cur < mag) {
        const unsigned nextLow = low + mass * 2;
        const unsigned nextMass = (((mass * 2 - 2) * decay) >> 15) + 1;
        if (nextLow + (positive ? nextMass : 0) >= 32768) break;
        low = nextLow;
        mass = nextMass;
        ++cur;
    }
    value = positive ? (int)cur : -(int)cur;
    if (positive) low += mass;
    range.Encode(low, std::min(32768u, low + mass), 32768);
}

// Exact inverse of OpusCelt's PulseVector: maps integer pulse vector y[0..n-1] (sum |y_i| = k)
// to its combinadic index in [0, V(n, k)).
OPUS_NOINLINE uint32_t EncodePulseVector(const PulseTable& table, int n, int k, const int* y) {
    if (n == 1) return y[0] < 0 ? 1u : 0u;
    if (k == 0) return 0u;
    if (k == 1) {
        for (int i = 0; i < n; ++i)
            if (y[i] != 0) return y[i] > 0 ? (uint32_t)i : (uint32_t)(2 * n - 1 - i);
        return 0u;
    }
    if (n == 2) {
        const int k1 = std::abs(y[1]);
        uint32_t idx = k1 ? (uint32_t)(2 * k1 - 1 + (y[1] < 0 ? 1 : 0)) : 0u;
        if (y[0] < 0) idx += (uint32_t)(2 * k + 1);
        return idx;
    }
    const int v = y[0];
    const int left = k - std::abs(v);
    uint32_t idx = table[n][left] + EncodePulseVector(table, n - 1, left, y + 1);
    if (v < 0) idx += table[n][k + 1];
    return idx;
}

// Fast PVQ search: project unit-norm vector x[0..n-1] onto the L1 sphere of radius k,
// maximizing the normalized correlation (x . y)^2 / (y . y).
OPUS_NOINLINE void SearchPvq(const float* x, int n, int k, int* y) {
    alignas(16) float absX[176];
    alignas(16) float y2p1[176];
    float sumAbs = 0.0f;
    for (int i = 0; i < n; ++i) {
        absX[i] = std::fabs(x[i]);
        sumAbs += absX[i];
    }
    if (sumAbs < 1e-15f) {
        std::fill_n(y, n, 0);
        y[0] = k;
        return;
    }
    int pulses = 0;
    float xy = 0.0f, yy = 0.0f;
    // Initial L1 projection when k is large enough to benefit from a warm start;
    // the 1+1e-6 denominator factor guarantees sum(floor(absX[i] * scale)) <= k.
    if (k > 1) {
        const float scale = (float)k / (sumAbs * (1.0f + 1e-6f));
        for (int i = 0; i < n; ++i) {
            const int q = (int)(absX[i] * scale);  // absX[i] >= 0, scale >= 0 -> trunc == floor
            y[i] = q;
            y2p1[i] = (float)(2 * q + 1);
            pulses += q;
            xy += absX[i] * (float)q;
            yy += (float)(q * q);
        }
    } else {
        std::fill_n(y, n, 0);
        std::fill_n(y2p1, n, 1.0f);
    }
    // Greedy pulse addition maximizing (x . y)^2 / (y . y), 4-wide SSE2 filtered scan.
    while (pulses < k) {
        int best = 0;
        float bestNum = -1.0f, bestDen = 1.0f;
        const __m128 vXy = _mm_set1_ps(xy);
        const __m128 vYy = _mm_set1_ps(yy);
        __m128 vBestNum = _mm_set1_ps(bestNum);
        __m128 vBestDen = _mm_set1_ps(bestDen);
        int i = 0;
        for (; i + 4 <= n; i += 4) {
            const __m128 nxy = _mm_add_ps(vXy, _mm_load_ps(absX + i));
            const __m128 num = _mm_mul_ps(nxy, nxy);
            const __m128 den = _mm_add_ps(vYy, _mm_load_ps(y2p1 + i));
            const int mask = _mm_movemask_ps(_mm_cmpgt_ps(_mm_mul_ps(num, vBestDen), _mm_mul_ps(vBestNum, den)));
            if (mask) {
                alignas(16) float nums[4], dens[4];
                _mm_store_ps(nums, num);
                _mm_store_ps(dens, den);
                for (int lane = 0; lane < 4; ++lane) {
                    if ((mask & (1 << lane)) && nums[lane] * bestDen > bestNum * dens[lane]) {
                        bestNum = nums[lane];
                        bestDen = dens[lane];
                        best = i + lane;
                    }
                }
                vBestNum = _mm_set1_ps(bestNum);
                vBestDen = _mm_set1_ps(bestDen);
            }
        }
        for (; i < n; ++i) {
            const float nxy = xy + absX[i];
            const float num = nxy * nxy;
            const float den = yy + y2p1[i];
            if (num * bestDen > bestNum * den) {
                bestNum = num;
                bestDen = den;
                best = i;
            }
        }
        xy += absX[best];
        yy += y2p1[best];
        ++y[best];
        y2p1[best] += 2.0f;
        ++pulses;
    }
    for (int i = 0; i < n; ++i)
        if (x[i] < 0.0f) y[i] = -y[i];
}

int PulseCost(const uint8_t* cache, int q) { return q ? cache[q] + 1 : 0; }

OPUS_NOINLINE int PulseIndex(const uint8_t* cache, int budget) {
    const int entries = cache[0];
    int cheaper = 0;
    while (cheaper < entries && PulseCost(cache, cheaper + 1) < budget) ++cheaper;
    if (cheaper == entries) return entries;
    return budget - PulseCost(cache, cheaper) <= PulseCost(cache, cheaper + 1) - budget ? cheaper : cheaper + 1;
}

inline double SumSquares(const float* v, int n) {
    __m128d s0 = _mm_setzero_pd(), s1 = _mm_setzero_pd();
    int i = 0;
    for (; i + 4 <= n; i += 4) {
        const __m128 f = _mm_loadu_ps(v + i);
        const __m128d d0 = _mm_cvtps_pd(f);
        const __m128d d1 = _mm_cvtps_pd(_mm_movehl_ps(f, f));
        s0 = _mm_add_pd(s0, _mm_mul_pd(d0, d0));
        s1 = _mm_add_pd(s1, _mm_mul_pd(d1, d1));
    }
    const __m128d sum = _mm_add_pd(s0, s1);
    double s = _mm_cvtsd_f64(_mm_add_sd(sum, _mm_unpackhi_pd(sum, sum)));
    for (; i < n; ++i) s += (double)v[i] * v[i];
    return s;
}

OPUS_NOINLINE float Norm(const float* v, int n) {
    return (float)std::sqrt(SumSquares(v, n));
}

OPUS_NOINLINE void Normalize(float* v, int n, float gain = 1.0f) {
    const float scale = gain / (float)std::sqrt(SumSquares(v, n) + 1e-20);
    const __m128 vs = _mm_set1_ps(scale);
    int i = 0;
    for (; i + 4 <= n; i += 4)
        _mm_storeu_ps(v + i, _mm_mul_ps(_mm_loadu_ps(v + i), vs));
    for (; i < n; ++i) v[i] *= scale;
}

}  // namespace

struct OpusEncoder::Impl {
    int channels = 2;
    int bitrate = 128;
    size_t targetPayloadBytes = 320;
    bool firstFrame = true;

    nativeaudio::Mdct mdct;
    std::array<float, kOverlap> window{};
    float preEmph[2]{};
    float overlap[2][kOverlap]{};
    float oldEnergy[2][kBands]{};
    RangeEncoder range;

    bool Init(int ch, int kbps) {
        if ((ch != 1 && ch != 2) || kbps < 32 || kbps > 510) return false;
        channels = ch;
        bitrate = kbps;
        // Target packet size (excluding TOC byte): kbps * 20 ms / 8 = kbps * 5 / 2,
        // clamped to RFC 6716's per-frame payload limit (1275 bytes).
        targetPayloadBytes = (size_t)std::clamp((kbps * 20) / 8, 24, 1275);
        mdct.Init(kFrameLen * 2);  // 1920 -> 960-point DCT-IV (AVX2/SSE2 accelerated)
        for (int i = 0; i < kOverlap; ++i) {
            const double s = std::sin(kPi * (i + 0.5) / 240.0);
            window[i] = (float)std::sin(kPi * 0.5 * s * s);
        }
        preEmph[0] = preEmph[1] = 0.0f;
        memset(overlap, 0, sizeof(overlap));
        for (int c = 0; c < 2; ++c) for (int i = 0; i < kBands; ++i) oldEnergy[c][i] = -28.0f;
        firstFrame = true;
        (void)nativeaudio::CeltPulseCounts();
        return true;
    }

    // Exact adjoint of OpusCelt's OverlapAdd + Dct: maps 1080 time samples (120 overlap + 960 new)
    // to 960 MDCT coefficients using the shared DCT-IV transform.
    OPUS_NOINLINE void ForwardMdct(const float* t, float* out) {
        float fold[kFrameLen];
        for (int i = 0; i < 60; ++i)
            fold[kFrameLen - 60 + i] = t[i] * window[i] - t[119 - i] * window[119 - i];
        for (int j = 60; j < kFrameLen - 60; ++j)
            fold[j] = -t[kFrameLen + 59 - j];
        for (int j = 0; j < 60; ++j)
            fold[j] = -t[kFrameLen + 59 - j] * window[60 + j] - t[kFrameLen + 60 + j] * window[59 - j];
        mdct.Dct(fold, out);
        const __m128 vs = _mm_set1_ps(2.0f / (float)kFrameLen);
        for (int i = 0; i < kFrameLen; i += 4)
            _mm_storeu_ps(out + i, _mm_mul_ps(_mm_loadu_ps(out + i), vs));
    }

    struct BandCtx {
        RangeEncoder& range;
        int band = 0;
        int intensity = 0;
        int remaining = 0;

        // Mirrors OpusCelt::Impl::Frame::Band for long blocks (blocks = 1, spread = 0, tf = 0).
        OPUS_NOINLINE void EncodeBand(float* x, float* y, int n, int budget, int mode, int level) {
            const bool stereo = y != nullptr;
            if (n == 1) {
                for (int ch = 0; ch < (stereo ? 2 : 1); ++ch) {
                    if (remaining >= 8) {
                        const bool neg = (ch ? y : x)[0] < 0.0f;
                        range.EncodeRaw(neg ? 1u : 0u, 1);
                        remaining -= 8;
                    }
                }
                return;
            }
            bool split = stereo;
            const int key = (mode + 1) * kBands + band;
            const uint8_t* cache = d::cache_bits50 + d::cache_index50[key];
            if (!stereo && mode >= 0 && n > 2 && budget > PulseCost(cache, cache[0]) + 11) {
                n /= 2;
                y = x + n;
                split = true;
                --mode;
            }
            if (split) {
                const int pulseCap = d::logN400[band] + mode * 8;
                const int offset = (pulseCap >> 1) - (stereo && n == 2 ? 16 : 4);
                const int degrees = 2 * n - 1 - int(stereo && n == 2);
                const int precision = std::min(std::min(budget - pulseCap - 32, (budget + degrees * offset) / degrees), 64);
                static constexpr int exponential[] = {16384, 17866, 19483, 21247, 23170, 25267, 27554, 30048};
                int steps = precision < 4 ? 1 : ((exponential[precision & 7] >> (14 - (precision >> 3))) + 1) / 2 * 2;
                if (stereo && band >= intensity) steps = 1;

                float midBuf[176], sideBuf[176];
                float* a = x;
                float* b = y;
                bool invert = false;
                if (stereo) {
                    if (steps == 1 && budget > 16 && remaining > 16) {
                        double dot = 0.0;
                        for (int i = 0; i < n; ++i) dot += (double)x[i] * y[i];
                        invert = dot < 0.0;
                        if (invert)
                            for (int i = 0; i < n; ++i) y[i] = -y[i];
                    }
                    for (int i = 0; i < n; ++i) {
                        midBuf[i] = 0.5f * (x[i] + y[i]);
                        sideBuf[i] = 0.5f * (y[i] - x[i]);
                    }
                    a = midBuf;
                    b = sideBuf;
                }

                const float na = Norm(a, n), nb = Norm(b, n);
                const int before = range.TellFraction();
                int theta = 0;
                if (steps > 1) {
                    const double angle = (na + nb > 1e-15f) ? std::atan2((double)nb, (double)na) : 0.0;
                    const int index = std::clamp((int)std::lround(angle * (2.0 / kPi) * steps), 0, steps);
                    if (stereo && n > 2) {
                        const unsigned half = (unsigned)(steps / 2);
                        const unsigned total = 4 * half + 3;
                        const unsigned pivot = 3 * (half + 1);
                        const unsigned sym = (unsigned)index;
                        const unsigned start = sym <= half ? sym * 3 : pivot + sym - half - 1;
                        range.Encode(start, start + (sym <= half ? 3u : 1u), total);
                    } else if (stereo) {
                        range.EncodeUniform((uint32_t)index, (uint32_t)(steps + 1));
                    } else {
                        const unsigned h = (unsigned)(steps / 2);
                        const unsigned total = (h + 1) * (h + 1);
                        const unsigned sym = (unsigned)index;
                        unsigned below, sz;
                        if (sym <= h) {
                            below = sym * (sym + 1) / 2;
                            sz = sym + 1;
                        } else {
                            const unsigned r = (unsigned)steps + 1 - sym;
                            below = total - r * (r + 1) / 2;
                            sz = r;
                        }
                        range.Encode(below, below + sz, total);
                    }
                    theta = index * 16384 / steps;
                } else if (stereo && budget > 16 && remaining > 16) {
                    range.EncodeBit(invert, 2);
                }
                const int cost = range.TellFraction() - before;
                budget -= cost;
                remaining -= cost;

                int imid, iside, delta;
                if (!theta) { imid = 32767; iside = 0; delta = -16384; }
                else if (theta == 16384) { imid = 0; iside = 32767; delta = 16384; }
                else {
                    imid = nativeaudio::CeltCosine(theta);
                    iside = nativeaudio::CeltCosine(16384 - theta);
                    delta = RoundedProduct((n - 1) * 128, nativeaudio::CeltLogTan(iside, imid));
                }

                if (stereo && n == 2) {
                    const int sideBits = theta && theta != 16384 ? 8 : 0;
                    remaining -= sideBits;
                    const bool swapped = theta > 8192;
                    float* major = swapped ? b : a;
                    float* minor = swapped ? a : b;
                    if (sideBits) {
                        // Decoder sets minor = {-sign * major[1], sign * major[0]}; pick sign
                        // maximizing correlation with the true minor vector.
                        const float corr = -major[1] * minor[0] + major[0] * minor[1];
                        range.EncodeRaw(corr < 0.0f ? 1u : 0u, 1);
                    }
                    Normalize(major, n);
                    EncodeBand(major, nullptr, n, budget - sideBits, mode, level);
                } else {
                    int left = std::clamp((budget - delta) / 2, 0, std::max(0, budget));
                    int right = budget - left;
                    const int childLevel = stereo ? 0 : level + 1;
                    Normalize(a, n);
                    Normalize(b, n);
                    const int saved = remaining;
                    if (left >= right) {
                        EncodeBand(a, nullptr, n, left, mode, childLevel);
                        const int spare = left - (saved - remaining);
                        if (spare > 24 && theta) right += spare - 24;
                        EncodeBand(b, nullptr, n, right, mode, childLevel);
                    } else {
                        EncodeBand(b, nullptr, n, right, mode, childLevel);
                        const int spare = right - (saved - remaining);
                        if (spare > 24 && theta != 16384) left += spare - 24;
                        EncodeBand(a, nullptr, n, left, mode, childLevel);
                    }
                }
            } else {
                int q = PulseIndex(cache, budget);
                int cost = PulseCost(cache, q);
                remaining -= cost;
                while (q && remaining < 0) {
                    remaining += cost;
                    cost = PulseCost(cache, --q);
                    remaining -= cost;
                }
                if (q) {
                    const int k = q < 8 ? q : (8 + (q & 7)) << ((q >> 3) - 1);
                    if (k == 1) {
                        int best = 0;
                        float bestAbs = std::fabs(x[0]);
                        for (int i = 1; i < n; ++i) {
                            const float a = std::fabs(x[i]);
                            if (a > bestAbs) { bestAbs = a; best = i; }
                        }
                        const uint32_t idx = x[best] >= 0.0f ? (uint32_t)best : (uint32_t)(2 * n - 1 - best);
                        range.EncodeUniform(idx, (uint32_t)(2 * n));
                    } else {
                        const auto& table = nativeaudio::CeltPulseCounts();
                        const uint32_t total = (uint32_t)(uint64_t(table[n][k]) + table[n][k + 1]);
                        int yPulses[176];
                        SearchPvq(x, n, k, yPulses);
                        const uint32_t idx = EncodePulseVector(table, n, k, yPulses);
                        range.EncodeUniform(idx, total);
                    }
                }
            }
        }
    };

    bool EncodeFrame(const float* const* in, std::vector<uint8_t>& packet) {
        // 1. Pre-emphasis and forward MDCT for each channel.
        float spectrum[2][kFrameLen];
        float timeBuf[kOverlap + kFrameLen];
        double frameEnergy = 0.0;
        for (int ch = 0; ch < channels; ++ch) {
            memcpy(timeBuf, overlap[ch], kOverlap * sizeof(float));
            float prev = preEmph[ch];
            const float* src = in[ch];
            for (int i = 0; i < kFrameLen; ++i) {
                const float v = nativeaudio::Finite(src[i]) ? std::clamp(src[i], -1.0f, 1.0f) * 32768.0f : 0.0f;
                const float e = v - kPreEmph * prev;
                prev = v;
                timeBuf[kOverlap + i] = e;
                frameEnergy += (double)e * e;
            }
            preEmph[ch] = prev;
            memcpy(overlap[ch], timeBuf + kFrameLen, kOverlap * sizeof(float));
            ForwardMdct(timeBuf, spectrum[ch]);
        }

        // 2. Per-band log2 energy and band normalization.
        constexpr int multiple = 1 << kLm;  // 8
        float trueEnergy[2][kBands]{};
        for (int ch = 0; ch < channels; ++ch) {
            for (int i = 0; i < kBands; ++i) {
                const int begin = d::bands[i] * multiple;
                const int width = Width(i) * multiple;
                const double sumSq = SumSquares(spectrum[ch] + begin, width);
                const double logE = sumSq > 1e-20 ? 0.5 * std::log2(sumSq) - d::means[i] / 16.0 : -28.0;
                trueEnergy[ch][i] = (float)std::clamp(logE, -28.0, 31.5);
                if (sumSq > 1e-20) {
                    const __m128 vInv = _mm_set1_ps((float)(1.0 / std::sqrt(sumSq)));
                    float* dst = spectrum[ch] + begin;
                    for (int j = 0; j < width; j += 4)
                        _mm_storeu_ps(dst + j, _mm_mul_ps(_mm_loadu_ps(dst + j), vInv));
                } else {
                    memset(spectrum[ch] + begin, 0, (size_t)width * sizeof(float));
                }
            }
        }

        // 3. Emit TOC byte (config 31 = CELT fullband 20 ms, code 0 = 1 frame).
        const uint8_t toc = (uint8_t)((31u << 3) | (channels == 2 ? 4u : 0u));
        packet.clear();
        packet.push_back(toc);

        // Pure silence shortcut: RFC 6716 silence flag (2-byte packet).
        if (frameEnergy < 1e-6 && !firstFrame) {
            bool quietPrev = true;
            for (int ch = 0; ch < channels; ++ch)
                for (int i = 0; i < kBands; ++i)
                    if (oldEnergy[ch][i] > -24.0f) quietPrev = false;
            if (quietPrev) {
                range.Reset();
                range.EncodeBit(true, 15);  // silence flag
                for (int c = 0; c < 2; ++c) for (int i = 0; i < kBands; ++i) oldEnergy[c][i] = -28.0f;
                return range.Finish(2, packet);
            }
        }

        const size_t payloadBytes = targetPayloadBytes;
        const int bits = (int)payloadBytes * 8;
        range.Reset();

        // Silence flag = false (range.Tell() == 1 right after init).
        range.EncodeBit(false, 15);
        // Post-filter flag = false (first == 0 and Tell() + 16 <= bits).
        if (range.Tell() + 16 <= bits) range.EncodeBit(false, 1);
        // Transient flag = false (lm == 3, long blocks).
        if (range.Tell() + 3 <= bits) range.EncodeBit(false, 3);

        // 4. Coarse energy coding: choose intra on the first frame or when inter-prediction
        // error is large (e.g. abrupt onset or scene change).
        static constexpr float kPred = 16384.0f / 32768.0f;  // prediction[3]
        static constexpr float kMem = 6554.0f / 32768.0f;    // memory[3]
        bool intra = firstFrame;
        if (!intra) {
            float interErr = 0.0f, intraErr = 0.0f;
            for (int ch = 0; ch < channels; ++ch) {
                float pInter = 0.0f, pIntra = 0.0f;
                for (int i = 0; i < kBands; ++i) {
                    const float e = trueEnergy[ch][i];
                    const float di = e - (kPred * std::max(-9.0f, oldEnergy[ch][i]) + pInter);
                    const float da = e - pIntra;
                    interErr += std::fabs(di);
                    intraErr += std::fabs(da);
                    pInter += (1.0f - kMem) * std::round(di);
                    pIntra += (1.0f - 4915.0f / 32768.0f) * std::round(da);
                }
            }
            intra = intraErr + 12.0f < interErr;
        }
        if (range.Tell() + 3 <= bits) range.EncodeBit(intra, 3);
        else intra = false;

        const float coeff = intra ? 0.0f : kPred;
        const float beta = intra ? 4915.0f / 32768.0f : kMem;
        const uint8_t* model = d::energyModels[kLm * 2 + unsigned(intra)];
        float energy[2][kBands]{};
        float coarseHistory[2]{};
        for (int i = 0; i < kBands; ++i) {
            for (int ch = 0; ch < channels; ++ch) {
                const float predicted = coeff * std::max(-9.0f, oldEnergy[ch][i]) + coarseHistory[ch];
                int q = (int)std::lround(trueEnergy[ch][i] - predicted);
                const int room = bits - range.Tell();
                if (room >= 15) {
                    EncodeLaplace(range, q, (unsigned)model[i * 2] << 7, (unsigned)model[i * 2 + 1] << 6);
                } else if (room >= 2) {
                    static constexpr uint8_t smallEnergy[] = {2, 1, 0};
                    q = std::clamp(q, -1, 1);
                    const unsigned sym = q == 0 ? 0u : (q < 0 ? 1u : 2u);
                    range.EncodeIcdf(sym, smallEnergy, 2);
                } else if (room >= 1) {
                    q = q < 0 ? -1 : 0;
                    range.EncodeBit(q < 0, 1);
                } else {
                    q = -1;
                }
                energy[ch][i] = predicted + (float)q;
                coarseHistory[ch] += (1.0f - beta) * (float)q;
            }
        }

        // 5. TF-change flags (all false = no change -> tf[i] = 0 for all bands).
        int logp = 4;
        const bool reserve = range.Tell() + logp + 1 <= bits;
        const int tfBudget = bits - int(reserve);
        for (int i = 0; i < kBands; ++i) {
            if (range.Tell() + logp <= tfBudget) range.EncodeBit(false, (unsigned)logp);
            logp = 5;
        }
        // d::tf[3][0] == 0 and d::tf[3][2] == 0, so decoder never reads `select` here.
        if (range.Tell() + 4 <= bits) range.EncodeIcdf(0, d::spread_icdf, 5);  // spread = 0 (no rotation)

        // 6. Band caps, dynamic boost (none) and allocation trim (neutral = 5).
        Bands caps{};
        for (int i = 0; i < kBands; ++i)
            caps[i] = (d::cache_caps50[(kLm * 2 + channels - 1) * kBands + i] + 64) * channels * (Width(i) << kLm) / 4;
        int total = bits * 8;
        for (int i = 0; i < kBands; ++i) {
            if (range.TellFraction() + 6 * 8 < total && 0 < caps[i]) range.EncodeBit(false, 6);
        }
        if (range.TellFraction() + 48 <= total) range.EncodeIcdf(5, d::trim_icdf, 7);

        const int available = bits * 8 - range.TellFraction() - 1;
        static constexpr Bands kZeroBoost{};
        const nativeaudio::CeltAllocCoder coder{
            [](void* p) { static_cast<RangeEncoder*>(p)->EncodeBit(true, 1); return true; },
            [](void* p, int n) { static_cast<RangeEncoder*>(p)->EncodeUniform((uint32_t)(n - 1), (uint32_t)n); return n - 1; },
            [](void* p) { static_cast<RangeEncoder*>(p)->EncodeBit(false, 1); return false; },
            &range,
        };
        const nativeaudio::CeltAllocation alloc =
            nativeaudio::CeltAllocate(coder, 0, kBands, channels, kLm, 5, available, kZeroBoost, caps);

        // 7. Fine energy refinement.
        for (int i = 0; i < kBands; ++i) {
            if (!alloc.fine[i]) continue;
            const int levels = 1 << alloc.fine[i];
            for (int ch = 0; ch < channels; ++ch) {
                const float err = trueEnergy[ch][i] - energy[ch][i] + 0.5f;
                const int q = std::clamp((int)std::floor(err * levels), 0, levels - 1);
                range.EncodeRaw((uint32_t)q, (unsigned)alloc.fine[i]);
                energy[ch][i] += ((float)q + 0.5f) / (float)levels - 0.5f;
            }
        }

        // 8. Per-band shape coding (PVQ + recursive splitting + mid/side stereo).
        BandCtx ctx{range, 0, alloc.intensity, 0};
        int balance = alloc.balance;
        for (int i = 0; i < kBands; ++i) {
            ctx.band = i;
            const int begin = d::bands[i] * multiple;
            const int width = Width(i) * multiple;
            const int tell = range.TellFraction();
            if (i != 0) balance -= tell;
            ctx.remaining = bits * 8 - tell - 1;
            int budget = 0;
            if (i < alloc.coded)
                budget = std::clamp(alloc.shape[i] + balance / std::min(3, alloc.coded - i), 0,
                                    std::max(0, std::min(16383, ctx.remaining + 1)));
            ctx.EncodeBand(spectrum[0] + begin, channels == 2 ? spectrum[1] + begin : nullptr, width, budget, kLm, 0);
            balance += alloc.shape[i] + tell;
        }

        // 9. Extra fine energy bits with any leftover room.
        int room = bits - range.Tell();
        for (int priority = 0; priority < 2; ++priority) {
            for (int i = 0; i < kBands && room >= channels; ++i) {
                if (alloc.fine[i] < 8 && alloc.priority[i] == priority) {
                    for (int ch = 0; ch < channels; ++ch) {
                        const uint32_t bit = trueEnergy[ch][i] >= energy[ch][i] ? 1u : 0u;
                        range.EncodeRaw(bit, 1);
                        energy[ch][i] += ((float)bit - 0.5f) / (float)(1 << (alloc.fine[i] + 1));
                    }
                    room -= channels;
                }
            }
        }

        for (int ch = 0; ch < channels; ++ch) memcpy(oldEnergy[ch], energy[ch], sizeof(energy[ch]));
        if (channels == 1) memcpy(oldEnergy[1], energy[0], sizeof(energy[0]));
        firstFrame = false;

        return range.Finish(payloadBytes, packet);
    }
};

OpusEncoder::OpusEncoder() : impl_(new Impl()) {}
OpusEncoder::~OpusEncoder() { delete impl_; }

bool OpusEncoder::Open(int channels, int bitrateKbps) {
    ready_ = impl_->Init(channels, bitrateKbps);
    if (ready_) channels_ = channels;
    return ready_;
}

bool OpusEncoder::Encode(const float* const* channelData, std::vector<uint8_t>& packet) {
    if (!ready_ || !channelData || !channelData[0] || (channels_ == 2 && !channelData[1])) return false;
    return impl_->EncodeFrame(channelData, packet);
}

}  // namespace cordinal::encode
