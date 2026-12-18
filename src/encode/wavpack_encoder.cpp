// cordinal WavPack 4/5 lossless PCM encoder.
#include "wavpack_encoder.h"
#include "bitwriter.h"
#include "../audio_bits.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <vector>

namespace cordinal::encode {
namespace {

constexpr uint32_t kFlagMono = 4u;
constexpr uint32_t kFlagJoint = 16u;
constexpr uint32_t kFlagExtended = 256u;
constexpr uint32_t kFlagInitial = 2048u;
constexpr uint32_t kFlagFinal = 4096u;
constexpr unsigned kRates[15] = {6000, 8000, 9600, 11025, 12000, 16000, 22050, 24000,
                                 32000, 44100, 48000, 64000, 88200, 96000, 192000};

__forceinline int32_t Product(int weight, int32_t value) {
    return (int32_t)((int64_t(weight) * value + 512) >> 10);
}

__forceinline void Adapt(int& weight, int32_t source, int32_t residual, unsigned step, bool clip) {
    const int direction = ((source ^ residual) >> 31) | 1;
    const int mask = -int(source != 0 && residual != 0);
    weight += (direction * (int)step) & mask;
    if (clip) weight = std::clamp(weight, -1024, 1024);
}

void PutLe(std::string& out, uint64_t v, unsigned bytes) {
    for (unsigned i = 0; i < bytes; ++i) out.push_back((char)((v >> (i * 8)) & 0xFFu));
}

void AppendSubBlock(std::string& out, uint8_t id, std::string_view data, bool padEvenAsOddFlag) {
    const bool odd = (data.size() & 1) != 0;
    const size_t padded = data.size() + (odd ? 1 : 0);
    const size_t words = padded / 2;
    uint8_t tag = id;
    if (odd && padEvenAsOddFlag) tag |= 0x40u;
    if (words <= 255) {
        out.push_back((char)tag);
        out.push_back((char)words);
    } else {
        out.push_back((char)(tag | 0x80u));
        out.push_back((char)(words & 0xFFu));
        out.push_back((char)((words >> 8) & 0xFFu));
        out.push_back((char)((words >> 16) & 0xFFu));
    }
    out.append(data.data(), data.size());
    if (odd) out.push_back('\0');
}

// Forward decorrelation pass (exact inverse of WavPackDecoder's Predict / Decorrelate).
void ForwardPass(int32_t* v, size_t frames, unsigned channels, int term, unsigned step) {
    if (term > 0 && term <= 8) {
        const size_t t = (size_t)term;
        size_t slot = 0;
        if (channels == 2) {
            int w0 = 0, w1 = 0;
            int32_t r0[8]{}, r1[8]{};
            for (size_t i = 0; i < frames; ++i) {
                const int32_t o0 = v[i * 2], o1 = v[i * 2 + 1];
                const int32_t s0 = r0[slot], s1 = r1[slot];
                const int32_t res0 = (int32_t)((uint32_t)o0 - (uint32_t)Product(w0, s0));
                const int32_t res1 = (int32_t)((uint32_t)o1 - (uint32_t)Product(w1, s1));
                v[i * 2] = res0;
                v[i * 2 + 1] = res1;
                Adapt(w0, s0, res0, step, false);
                Adapt(w1, s1, res1, step, false);
                r0[slot] = o0;
                r1[slot] = o1;
                if (++slot == t) slot = 0;
            }
        } else {
            int w0 = 0;
            int32_t r0[8]{};
            for (size_t i = 0; i < frames; ++i) {
                const int32_t o0 = v[i], s0 = r0[slot];
                const int32_t res0 = (int32_t)((uint32_t)o0 - (uint32_t)Product(w0, s0));
                v[i] = res0;
                Adapt(w0, s0, res0, step, false);
                r0[slot] = o0;
                if (++slot == t) slot = 0;
            }
        }
    } else if (term == 18) {
        if (channels == 2) {
            int w0 = 0, w1 = 0;
            int32_t l0 = 0, l1 = 0, b0 = 0, b1 = 0;
            for (size_t i = 0; i < frames; ++i) {
                const int32_t o0 = v[i * 2], o1 = v[i * 2 + 1];
                const int32_t s0 = (int32_t)((uint32_t)l0 + (uint32_t)((int32_t)((uint32_t)l0 - (uint32_t)b0) >> 1));
                const int32_t s1 = (int32_t)((uint32_t)l1 + (uint32_t)((int32_t)((uint32_t)l1 - (uint32_t)b1) >> 1));
                const int32_t res0 = (int32_t)((uint32_t)o0 - (uint32_t)Product(w0, s0));
                const int32_t res1 = (int32_t)((uint32_t)o1 - (uint32_t)Product(w1, s1));
                v[i * 2] = res0;
                v[i * 2 + 1] = res1;
                Adapt(w0, s0, res0, step, false);
                Adapt(w1, s1, res1, step, false);
                b0 = l0; l0 = o0;
                b1 = l1; l1 = o1;
            }
        } else {
            int w0 = 0;
            int32_t l0 = 0, b0 = 0;
            for (size_t i = 0; i < frames; ++i) {
                const int32_t o0 = v[i];
                const int32_t s0 = (int32_t)((uint32_t)l0 + (uint32_t)((int32_t)((uint32_t)l0 - (uint32_t)b0) >> 1));
                const int32_t res0 = (int32_t)((uint32_t)o0 - (uint32_t)Product(w0, s0));
                v[i] = res0;
                Adapt(w0, s0, res0, step, false);
                b0 = l0; l0 = o0;
            }
        }
    } else if (term == -1 && channels == 2) {
        int w0 = 0, w1 = 0;
        int32_t m0 = 0;
        for (size_t i = 0; i < frames; ++i) {
            const int32_t left = v[i * 2];
            const int32_t right = v[i * 2 + 1];
            const int32_t r0 = (int32_t)((uint32_t)left - (uint32_t)Product(w0, m0));
            Adapt(w0, m0, r0, step, true);
            const int32_t r1 = (int32_t)((uint32_t)right - (uint32_t)Product(w1, left));
            Adapt(w1, left, r1, step, true);
            v[i * 2] = r0;
            v[i * 2 + 1] = r1;
            m0 = right;
        }
    }
}

void PutVariable(LsbBitWriter& bw, uint32_t v) {
    if (v < 2) {
        bw.PutUnaryOnes(v);
        return;
    }
    const unsigned width = nativeaudio::BitWidth32(v);
    bw.PutUnaryOnes(width);
    bw.Put(v & ((1u << (width - 1)) - 1u), width - 1);
}

__forceinline void PutOnes(LsbBitWriter& bw, uint32_t ones) {
    if (ones < 16) {
        bw.PutUnaryOnes(ones);
    } else {
        bw.PutUnaryOnes(16);
        PutVariable(bw, ones - 16);
    }
}

__forceinline void PutTruncatedWithSign(LsbBitWriter& bw, uint32_t value, uint32_t maximum, uint32_t sign) {
    if (!maximum) {
        bw.PutMasked(sign, 1);
        return;
    }
    if (maximum == 1) {
        bw.PutMasked((value & 1u) | (sign << 1), 2);
        return;
    }
    const unsigned width = nativeaudio::BitWidth32(maximum);
    const uint32_t cutoff = (uint32_t)((1ull << width) - maximum - 1);
    if (value < cutoff) {
        bw.PutMasked((uint64_t)value | ((uint64_t)sign << (width - 1)), width);
    } else {
        const uint32_t t = value + cutoff;
        const uint32_t low = t >> 1;
        const uint32_t hi = t & 1u;
        bw.PutMasked((uint64_t)(low | (hi << (width - 1))) | ((uint64_t)sign << width), width + 1);
    }
}

void EncodeEntropy(const int32_t* values, size_t total, unsigned channels, std::string& bitstream) {
    uint32_t median[2][3]{};
    LsbBitWriter bw;
    bw.Reserve(total * 2 + 64);

    struct Pending {
        uint32_t onesBase = 0;
        uint32_t offset = 0;
        uint32_t maximum = 0;
        uint32_t sign = 0;
    } pending;
    bool hasPending = false;

    auto flushPending = [&](uint32_t nextIsNonZero) {
        PutOnes(bw, pending.onesBase * 2u + nextIsNonZero);
        PutTruncatedWithSign(bw, pending.offset, pending.maximum, pending.sign);
        hasPending = false;
    };

    for (size_t i = 0; i < total;) {
        // Check zero-run trigger whenever decoder has holdOne == 0 && holdZero == 0 (i.e. !hasPending).
        if (!hasPending && median[0][0] < 2 && median[1][0] < 2) {
            uint32_t zeros = 0;
            while (i + zeros < total && values[i + zeros] == 0) ++zeros;
            PutVariable(bw, zeros);
            if (zeros > 0) {
                memset(median, 0, sizeof(median));
                i += zeros;
                if (i >= total) break;
                // Decoder decrements zeros to 0 on the next sample and falls straight through
                // without re-entering the zero-run check, so encode values[i] directly below.
            }
        }

        const unsigned ch = channels == 2 ? (unsigned)(i & 1) : 0u;
        const int32_t r = values[i++];
        const uint32_t sign = r < 0 ? 1u : 0u;
        const uint32_t mag = sign ? ~(uint32_t)r : (uint32_t)r;

        uint32_t* m = median[ch];
        const uint32_t span0 = (m[0] >> 4) + 1u;
        const uint32_t span1 = (m[1] >> 4) + 1u;
        const uint32_t span2 = (m[2] >> 4) + 1u;
        uint32_t cat = 0;
        uint32_t low = 0, high = 0;
        if (mag < span0) {
            cat = 0;
            low = 0;
            high = span0 - 1u;
            m[0] -= ((m[0] + 126u) >> 7) * 2u;
        } else {
            m[0] += ((m[0] + 128u) >> 7) * 5u;
            const uint64_t span01 = (uint64_t)span0 + span1;
            if (mag < span01) {
                cat = 1;
                low = span0;
                high = (uint32_t)(span01 - 1u);
                m[1] -= ((m[1] + 62u) >> 6) * 2u;
            } else {
                m[1] += ((m[1] + 64u) >> 6) * 5u;
                const uint32_t over = (uint32_t)(mag - span01);
                const uint32_t q = over / span2;
                cat = 2u + q;
                low = (uint32_t)(span01 + (uint64_t)q * span2);
                high = (uint32_t)(low + span2 - 1u);
                if (cat == 2) m[2] -= ((m[2] + 30u) >> 5) * 2u;
                else m[2] += ((m[2] + 32u) >> 5) * 5u;
            }
        }
        low &= 0x7FFFFFFFu;
        high = std::max(low, high & 0x7FFFFFFFu);
        const uint32_t offset = mag - low;
        const uint32_t maximum = high - low;

        if (hasPending) {
            if (cat == 0) {
                flushPending(0);
                // Decoder now has holdZero == 1: consumes cat == 0 without reading ones.
                PutTruncatedWithSign(bw, offset, maximum, sign);
            } else {
                flushPending(1);
                // Decoder now has holdOne == 1: next ones encodes cat - 1.
                pending = {cat - 1u, offset, maximum, sign};
                hasPending = true;
            }
        } else {
            pending = {cat, offset, maximum, sign};
            hasPending = true;
        }
    }

    if (hasPending) flushPending(0);

    const std::vector<uint8_t>& bytes = bw.BytesVector();
    bitstream.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    if (bitstream.empty() || (bitstream.size() & 1)) bitstream.push_back('\0');
}

void EncodeSubBlock(const int32_t* pcm, unsigned totalChannels, unsigned chOffset, unsigned subCh,
                    uint32_t n, uint64_t blockIndex, uint64_t totalFrames, unsigned rate, unsigned bits,
                    bool isInitial, bool isFinal, std::string& out) {
    const unsigned bytesPerSample = bits / 8;  // 1, 2, 3, or 4
    const bool extended32 = bits == 32;
    const bool useJoint = subCh == 2;

    std::vector<int32_t> vals((size_t)n * subCh);
    std::string extraData;
    if (extended32) {
        LsbBitWriter xbw;
        uint32_t extraCrc = 0xFFFFFFFFu;
        for (uint32_t i = 0; i < n; ++i) {
            for (unsigned c = 0; c < subCh; ++c) {
                const int32_t s = pcm[(size_t)i * totalChannels + chOffset + c];
                const uint32_t raw = (uint32_t)s;
                extraCrc = extraCrc * 9u + (raw & 65535u) * 3u + (raw >> 16);
                vals[(size_t)i * subCh + c] = s >> 8;
                xbw.Put(raw & 0xFFu, 8);
            }
        }
        const std::vector<uint8_t> xb = xbw.Finish();
        PutLe(extraData, extraCrc, 4);
        extraData.append(reinterpret_cast<const char*>(xb.data()), xb.size());
    } else if (subCh == totalChannels && chOffset == 0) {
        memcpy(vals.data(), pcm, vals.size() * sizeof(int32_t));
    } else {
        for (uint32_t i = 0; i < n; ++i)
            for (unsigned c = 0; c < subCh; ++c)
                vals[(size_t)i * subCh + c] = pcm[(size_t)i * totalChannels + chOffset + c];
    }

    // Core block CRC is computed over the unmixed integer samples (upper 24 bits when extended32).
    uint32_t crc = 0xFFFFFFFFu;
    for (int32_t v : vals) crc = crc * 3u + (uint32_t)v;

    if (useJoint) {
        for (uint32_t i = 0; i < n; ++i) {
            const int32_t L = vals[(size_t)i * 2];
            const int32_t R = vals[(size_t)i * 2 + 1];
            const int32_t diff = (int32_t)((uint32_t)L - (uint32_t)R);
            const int32_t mid = (int32_t)((uint32_t)R + (uint32_t)(diff >> 1));
            vals[(size_t)i * 2] = diff;
            vals[(size_t)i * 2 + 1] = mid;
        }
    }

    // Standard WavPack "normal" decorrelation passes (stored in encoder order).
    struct PassSpec { int term; unsigned step; };
    const PassSpec stereoPasses[5] = {{18, 2}, {18, 2}, {2, 2}, {3, 2}, {-1, 2}};
    const PassSpec monoPasses[4] = {{18, 2}, {18, 2}, {2, 2}, {3, 2}};
    const PassSpec* passes = subCh == 2 ? stereoPasses : monoPasses;
    const size_t numPasses = subCh == 2 ? 5 : 4;

    for (size_t p = 0; p < numPasses; ++p)
        ForwardPass(vals.data(), n, subCh, passes[p].term, passes[p].step);

    std::string body;
    // 0x02: decorrelation terms (stored in encoder order: byte = (term + 5) | (step << 5))
    std::string termsData;
    for (size_t p = 0; p < numPasses; ++p)
        termsData.push_back((char)((passes[p].term + 5) | (passes[p].step << 5)));
    AppendSubBlock(body, 0x02, termsData, true);

    // 0x03: initial weights (all zeros)
    std::string weightsData(numPasses * subCh, '\0');
    AppendSubBlock(body, 0x03, weightsData, true);

    // 0x04: initial decorrelation sample history (all zeros, required by FFmpeg/libwavpack)
    size_t sampleBytes = 0;
    for (size_t p = 0; p < numPasses; ++p) {
        if (passes[p].term >= 17) sampleBytes += 2 * subCh * 2;
        else if (passes[p].term < 0) sampleBytes += 4;
        else sampleBytes += (size_t)passes[p].term * subCh * 2;
    }
    std::string samplesData(sampleBytes, '\0');
    AppendSubBlock(body, 0x04, samplesData, true);

    // 0x05: entropy initial medians (all zeros -> Exponent(0) = 0)
    std::string mediansData(subCh * 6, '\0');
    AppendSubBlock(body, 0x05, mediansData, true);

    // 0x27: non-standard sample rate if not in the 15-entry table
    unsigned rateIndex = 15;
    for (unsigned i = 0; i < 15; ++i)
        if (kRates[i] == rate) { rateIndex = i; break; }
    if (rateIndex == 15) {
        std::string rateData;
        PutLe(rateData, rate, rate <= 0xFFFFFFu ? 3 : 4);
        AppendSubBlock(body, 0x27, rateData, true);
    }

    // 0x09 + 0x0C: extended 32-bit sent bits
    if (extended32) {
        const char info[4] = {8, 0, 0, 0};
        AppendSubBlock(body, 0x09, {info, 4}, true);
        AppendSubBlock(body, 0x0C, extraData, true);
    }

    // 0x0A: compressed bitstream (always even length, no odd-size flag)
    std::string bitstream;
    EncodeEntropy(vals.data(), vals.size(), subCh, bitstream);
    AppendSubBlock(body, 0x0A, bitstream, false);

    uint32_t flags = (bytesPerSample - 1u) | (rateIndex << 23);
    if (subCh == 1) flags |= kFlagMono;
    if (useJoint) flags |= kFlagJoint;
    if (extended32) flags |= kFlagExtended;
    if (isInitial) flags |= kFlagInitial;
    if (isFinal) flags |= kFlagFinal;

    const uint32_t blockSize = (uint32_t)(24 + body.size());
    out.append("wvpk", 4);
    PutLe(out, blockSize, 4);
    PutLe(out, 0x0410u, 2);
    out.push_back((char)((blockIndex >> 32) & 0xFFu));
    out.push_back((char)((totalFrames >> 32) & 0xFFu));
    PutLe(out, totalFrames & 0xFFFFFFFFu, 4);
    PutLe(out, blockIndex & 0xFFFFFFFFu, 4);
    PutLe(out, n, 4);
    PutLe(out, flags, 4);
    PutLe(out, crc, 4);
    out += body;
}

}  // namespace

bool WavPackEncoder::Supports(unsigned rate, unsigned channels, unsigned bits, uint64_t frames) {
    return (bits == 8 || bits == 16 || bits == 24 || bits == 32) &&
           channels >= 1 && channels <= 8 && rate >= 1 && rate <= 768000 &&
           frames >= 1 && frames < (1ull << 40);
}

WavPackEncoder::WavPackEncoder(unsigned rate, unsigned channels, unsigned bits, uint64_t totalFrames)
    : rate_(rate), channels_(channels), bits_(bits), totalFrames_(totalFrames) {}

void WavPackEncoder::EncodeBlock(const int32_t* pcm, uint32_t n, uint64_t blockIndex, std::string& out) {
    out.clear();
    if (!n) return;
    for (unsigned ch = 0; ch < channels_;) {
        const unsigned sub = (channels_ - ch >= 2) ? 2u : 1u;
        const bool isInitial = (ch == 0);
        const bool isFinal = (ch + sub == channels_);
        EncodeSubBlock(pcm, channels_, ch, sub, n, blockIndex, totalFrames_, rate_, bits_, isInitial, isFinal, out);
        ch += sub;
    }
}

}  // namespace cordinal::encode
