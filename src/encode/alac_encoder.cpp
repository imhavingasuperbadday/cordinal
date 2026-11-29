// cordinal ALAC (Apple Lossless) encoder.
#include "alac_encoder.h"
#include "bitwriter.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>

namespace cordinal::encode {
namespace {

constexpr unsigned kShift = 9;
constexpr unsigned kFactor = 4;  // historyWeight * factor / 4 == 40
constexpr unsigned kOrder = 4;   // fast, hits AlacDecoder's specialized RestoreOrder<4>

inline int Sign(int64_t x) { return (x > 0) - (x < 0); }
inline int64_t Wrap(int64_t x, unsigned bits) { return int64_t(uint64_t(x) << (64 - bits)) >> (64 - bits); }
inline unsigned Log2Floor(uint32_t x) { return x ? (unsigned)(31 - std::countl_zero(x)) : 0u; }

void PutGolomb(BitWriter& bw, uint64_t value, unsigned k, unsigned escape, uint32_t divisor) {
    if (k == 1 && divisor == 1) {
        if (value < 9) {
            bw.Put((1u << (unsigned)value) - 1u, (unsigned)value);
            bw.Put(0, 1);
        } else {
            bw.Put(0x1FFu, 9);
            bw.Put((uint32_t)value, escape);
        }
        return;
    }
    const uint64_t prefix = value / divisor;
    const uint32_t rem = (uint32_t)(value % divisor);
    if (prefix >= 9) {
        bw.Put(0x1FFu, 9);
        bw.Put((uint32_t)value, escape);
        return;
    }
    bw.Put((1u << (unsigned)prefix) - 1u, (unsigned)prefix);
    bw.Put(0, 1);
    if (rem == 0) bw.Put(0, k - 1);
    else bw.Put(rem + 1u, k);
}

// Levinson-Durbin LPC estimate for initializing ALAC's adaptive predictor.
void InitCoefs(const int64_t* x, uint32_t n, unsigned order, unsigned shift, int16_t* coefs) {
    memset(coefs, 0, order * sizeof(int16_t));
    if (n <= order + 4) return;
    double r[13]{};
    const uint32_t limit = std::min<uint32_t>(n, 1024);
    for (unsigned lag = 0; lag <= order; ++lag) {
        double sum = 0;
        for (uint32_t i = lag; i < limit; ++i) sum += (double)x[i] * (double)x[i - lag];
        r[lag] = sum;
    }
    if (!(r[0] > 0.0)) return;
    double a[13]{}, prev[13]{};
    double err = r[0];
    for (unsigned k = 1; k <= order; ++k) {
        double acc = r[k];
        for (unsigned j = 1; j < k; ++j) acc -= prev[j] * r[k - j];
        double rc = acc / err;
        if (!std::isfinite(rc) || std::fabs(rc) >= 0.995) break;
        a[k] = rc;
        for (unsigned j = 1; j < k; ++j) a[j] = prev[j] - rc * prev[k - j];
        err *= (1.0 - rc * rc);
        memcpy(prev, a, sizeof(a));
        if (!(err > 0.0)) break;
    }
    const double scale = (double)(1u << shift);
    for (unsigned j = 0; j < order; ++j) {
        const long long v = std::llround(prev[j + 1] * scale);
        coefs[j] = (int16_t)std::clamp<long long>(v, -32768, 32767);
    }
}

// Forward adaptive predictor matching AlacDecoder::Predictor::RestoreOrder bit-for-bit.
template <bool Wide>
void PredictChannel(const int64_t* x, uint32_t n, unsigned width, unsigned order, unsigned shift,
                    const int16_t* initCoefs, int64_t* res) {
    if (!n) return;
    res[0] = x[0];
    if (!order) {
        for (uint32_t i = 1; i < n; ++i) res[i] = x[i];
        return;
    }
    int16_t coef[31]{};
    memcpy(coef, initCoefs, order * sizeof(int16_t));
    const int64_t rounding = shift ? (int64_t(1) << (shift - 1)) : 0;
    const uint32_t warm = std::min(n, order + 1);
    for (uint32_t i = 1; i < warm; ++i) res[i] = Wrap(x[i] - x[i - 1], width);
    const bool narrowPred = (width + shift <= 32);
    for (uint32_t i = order + 1; i < n; ++i) {
        const int64_t base = x[i - order - 1];
        int64_t prediction = rounding;
        if (narrowPred) {
            uint32_t sum = (uint32_t)prediction;
            for (unsigned j = 0; j < order; ++j)
                sum += (uint32_t)coef[j] * ((uint32_t)x[i - j - 1] - (uint32_t)base);
            prediction = (int32_t)sum;
        } else {
            for (unsigned j = 0; j < order; ++j) prediction += (int64_t)coef[j] * (x[i - j - 1] - base);
        }
        const int64_t r = Wrap(x[i] - (base + (prediction >> shift)), width);
        res[i] = r;
        const int direction = Sign(r);
        using Adaptive = std::conditional_t<Wide, int64_t, int32_t>;
        Adaptive remaining = (Adaptive)(r * direction);
        for (unsigned j = order; direction && j-- && remaining > 0;) {
            const Adaptive diff = (Adaptive)(base - x[i - j - 1]);
            const int adj = Sign(diff) * direction;
            coef[j] = (int16_t)(coef[j] - adj);
            remaining = (Adaptive)(remaining - direction * (Adaptive)(order - j) * ((adj * diff) >> shift));
        }
    }
}

void EncodeResiduals(BitWriter& bw, const int64_t* res, uint32_t n, unsigned width) {
    uint32_t mean = AlacEncoder::kInitialHistory;
    const uint32_t weight = AlacEncoder::kHistoryMult * kFactor / 4;
    const unsigned riceLimit = AlacEncoder::kKModifier;
    unsigned signOffset = 0;
    for (uint32_t i = 0; i < n;) {
        const unsigned k = std::min(Log2Floor((mean >> 9) + 3u), riceLimit);
        const int64_t s = res[i];
        const uint64_t v = s < 0 ? ((uint64_t)(-s) * 2u - 1u) : ((uint64_t)s * 2u);
        const uint64_t code = v - signOffset;
        PutGolomb(bw, code, k, width, (1u << k) - 1u);
        mean = code > 65535u ? 65535u : (uint32_t)(weight * v + mean - (((uint64_t)weight * mean) >> 9));
        signOffset = 0;
        ++i;
        if (mean < 128u && i < n) {
            const unsigned kRun = mean ? (7u - Log2Floor(mean) + ((mean + 16u) >> 6)) : 8u;
            uint32_t run = 0;
            while (i + run < n && run < 65535u && res[i + run] == 0) ++run;
            PutGolomb(bw, run, kRun, 16, ((1u << kRun) - 1u) & ((1u << riceLimit) - 1u));
            i += run;
            signOffset = run < 65535u ? 1u : 0u;
            mean = 0;
        }
    }
}

void EncodeElementCompressed(BitWriter& bw, unsigned tag, unsigned instance, unsigned bits, uint32_t n,
                             const int32_t* ch0, const int32_t* ch1, unsigned matrixShift, int matrixWeight) {
    const unsigned pair = tag == 1 ? 2u : 1u;
    const unsigned low = bits > 16 ? ((bits - 16 + 7) / 8) * 8 : 0u;  // 0 for 16b, 8 for 20/24b, 16 for 32b
    const unsigned extraBytes = low / 8;
    const bool partial = n != AlacEncoder::kFrameLength;

    bw.Put(tag, 3);
    bw.Put(instance, 4);
    bw.Put(0, 12);
    bw.Put(partial ? 1u : 0u, 1);
    bw.Put(extraBytes, 2);
    bw.Put(0, 1);  // compressed
    if (partial) bw.Put(n, 32);

    std::vector<int64_t> work[2];
    work[0].resize(n);
    if (pair == 2) work[1].resize(n);
    std::vector<uint32_t> lows;
    if (low) lows.resize((size_t)n * pair);
    const uint32_t lowMask = low ? ((1u << low) - 1u) : 0u;

    for (uint32_t i = 0; i < n; ++i) {
        if (low) {
            lows[(size_t)i * pair] = (uint32_t)ch0[i] & lowMask;
            work[0][i] = ch0[i] >> low;
            if (pair == 2) {
                lows[(size_t)i * pair + 1] = (uint32_t)ch1[i] & lowMask;
                work[1][i] = ch1[i] >> low;
            }
        } else {
            work[0][i] = ch0[i];
            if (pair == 2) work[1][i] = ch1[i];
        }
    }

    if (pair == 2 && matrixWeight != 0) {
        for (uint32_t i = 0; i < n; ++i) {
            const int64_t L = work[0][i], R = work[1][i];
            const int64_t diff = L - R;
            const int64_t mid = R + ((diff * matrixWeight) >> matrixShift);
            work[0][i] = mid;
            work[1][i] = diff;
        }
    }

    const unsigned width = bits - low + pair - 1;
    const unsigned order = n > kOrder + 8 ? kOrder : 0u;
    int16_t coefs[2][31]{};
    std::vector<int64_t> res[2];
    for (unsigned c = 0; c < pair; ++c) {
        res[c].resize(n);
        if (order) InitCoefs(work[c].data(), n, order, kShift, coefs[c]);
        if (bits > 24) PredictChannel<true>(work[c].data(), n, width, order, kShift, coefs[c], res[c].data());
        else PredictChannel<false>(work[c].data(), n, width, order, kShift, coefs[c], res[c].data());
    }

    bw.Put(matrixShift, 8);
    bw.Put((uint32_t)(uint8_t)(int8_t)matrixWeight, 8);
    for (unsigned c = 0; c < pair; ++c) {
        bw.Put(0, 4);       // mode 0
        bw.Put(kShift, 4);  // shift
        bw.Put(kFactor, 3); // quant/history factor
        bw.Put(order, 5);   // order
        for (unsigned j = 0; j < order; ++j) bw.Put((uint16_t)coefs[c][j], 16);
    }
    if (low) {
        for (uint32_t v : lows) bw.Put(v, low);
    }
    for (unsigned c = 0; c < pair; ++c) EncodeResiduals(bw, res[c].data(), n, width);
}

void EncodeElementRaw(BitWriter& bw, unsigned tag, unsigned instance, unsigned bits, uint32_t n,
                      const int32_t* ch0, const int32_t* ch1) {
    const unsigned pair = tag == 1 ? 2u : 1u;
    const bool partial = n != AlacEncoder::kFrameLength;
    bw.Put(tag, 3);
    bw.Put(instance, 4);
    bw.Put(0, 12);
    bw.Put(partial ? 1u : 0u, 1);
    bw.Put(0, 2);  // extraBytes must be 0 when raw
    bw.Put(1, 1);  // raw/uncompressed
    if (partial) bw.Put(n, 32);
    for (uint32_t i = 0; i < n; ++i) {
        bw.Put((uint32_t)ch0[i], bits);
        if (pair == 2) bw.Put((uint32_t)ch1[i], bits);
    }
}

void EncodeElementBest(BitWriter& out, unsigned tag, unsigned instance, unsigned bits, uint32_t n,
                       const int32_t* ch0, const int32_t* ch1) {
    const unsigned pair = tag == 1 ? 2u : 1u;
    BitWriter best;
    // Try mid/side (shift=1, weight=1: hits decoder's SSE2 fast path) and independent (shift=0, weight=0).
    if (pair == 2) {
        BitWriter ms, lr;
        EncodeElementCompressed(ms, tag, instance, bits, n, ch0, ch1, 1, 1);
        EncodeElementCompressed(lr, tag, instance, bits, n, ch0, ch1, 0, 0);
        best = ms.Bits() <= lr.Bits() ? std::move(ms) : std::move(lr);
    } else {
        EncodeElementCompressed(best, tag, instance, bits, n, ch0, ch1, 0, 0);
    }
    const size_t rawBits = 23u + (n != AlacEncoder::kFrameLength ? 32u : 0u) + (size_t)n * pair * bits;
    if (best.Bits() >= rawBits) {
        EncodeElementRaw(out, tag, instance, bits, n, ch0, ch1);
        return;
    }
    // Copy exact bits from `best` into `out` (avoiding byte alignment mid-frame).
    const size_t fullBytes = best.Bits() / 8;
    const unsigned remBits = (unsigned)(best.Bits() % 8);
    const std::vector<uint8_t> bytes = best.Finish();
    for (size_t i = 0; i < fullBytes; ++i) out.Put(bytes[i], 8);
    if (remBits) out.Put((uint32_t)(bytes[fullBytes] >> (8 - remBits)), remBits);
}

// Inverse of AlacDecoder's channel map: maps ALAC planar slot -> WAVE/FLAC input channel index.
constexpr uint8_t kWaveFromAlac[9][8] = {
    {},
    {0},                      // 1: C
    {0, 1},                   // 2: L, R
    {2, 0, 1},                // 3: C, L, R
    {2, 0, 1, 3},             // 4: C, L, R, Cs
    {2, 0, 1, 3, 4},          // 5: C, L, R, Ls, Rs
    {2, 0, 1, 4, 5, 3},       // 6: C, L, R, Ls, Rs, LFE
    {2, 0, 1, 4, 5, 6, 3},    // 7: C, L, R, Ls, Rs, Cs, LFE
    {2, 6, 7, 0, 1, 4, 5, 3}, // 8: C, Lc, Rc, L, R, Ls, Rs, LFE
};

struct ElemPlan { uint8_t tag, count; };
constexpr ElemPlan kElements[9][5] = {
    {},
    {{0, 1}},                                             // 1: SCE
    {{1, 2}},                                             // 2: CPE
    {{0, 1}, {1, 2}},                                     // 3: SCE, CPE
    {{0, 1}, {1, 2}, {0, 1}},                             // 4: SCE, CPE, SCE
    {{0, 1}, {1, 2}, {1, 2}},                             // 5: SCE, CPE, CPE
    {{0, 1}, {1, 2}, {1, 2}, {3, 1}},                     // 6: SCE, CPE, CPE, LFE
    {{0, 1}, {1, 2}, {1, 2}, {0, 1}, {3, 1}},             // 7: SCE, CPE, CPE, SCE, LFE
    {{0, 1}, {1, 2}, {1, 2}, {1, 2}, {3, 1}},             // 8: SCE, CPE, CPE, CPE, LFE
};

}  // namespace

bool AlacEncoder::Supports(unsigned rate, unsigned channels, unsigned bits, uint64_t frames) {
    return (bits == 16 || bits == 20 || bits == 24 || bits == 32) &&
           channels >= 1 && channels <= 8 && rate >= 1 && rate <= 384000 && frames > 0;
}

AlacEncoder::AlacEncoder(unsigned rate, unsigned channels, unsigned bits)
    : rate_(rate), channels_(channels), bits_(bits) {}

void AlacEncoder::EncodeFrame(const int32_t* pcm, uint32_t n, std::string& packet) {
    packet.clear();
    if (!n || n > kFrameLength) return;

    // Deinterleave WAVE/FLAC channels into ALAC element order.
    std::array<std::vector<int32_t>, 8> planar;
    for (unsigned c = 0; c < channels_; ++c) {
        planar[c].resize(n);
        const unsigned srcCh = kWaveFromAlac[channels_][c];
        for (uint32_t i = 0; i < n; ++i) planar[c][i] = pcm[(size_t)i * channels_ + srcCh];
    }

    BitWriter bw;
    unsigned ch = 0;
    unsigned inst[4]{};
    for (const auto& el : kElements[channels_]) {
        if (!el.count) break;
        const unsigned tag = el.tag;
        EncodeElementBest(bw, tag, inst[tag]++, bits_, n, planar[ch].data(),
                          el.count == 2 ? planar[ch + 1].data() : nullptr);
        ch += el.count;
    }
    bw.Put(7, 3);  // ID_END
    const std::vector<uint8_t> bytes = bw.Finish();
    packet.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    if (packet.size() > maxFrameBytes_) maxFrameBytes_ = (uint32_t)packet.size();
}

std::string AlacEncoder::SpecificConfig(uint32_t maxFrameBytes, uint32_t avgBitRate) const {
    std::string out;
    out.reserve(24);
    auto putBe = [&](uint32_t v, unsigned bytes) {
        for (int i = (int)bytes - 1; i >= 0; --i) out.push_back((char)((v >> (i * 8)) & 0xFF));
    };
    putBe(kFrameLength, 4);
    out.push_back(0);  // compatibleVersion
    out.push_back((char)bits_);
    out.push_back((char)kHistoryMult);
    out.push_back((char)kInitialHistory);
    out.push_back((char)kKModifier);
    out.push_back((char)channels_);
    putBe(255, 2);  // maxRun
    putBe(maxFrameBytes, 4);
    putBe(avgBitRate, 4);
    putBe(rate_, 4);
    return out;
}

}  // namespace cordinal::encode
