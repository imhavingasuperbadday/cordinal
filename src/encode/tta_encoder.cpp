// cordinal True Audio (TTA1) lossless encoder.
#include "tta_encoder.h"
#include "bitwriter.h"
#include "../cord_codec.h"

#include <algorithm>
#include <array>
#include <emmintrin.h>

namespace cordinal::encode {
namespace {

struct TtaRiceTables {
    std::array<uint32_t, 41> one{}, sixteen{};
    constexpr TtaRiceTables() {
        for (unsigned k = 0; k < 31; ++k) one[k] = 1u << k;
        for (unsigned k = 31; k < 40; ++k) one[k] = 0x80000000u;
        one[40] = 0xFFFFFFFFu;
        for (unsigned k = 0; k <= 36; ++k) sixteen[k] = one[k + 4];
    }
};
constexpr TtaRiceTables kRice;

inline int32_t WrapAdd(int32_t a, int32_t b) { return (int32_t)((uint32_t)a + (uint32_t)b); }
inline int32_t WrapSub(int32_t a, int32_t b) { return (int32_t)((uint32_t)a - (uint32_t)b); }
inline int32_t WrapNeg(int32_t a) { return (int32_t)(0u - (uint32_t)a); }

struct TtaChannel {
    int32_t qm[8]{}, dx[8]{}, dl[8]{}, error = 0, predictor = 0;
    uint32_t k0 = 10, k1 = 10, sum0 = 1u << 14, sum1 = 1u << 14;
};

// Inverse of TtaDecoder::Filter: turns filtered target `in` into the coded LMS residual while
// keeping qm/dx/dl/error bit-identical to the decoder.
__forceinline int32_t FilterEncode(TtaChannel& c, int32_t in, unsigned shift, uint32_t round) {
    const __m128i vUp = _mm_set1_epi32(-(int)(c.error > 0));
    const __m128i vDown = _mm_set1_epi32(-(int)(c.error < 0));
    const __m128i dx0 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(c.dx));
    const __m128i dx1 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(c.dx + 4));
    __m128i qm0 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(c.qm));
    __m128i qm1 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(c.qm + 4));
    qm0 = _mm_add_epi32(qm0, _mm_sub_epi32(_mm_and_si128(dx0, vUp), _mm_and_si128(dx0, vDown)));
    qm1 = _mm_add_epi32(qm1, _mm_sub_epi32(_mm_and_si128(dx1, vUp), _mm_and_si128(dx1, vDown)));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(c.qm), qm0);
    _mm_storeu_si128(reinterpret_cast<__m128i*>(c.qm + 4), qm1);

    const uint32_t* qm = reinterpret_cast<const uint32_t*>(c.qm);
    const uint32_t sum = round
        + ((uint32_t)c.dl[0] * qm[0] + (uint32_t)c.dl[1] * qm[1])
        + ((uint32_t)c.dl[2] * qm[2] + (uint32_t)c.dl[3] * qm[3])
        + ((uint32_t)c.dl[4] * qm[4] + (uint32_t)c.dl[5] * qm[5])
        + ((uint32_t)c.dl[6] * qm[6] + (uint32_t)c.dl[7] * qm[7]);

    _mm_storeu_si128(reinterpret_cast<__m128i*>(c.dx), _mm_loadu_si128(reinterpret_cast<const __m128i*>(c.dx + 1)));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(c.dl), _mm_loadu_si128(reinterpret_cast<const __m128i*>(c.dl + 1)));
    c.dx[4] = (c.dl[4] >> 30) | 1;
    c.dx[5] = ((c.dl[5] >> 30) | 2) & ~1;
    c.dx[6] = ((c.dl[6] >> 30) | 2) & ~1;
    c.dx[7] = ((c.dl[7] >> 30) | 4) & ~3;

    const int32_t residual = WrapSub(in, (int32_t)sum >> shift);
    c.error = residual;

    const int32_t d6 = WrapSub(in, c.dl[7]);
    const int32_t d5 = WrapAdd(WrapNeg(c.dl[6]), d6);
    c.dl[4] = WrapAdd(WrapNeg(c.dl[5]), d5);
    c.dl[5] = d5;
    c.dl[6] = d6;
    c.dl[7] = in;
    return residual;
}

__forceinline void EncodeResidual(TtaChannel& c, int32_t residual, LsbBitWriter& bw) {
    const uint32_t value = residual > 0 ? ((uint32_t)residual * 2u - 1u)
                                        : ((uint32_t)(0u - (uint32_t)residual) * 2u);
    const uint32_t thresh = kRice.one[c.k0];
    if (value < thresh) {
        bw.PutMasked((uint64_t)value << 1, c.k0 + 1u);
    } else {
        const uint32_t v1 = value - thresh;
        const uint32_t k = c.k1;
        const uint32_t unary = (k < 32 ? (v1 >> k) : 0u) + 1u;
        if (unary + 1u + k <= 32u) {
            const uint64_t rem = k ? (v1 & ((1ull << k) - 1u)) : 0ull;
            bw.PutMasked(((1ull << unary) - 1u) | (rem << (unary + 1u)), unary + 1u + k);
        } else {
            bw.PutUnaryOnes(unary);
            if (k) bw.Put(v1, k);
        }
        c.sum1 += v1 - (c.sum1 >> 4);
        if (c.k1 > 0 && c.sum1 < kRice.sixteen[c.k1]) --c.k1;
        else if (c.sum1 > kRice.sixteen[c.k1 + 1]) ++c.k1;
        if (c.k1 > 31) c.k1 = 31;
    }
    c.sum0 += value - (c.sum0 >> 4);
    if (c.k0 > 0 && c.sum0 < kRice.sixteen[c.k0]) --c.k0;
    else if (c.sum0 > kRice.sixteen[c.k0 + 1]) ++c.k0;
    if (c.k0 > 31) c.k0 = 31;
}

