// cordinal ALAC (Apple Lossless) encoder.
#include "alac_encoder.h"
#include "../audio_bits.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace cordinal::encode {
namespace {

constexpr unsigned kShift = 9;
constexpr unsigned kFactor = 4;  // historyWeight * factor / 4 == 40
constexpr unsigned kOrder = 4;   // fast, hits AlacDecoder's specialized Restore4Narrow

inline int32_t Wrap(int32_t x, unsigned bits) { return int32_t(uint32_t(x) << (32 - bits)) >> (32 - bits); }

// Exact reciprocals ceil(2^32 / ((1<<k) - 1)) for k = 2..14; exact for every value < 9 * divisor.
constexpr uint32_t kGolombRecip[15] = {
    0u, 0u, 1431655766u, 613566757u, 286331154u, 138547333u, 68174085u, 33818641u,
    16843010u, 8405025u, 4198405u, 2098177u, 1048833u, 524353u, 262161u
};

// k is in 1..14. The unary prefix, stop bit and tail fit in one field, with no hardware divide.
__forceinline void PutGolomb(BitWriter& bw, uint32_t value, unsigned k, unsigned escape) {
    const uint32_t divisor = (1u << k) - 1u;
    if (value >= 9u * divisor) {
        bw.PutMasked((0x1FFull << escape) | value, 9u + escape);
        return;
    }
    uint32_t prefix, rem;
    if (k == 1u) {
        prefix = value;
        rem = 0u;
    } else {
        prefix = (uint32_t)((uint64_t(value) * kGolombRecip[k]) >> 32);
        rem = value - prefix * divisor;
    }
    const unsigned tail = k - (rem == 0u);
    bw.PutMasked((((1ull << prefix) - 1u) << (1u + tail)) | (rem ? rem + 1u : 0u), prefix + 1u + tail);
}

// Single-pass Levinson-Durbin LPC estimate for initializing ALAC's adaptive predictor.
void InitCoefs(const int32_t* x, uint32_t n, int16_t* coefs) {
    constexpr unsigned order = kOrder;
    double r0 = 0, r1 = 0, r2 = 0, r3 = 0, r4 = 0;
    const uint32_t limit = std::min<uint32_t>(n, 1024);
    for (uint32_t i = 0; i < std::min(limit, order); ++i) {
        const double v = (double)x[i];
        r0 += v * v;
        if (i >= 1) r1 += v * (double)x[i - 1];
        if (i >= 2) r2 += v * (double)x[i - 2];
        if (i >= 3) r3 += v * (double)x[i - 3];
    }
    double p1 = limit > 3 ? (double)x[3] : 0, p2 = limit > 2 ? (double)x[2] : 0,
           p3 = limit > 1 ? (double)x[1] : 0, p4 = limit > 0 ? (double)x[0] : 0;
    for (uint32_t i = order; i < limit; ++i) {
        const double v = (double)x[i];
        r0 += v * v; r1 += v * p1; r2 += v * p2; r3 += v * p3; r4 += v * p4;
        p4 = p3; p3 = p2; p2 = p1; p1 = v;
    }
    const double r[order + 1] = {r0, r1, r2, r3, r4};
    if (!(r[0] > 0.0)) return;
    double a[order + 1]{}, prev[order + 1]{};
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
    const double scale = (double)(1u << kShift);
    for (unsigned j = 0; j < order; ++j) {
        const long long v = std::llround(prev[j + 1] * scale);
        coefs[j] = (int16_t)std::clamp<long long>(v, -32768, 32767);
    }
}

// Low bytes are stored separately. Even a 32-bit input leaves at most
// 17 bits for prediction, including the side channel. Branchless register
// adaptation matches AlacDecoder::Restore4Narrow bit-for-bit.
void PredictChannel(const int32_t* x, uint32_t n, unsigned width, const int16_t* initCoefs, int32_t* res) {
    const unsigned widthShift = 32 - width;
    auto wrap32 = [widthShift](uint32_t v) -> int32_t { return (int32_t)(v << widthShift) >> widthShift; };
    res[0] = x[0];
    for (unsigned i = 1; i <= kOrder; ++i) res[i] = wrap32((uint32_t)x[i] - (uint32_t)x[i - 1]);
    int32_t c0 = initCoefs[0], c1 = initCoefs[1], c2 = initCoefs[2], c3 = initCoefs[3];
    int32_t base = x[0], s3 = x[1], s2 = x[2], s1 = x[3], s0 = x[4];
    constexpr uint32_t kRounding = 1u << (kShift - 1);
    constexpr int32_t kShiftMask = (1 << kShift) - 1;
    for (uint32_t i = kOrder + 1; i < n; ++i) {
        const int32_t cur = x[i];
        const int32_t d0 = (int32_t)((uint32_t)s0 - (uint32_t)base);
        const int32_t d1 = (int32_t)((uint32_t)s1 - (uint32_t)base);
        const int32_t d2 = (int32_t)((uint32_t)s2 - (uint32_t)base);
        const int32_t d3 = (int32_t)((uint32_t)s3 - (uint32_t)base);
        const uint32_t sum = kRounding + (uint32_t)c0 * (uint32_t)d0 + (uint32_t)c1 * (uint32_t)d1
                                       + (uint32_t)c2 * (uint32_t)d2 + (uint32_t)c3 * (uint32_t)d3;
        const int32_t r = wrap32((uint32_t)cur - (uint32_t)base - (uint32_t)((int32_t)sum >> kShift));
        res[i] = r;
        const int32_t neg = r >> 31;
        int32_t rem = (r ^ neg) - neg;
        const int32_t bias = neg & kShiftMask;
        auto adapt = [&](int32_t& c, int32_t d, int32_t dist) {
            const int32_t active = -(rem > 0);
            const int32_t sd = (d > 0) - (d < 0);
            c = (int16_t)(c + (((sd ^ neg) - neg) & active));
            const int32_t dn = d >> 31;
            const int32_t absd = (d ^ dn) - dn;
            rem -= dist * ((absd + bias) >> kShift);
        };
        adapt(c3, d3, 1); adapt(c2, d2, 2); adapt(c1, d1, 3); adapt(c0, d0, 4);
        base = s3; s3 = s2; s2 = s1; s1 = s0; s0 = cur;
    }
}

void EncodeResiduals(BitWriter& bw, const int32_t* res, uint32_t n, unsigned width) {
    uint32_t mean = AlacEncoder::kInitialHistory;
    constexpr uint32_t weight = AlacEncoder::kHistoryMult * kFactor / 4;
    constexpr unsigned riceLimit = AlacEncoder::kKModifier;
    unsigned signOffset = 0;
    for (uint32_t i = 0; i < n;) {
        const unsigned k = std::min(nativeaudio::HighestBit((mean >> 9) + 3u), riceLimit);
        const int32_t s = res[i];
        const uint32_t v = ((uint32_t)s << 1) ^ (uint32_t)(s >> 31);
        const uint32_t code = v - signOffset;
        PutGolomb(bw, code, k, width);
        mean = code > 65535u ? 65535u : (uint32_t)(weight * v + mean - ((weight * mean) >> 9));
        signOffset = 0;
        ++i;
        if (mean < 128u && i < n) {
            const unsigned kRun = mean ? (7u - nativeaudio::HighestBit(mean) + ((mean + 16u) >> 6)) : 8u;
            uint32_t run = 0;
            while (i + run < n && run < 65535u && res[i + run] == 0) ++run;
            PutGolomb(bw, run, kRun, 16);
            i += run;
            signOffset = run < 65535u ? 1u : 0u;
            mean = 0;
        }
    }
}

struct Element {
    unsigned tag, instance, bits, n, stride;
    const int32_t* left;
    const int32_t* right;

