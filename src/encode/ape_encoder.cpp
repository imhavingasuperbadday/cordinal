// cordinal Monkey's Audio (APE v3.99, Normal level 2000) lossless encoder.
#include "ape_encoder.h"
#include "../audio_bits.h"
#include "../cord_codec.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <emmintrin.h>

namespace cordinal::encode {
namespace {

constexpr uint16_t kNewerModel[22] = {
    0, 19578, 36160, 48417, 56323, 60899, 63265, 64435, 64971, 65232, 65351,
    65416, 65447, 65466, 65476, 65482, 65485, 65488, 65490, 65491, 65492, 65493
};

inline int Opposite(int64_t v) { return (v < 0) - (v > 0); }
inline int32_t Wrap(int64_t v) { return (int32_t)(uint32_t)v; }

void PutLe(std::string& out, uint64_t v, unsigned bytes) {
    for (unsigned i = 0; i < bytes; ++i) out.push_back((char)((v >> (i * 8)) & 0xFFu));
}

// Schindler range encoder matching ApeDecoder::Arithmetic bit-for-bit.
class RangeEncoder {
public:
    explicit RangeEncoder(std::vector<uint8_t>& out) : out_(out) {}

    void Normalize() {
        while (range_ <= 0x800000u) {
            if (low_ < (0xFFu << 23)) {
                out_.push_back((uint8_t)buffer_);
                for (; help_; --help_) out_.push_back(0xFF);
                buffer_ = (low_ >> 23) & 0xFFu;
            } else if (low_ & 0x80000000u) {
                out_.push_back((uint8_t)(buffer_ + 1u));
                for (; help_; --help_) out_.push_back(0x00);
                buffer_ = (low_ >> 23) & 0xFFu;
            } else {
                ++help_;
            }
            range_ <<= 8;
            low_ = (low_ << 8) & 0x7FFFFFFFu;
        }
    }

    void Symbol(unsigned sym) {
        Normalize();
        const uint32_t unit = range_ >> 16;
        uint32_t start, freq;
        if (sym < 21) {
            start = kNewerModel[sym];
            freq = kNewerModel[sym + 1] - start;
        } else {
            start = 65472u + sym;
            freq = 1u;
        }
        low_ += unit * start;
        range_ = unit * freq;
    }

    void Uniform(uint32_t sym, uint32_t count) {
        if (count <= 1) return;
        Normalize();
        const uint32_t unit = range_ / count;
        low_ += unit * sym;
        range_ = unit;
    }

    void Finish() {
        Normalize();
        const uint32_t tmp = (low_ >> 23) + 1u;
        if (tmp > 0xFFu) {
            out_.push_back((uint8_t)(buffer_ + 1u));
            for (; help_; --help_) out_.push_back(0x00);
        } else {
            out_.push_back((uint8_t)buffer_);
            for (; help_; --help_) out_.push_back(0xFF);
        }
        out_.push_back((uint8_t)(tmp & 0xFFu));
        out_.push_back(0);
        out_.push_back(0);
        out_.push_back(0);
        out_.push_back(0);
    }

private:
    std::vector<uint8_t>& out_;
    uint32_t low_ = 0;
    uint32_t range_ = 0x80000000u;
    uint32_t help_ = 0;
    uint32_t buffer_ = 0;
};

struct ResidualEncoder {
    uint32_t sum = 16384;

    void Write(RangeEncoder& r, int32_t residual) {
        const uint32_t value = residual > 0 ? ((uint32_t)residual * 2u - 1u)
                                            : ((uint32_t)(0u - (uint32_t)residual) * 2u);
        const uint32_t pivot = std::max(sum >> 5, 1u);
        const uint32_t overflow = value / pivot;
        const uint32_t remainder = value % pivot;
        if (overflow < 63u) {
            r.Symbol(overflow);
        } else {
            r.Symbol(63u);
            r.Uniform(overflow >> 16, 65536u);
            r.Uniform(overflow & 0xFFFFu, 65536u);
        }
        if (pivot < 65536u) {
            r.Uniform(remainder, pivot);
        } else {
            const unsigned extra = nativeaudio::HighestBit(pivot) - 15u;
            r.Uniform(remainder >> extra, (pivot >> extra) + 1u);
            r.Uniform(remainder & ((1u << extra) - 1u), 1u << extra);
        }
        sum += (value + 1u) / 2u - ((sum + 16u) >> 5);
    }
};

// Forward 16-tap adaptive FIR filter (v3.99 Normal, order=16, precision=11), SSE2 register-resident.
class alignas(16) ForwardFir {
public:
    static constexpr unsigned kOrder = 16;
    static constexpr unsigned kPrecision = 11;