void PutLe(std::string& out, uint32_t v, unsigned bytes) {
    for (unsigned i = 0; i < bytes; ++i) out.push_back((char)((v >> (i * 8)) & 0xFFu));
}

}  // namespace

bool TtaEncoder::Supports(unsigned rate, unsigned channels, unsigned bits, uint64_t frames) {
    if (bits != 8 && bits != 16 && bits != 24) return false;
    if (!channels || channels > 8 || !rate || rate > 768000 || !frames || frames > UINT32_MAX) return false;
    const uint64_t spf = (uint64_t)rate * 256 / 245;
    if (!spf) return false;
    const uint64_t count = (frames + spf - 1) / spf;
    return count >= 1 && count <= (1u << 24);
}

TtaEncoder::TtaEncoder(unsigned rate, unsigned channels, unsigned bits, uint32_t totalFrames)
    : rate_(rate), channels_(channels), bits_(bits), totalFrames_(totalFrames),
      frameSamples_(FrameSamples(rate)),
      frameCount_(frameSamples_ ? (uint32_t)(((uint64_t)totalFrames + frameSamples_ - 1) / frameSamples_) : 0) {}

std::string TtaEncoder::Header() const {
    std::string h;
    h.reserve(22);
    h.append("TTA1", 4);
    PutLe(h, 1, 2);  // PCM format
    PutLe(h, channels_, 2);
    PutLe(h, bits_, 2);
    PutLe(h, rate_, 4);
    PutLe(h, totalFrames_, 4);
    const uint32_t crc = cord::Crc32(reinterpret_cast<const uint8_t*>(h.data()), 18);
    PutLe(h, crc, 4);
    return h;
}

std::string TtaEncoder::SeekTable(const std::vector<uint32_t>& frameSizes) const {
    std::string table;
    table.reserve(frameSizes.size() * 4 + 4);
    for (uint32_t s : frameSizes) PutLe(table, s, 4);
    const uint32_t crc = cord::Crc32(reinterpret_cast<const uint8_t*>(table.data()), table.size());
    PutLe(table, crc, 4);
    return table;
}

void TtaEncoder::EncodeFrame(const int32_t* pcm, uint32_t n, std::string& frame) {
    frame.clear();
    if (!n) return;
    const unsigned shift = bits_ == 16 ? 9u : 10u;
    const uint32_t round = 1u << (shift - 1);
    const unsigned predShift = bits_ == 8 ? 4u : 5u;

    std::array<TtaChannel, 8> state{};
    LsbBitWriter bw;
    bw.Reserve((size_t)n * channels_ * (bits_ / 8u) + 64);

    auto encodeSample = [&](TtaChannel& ch, int32_t sample) {
        const uint64_t prev = (uint64_t)(int64_t)ch.predictor;
        const int32_t pred = (int32_t)(((prev << predShift) - prev) >> predShift);
        const int32_t filtered = WrapSub(sample, pred);
        ch.predictor = sample;
        EncodeResidual(ch, FilterEncode(ch, filtered, shift, round), bw);
    };

    if (channels_ == 2) {
        for (uint32_t i = 0; i < n; ++i) {
            const int32_t l = pcm[(size_t)i * 2];
            const int32_t r = pcm[(size_t)i * 2 + 1];
            const int32_t diff = WrapSub(r, l);
            encodeSample(state[0], diff);
            encodeSample(state[1], WrapSub(r, diff / 2));
        }
    } else if (channels_ == 1) {
        for (uint32_t i = 0; i < n; ++i) encodeSample(state[0], pcm[i]);
    } else {
        int32_t vals[8]{};
        for (uint32_t i = 0; i < n; ++i) {
            const int32_t* src = pcm + (size_t)i * channels_;
            for (unsigned c = 0; c + 1 < channels_; ++c) vals[c] = WrapSub(src[c + 1], src[c]);
            vals[channels_ - 1] = WrapSub(src[channels_ - 1], vals[channels_ - 2] / 2);
            for (unsigned c = 0; c < channels_; ++c) encodeSample(state[c], vals[c]);
        }
    }

    const std::vector<uint8_t>& bytes = bw.BytesVector();
    frame.reserve(bytes.size() + 4);
    frame.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    const uint32_t crc = cord::Crc32(bytes.data(), bytes.size());
    PutLe(frame, crc, 4);
}

}  // namespace cordinal::encode