    void Header(BitWriter& bw, unsigned low, bool raw) const {
        const bool partial = n != AlacEncoder::kFrameLength;
        bw.Put(tag, 3);
        bw.Put(instance, 4);
        bw.Put(0, 12);
        bw.Put(partial, 1);
        bw.Put(low / 8, 2);
        bw.Put(raw, 1);
        if (partial) bw.Put(n, 32);
    }

    void Samples(BitWriter& bw, unsigned width) const {
        for (uint32_t i = 0; i < n; ++i) {
            bw.Put((uint32_t)left[i * stride], width);
            if (right) bw.Put((uint32_t)right[i * stride], width);
        }
    }

    void Compressed(BitWriter& bw, bool midSide, int32_t* work) const {
        const unsigned low = bits > 16 ? ((bits - 16 + 7) / 8) * 8 : 0;
        Header(bw, low, false);
        bw.Put(midSide, 8);  // matrix shift
        bw.Put(midSide, 8);  // matrix weight
        const unsigned count = right ? 2 : 1;
        const unsigned width = bits - low + count - 1;
        const unsigned order = n > kOrder + 8 ? kOrder : 0;
        int16_t coefs[2][kOrder]{};
        for (uint32_t i = 0; i < n; ++i) {
            const int32_t l = left[i * stride] >> low;
            const int32_t r = right ? right[i * stride] >> low : 0;
            work[i] = midSide ? (l + r) >> 1 : l;
            if (right) work[n + i] = midSide ? l - r : r;
        }
        for (unsigned c = 0; c < count; ++c) {
            if (order) InitCoefs(work + c * n, n, coefs[c]);
            bw.Put(0, 4);
            bw.Put(kShift, 4);
            bw.Put(kFactor, 3);
            bw.Put(order, 5);
            for (unsigned j = 0; j < order; ++j) bw.Put((uint16_t)coefs[c][j], 16);
        }
        if (low) Samples(bw, low);
        int32_t* residual = work + count * n;
        for (unsigned c = 0; c < count; ++c) {
            const int32_t* x = work + c * n;
            if (order) PredictChannel(x, n, width, coefs[c], residual);
            EncodeResiduals(bw, order ? residual : x, n, width);
        }
    }