    ForwardFir() {
        const __m128i z = _mm_setzero_si128();
        w0_ = w1_ = h0_ = h1_ = a0_ = a1_ = z;
    }

    int32_t Step(int32_t target) {
        __m128i prod = _mm_add_epi32(_mm_madd_epi16(w0_, h0_), _mm_madd_epi16(w1_, h1_));
        prod = _mm_add_epi32(prod, _mm_shuffle_epi32(prod, _MM_SHUFFLE(2, 3, 0, 1)));
        prod = _mm_add_epi32(prod, _mm_shuffle_epi32(prod, _MM_SHUFFLE(1, 0, 3, 2)));
        const int32_t dot = _mm_cvtsi128_si32(prod);
        constexpr int64_t kHalf = int64_t(1) << (kPrecision - 1);
        const int32_t residual = Wrap((int64_t)target - (((int64_t)dot + kHalf) >> kPrecision));
        // |adapt| <= 32, so branchless signed multiply by dir in {-1, 0, +1} is exact.
        const __m128i vDir = _mm_set1_epi16((short)Opposite(residual));
        w0_ = _mm_add_epi16(w0_, _mm_mullo_epi16(a0_, vDir));
        w1_ = _mm_add_epi16(w1_, _mm_mullo_epi16(a1_, vDir));
        // Shift history left by 1 and push clamped target.
        const int16_t hNew = (int16_t)std::clamp(target, -32768, 32767);
        h0_ = _mm_or_si128(_mm_srli_si128(h0_, 2), _mm_slli_si128(h1_, 14));
        h1_ = _mm_insert_epi16(_mm_srli_si128(h1_, 2), hNew, 7);
        // Shift adapt left by 1, push new adapt, and arithmetically halve lanes 7, 13, 14.
        const uint32_t mag = target < 0 ? (0u - (uint32_t)target) : (uint32_t)target;
        const unsigned scale = 8u << ((mag > (uint64_t)average_ * 3u) + (mag > average_ + average_ / 3u));
        const int16_t aNew = (int16_t)(Opposite(target) * (int)scale);
        average_ += (int32_t)(mag - average_) / 16;
        const int16_t a8 = (int16_t)_mm_extract_epi16(a1_, 0);
        a0_ = _mm_insert_epi16(_mm_srli_si128(a0_, 2), a8 >> 1, 7);
        const __m128i a1s = _mm_srli_si128(a1_, 2);
        const __m128i mask56 = _mm_set_epi16(0, -1, -1, 0, 0, 0, 0, 0);
        a1_ = _mm_or_si128(_mm_andnot_si128(mask56, a1s), _mm_and_si128(mask56, _mm_srai_epi16(a1s, 1)));
        a1_ = _mm_insert_epi16(a1_, aNew, 7);
        return residual;
    }

private:
    __m128i w0_, w1_, h0_, h1_, a0_, a1_;
    uint32_t average_ = 0;
};

// Forward adaptive predictor (exact inverse of ApeDecoder::Predictor::Apply).
struct ForwardPredictor {
    struct Lane {
        int64_t previous = 0, output = 0, previousSelf = 0, previousOther = 0, previousCross = 0;
        std::array<int64_t, 3> selfDiff{};
        std::array<int64_t, 4> crossDiff{};
        std::array<int64_t, 4> a{360, 317, -109, 98};
        std::array<int64_t, 5> b{};
    } lane[2];

    template <unsigned Channel, bool Mono, bool Wide>
    int32_t Step(int32_t target) {
        Lane& p = lane[Channel];
        const int64_t s0 = p.previous;
        const int64_t s1 = p.previous - p.previousSelf;
        const int64_t s2 = p.selfDiff[0];
        const int64_t s3 = p.selfDiff[1];
        const int64_t selfPred = s0 * p.a[0] + s1 * p.a[1] + s2 * p.a[2] + s3 * p.a[3];
        int64_t crossVal = 0, c1 = 0, predicted = 0;
        if constexpr (Mono) {
            predicted = Wrap(selfPred) >> 10;
        } else {
            crossVal = lane[1 - Channel].output - ((p.previousOther * 31) >> 5);
            c1 = crossVal - p.previousCross;
            const int64_t crossPred = crossVal * p.b[0] + c1 * p.b[1] + p.crossDiff[0] * p.b[2] +
                                      p.crossDiff[1] * p.b[3] + p.crossDiff[2] * p.b[4];
            if constexpr (!Wide) predicted = Wrap(Wrap(selfPred) + (int64_t)(Wrap(crossPred) >> 1)) >> 10;
            else predicted = (selfPred + (crossPred >> 1)) >> 10;
        }
        const int64_t current = (int64_t)target - ((p.output * 31) >> 5);
        const int32_t residual = Wrap(current - predicted);
        const int sign = Opposite(residual);
        if constexpr (!Mono) {
            p.b[0] += Opposite(crossVal) * sign;
            p.b[1] += Opposite(c1) * sign;
            p.b[2] += Opposite(p.crossDiff[0]) * sign;
            p.b[3] += Opposite(p.crossDiff[1]) * sign;
            p.b[4] += Opposite(p.crossDiff[2]) * sign;
        }
        const int64_t reconCurrent = (Mono || !Wide) ? Wrap((int64_t)residual + predicted) : ((int64_t)residual + predicted);
        p.a[0] += Opposite(s0) * sign;
        p.a[1] += Opposite(s1) * sign;
        p.a[2] += Opposite(s2) * sign;
        p.a[3] += Opposite(s3) * sign;
        p.previousSelf = p.previous;
        p.previous = reconCurrent;
        p.output = reconCurrent + ((p.output * 31) >> 5);
        p.selfDiff[2] = p.selfDiff[1];
        p.selfDiff[1] = p.selfDiff[0];
        p.selfDiff[0] = s1;
        if constexpr (!Mono) {
            p.previousCross = crossVal;
            p.previousOther = lane[1 - Channel].output;
            p.crossDiff[3] = p.crossDiff[2];
            p.crossDiff[2] = p.crossDiff[1];
            p.crossDiff[1] = p.crossDiff[0];
            p.crossDiff[0] = c1;
        }
        return residual;
    }
};

}  // namespace

bool ApeEncoder::Supports(unsigned rate, unsigned channels, unsigned bits, uint64_t frames) {
    if ((bits != 8 && bits != 16 && bits != 24) || (channels != 1 && channels != 2) ||
        !rate || rate > 768000 || !frames)
        return false;
    const uint64_t fc = (frames + kBlocksPerFrame - 1) / kBlocksPerFrame;
    return fc >= 1 && fc <= 8000000;
}

ApeEncoder::ApeEncoder(unsigned rate, unsigned channels, unsigned bits, uint64_t totalFrames)
    : rate_(rate), channels_(channels), bits_(bits), totalFrames_(totalFrames),
      frameCount_((uint32_t)((totalFrames + kBlocksPerFrame - 1) / kBlocksPerFrame)),
      finalFrameBlocks_((uint32_t)(totalFrames - (uint64_t)(frameCount_ - 1) * kBlocksPerFrame)) {}

std::string ApeEncoder::Header(const std::vector<uint32_t>& frameOffsets, uint64_t totalAudioBytes) const {
    std::string h;
    h.reserve(PrefixBytes());
    // APE_DESCRIPTOR (52 bytes)
    h.append("MAC ", 4);
    PutLe(h, kVersion, 2);
    PutLe(h, 0, 2);  // padding
    PutLe(h, 52, 4);  // descriptor bytes
    PutLe(h, 24, 4);  // header bytes
    PutLe(h, (uint64_t)frameCount_ * 4, 4);  // seek table bytes
    PutLe(h, 0, 4);  // wav header data bytes
    PutLe(h, totalAudioBytes, 8);  // 64-bit audio bytes (lo32 + hi32)
    PutLe(h, 0, 4);  // terminating data bytes
    h.append(16, '\0');  // file MD5 (unused)
    // APE_HEADER (24 bytes)
    PutLe(h, kCompressionLevel, 2);
    PutLe(h, 0, 2);  // format flags
    PutLe(h, kBlocksPerFrame, 4);
    PutLe(h, finalFrameBlocks_, 4);
    PutLe(h, frameCount_, 4);
    PutLe(h, bits_, 2);
    PutLe(h, channels_, 2);
    PutLe(h, rate_, 4);
    // Seek table
    for (uint32_t off : frameOffsets) PutLe(h, off, 4);
    return h;
}

void ApeEncoder::EncodeFrame(const int32_t* pcm, uint32_t n, std::string& out) {
    out.clear();
    if (!n) return;

    // Compute frame PCM CRC-32 over little-endian raw PCM bytes (8-bit unsigned, 16/24-bit signed).
    const unsigned width = bits_ / 8;
    const uint32_t bias = bits_ == 8 ? 128u : 0u;
    uint32_t crc = 0xFFFFFFFFu;
    uint8_t packBuf[2048 * 6];
    int32_t orAll = 0;
    for (uint32_t base = 0; base < n; base += 2048) {
        const uint32_t chunk = std::min<uint32_t>(2048, n - base);
        const int32_t* src = pcm + (size_t)base * channels_;
        const uint32_t count = chunk * channels_;
        size_t pos = 0;
        if (width == 2) {
            for (uint32_t i = 0; i < count; ++i) {
                const int32_t s = src[i];
                orAll |= s;
                packBuf[pos] = (uint8_t)s;
                packBuf[pos + 1] = (uint8_t)(s >> 8);
                pos += 2;
            }
        } else if (width == 3) {
            for (uint32_t i = 0; i < count; ++i) {
                const int32_t s = src[i];
                orAll |= s;
                packBuf[pos] = (uint8_t)s;
                packBuf[pos + 1] = (uint8_t)(s >> 8);
                packBuf[pos + 2] = (uint8_t)(s >> 16);
                pos += 3;
            }
        } else {
            for (uint32_t i = 0; i < count; ++i) {
                const int32_t s = src[i];
                orAll |= s;
                packBuf[pos++] = (uint8_t)((uint32_t)s + bias);
            }
        }
        crc = cord::Crc32Update(crc, packBuf, pos);
    }
    const bool allZero = (orAll == 0);
    const uint32_t storedCrc = (~crc) >> 1;

    std::vector<uint8_t> logical;
    if (!allZero) logical.reserve((size_t)n * channels_ * width / 2 + 128);
    auto putWord = [&](uint32_t w) {
        logical.push_back((uint8_t)(w >> 24));
        logical.push_back((uint8_t)(w >> 16));
        logical.push_back((uint8_t)(w >> 8));
        logical.push_back((uint8_t)w);
    };

    if (allZero) {
        putWord(storedCrc | 0x80000000u);
        putWord(channels_ == 1 ? 1u : 3u);
    } else {
        putWord(storedCrc);
        RangeEncoder range(logical);
        ResidualEncoder resEnc[2];
        ForwardPredictor pred;
        ForwardFir fir[2];

        if (channels_ == 1) {
            for (uint32_t i = 0; i < n; ++i) {
                const int32_t p = pred.Step<0, true, false>(pcm[i]);
                const int32_t f = fir[0].Step(p);
                resEnc[0].Write(range, f);
            }
        } else if (bits_ == 24) {
            for (uint32_t i = 0; i < n; ++i) {
                const int32_t L = pcm[(size_t)i * 2];
                const int32_t R = pcm[(size_t)i * 2 + 1];
                const int32_t Y = Wrap((int64_t)R - (int64_t)L);
                const int32_t X = Wrap((int64_t)L + (int64_t)(Y / 2));
                const int32_t p0 = pred.Step<0, false, true>(Y);
                const int32_t p1 = pred.Step<1, false, true>(X);
                const int32_t f0 = fir[0].Step(p0);
                const int32_t f1 = fir[1].Step(p1);
                resEnc[0].Write(range, f0);
                resEnc[1].Write(range, f1);
            }
        } else {
            for (uint32_t i = 0; i < n; ++i) {
                const int32_t L = pcm[(size_t)i * 2];
                const int32_t R = pcm[(size_t)i * 2 + 1];
                const int32_t Y = Wrap((int64_t)R - (int64_t)L);
                const int32_t X = Wrap((int64_t)L + (int64_t)(Y / 2));
                const int32_t p0 = pred.Step<0, false, false>(Y);
                const int32_t p1 = pred.Step<1, false, false>(X);
                const int32_t f0 = fir[0].Step(p0);
                const int32_t f1 = fir[1].Step(p1);
                resEnc[0].Write(range, f0);
                resEnc[1].Write(range, f1);
            }
        }
        range.Finish();
    }

    // Pad to 4-byte boundary and swap each 4-byte DWORD into APE's wire byte order.
    while (logical.size() & 3) logical.push_back(0);
    out.resize(logical.size());
    for (size_t i = 0; i < logical.size(); i += 4) {
        out[i + 0] = (char)logical[i + 3];
        out[i + 1] = (char)logical[i + 2];
        out[i + 2] = (char)logical[i + 1];
        out[i + 3] = (char)logical[i + 0];
    }
}

}  // namespace cordinal::encode