    void Write(BitWriter& out, BitWriter& best, BitWriter& ms, int32_t* work) const {
        best.Clear();
        Compressed(best, false, work);
        BitWriter* chosen = &best;
        if (right) {
            ms.Clear();
            Compressed(ms, true, work);
            if (ms.Bits() <= best.Bits()) chosen = &ms;
        }
        const size_t rawBits = 23u + (n != AlacEncoder::kFrameLength ? 32u : 0u) + n * (right ? 2 : 1) * bits;
        if (chosen->Bits() >= rawBits) {
            Header(out, 0, true);
            Samples(out, bits);
        } else if (!out.Bits()) {
            std::swap(out, *chosen);
        } else {
            // Elements in a multichannel frame need not start on a byte boundary.
            const size_t totalBits = chosen->Bits();
            const size_t whole = totalBits / 8;
            const unsigned rem = (unsigned)(totalBits % 8);
            const auto& bytes = chosen->BytesVector();
            for (size_t i = 0; i < whole; ++i) out.PutMasked(bytes[i], 8);
            if (rem) out.PutMasked(bytes[whole] >> (8 - rem), rem);
        }
    }
};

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

    // Reuse the channel planes, residual plane and bit writers across every frame and trial.
    const size_t need = (size_t)(channels_ == 1 ? 2 : 3) * n;
    if (work_.size() < need) work_.resize(need);
    const size_t reserveBytes = (size_t)n * channels_ * (bits_ / 8) + 64;
    outBw_.Clear(); outBw_.Reserve(reserveBytes);
    bestBw_.Reserve(reserveBytes);
    trialBw_.Reserve(reserveBytes);
    const auto* map = kWaveFromAlac[channels_];
    unsigned ch = 0;
    unsigned inst[4]{};
    for (const auto& el : kElements[channels_]) {
        if (!el.count) break;
        const unsigned tag = el.tag;
        Element element{tag, inst[tag]++, bits_, n, channels_, pcm + map[ch],
                        el.count == 2 ? pcm + map[ch + 1] : nullptr};
        element.Write(outBw_, bestBw_, trialBw_, work_.data());
        ch += el.count;
    }
    outBw_.PutMasked(7, 3);  // ID_END
    const auto& bytes = outBw_.BytesVector();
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
