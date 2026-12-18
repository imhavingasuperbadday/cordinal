// cordinal Ogg Vorbis I encoder (48 kHz stereo, gapless).
#include "vorbis_encoder.h"
#include "bitwriter.h"
#include "../audio_bits.h"
#include "../audio_mdct.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <emmintrin.h>
#include <numeric>
#include <queue>
#include <vector>

namespace cordinal::encode {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr unsigned kHalf = VorbisEncoder::kLongBlock / 2;  // 1024 spectral bins

unsigned Ilog(uint32_t x) { return nativeaudio::BitWidth32(x); }

// Pack/unpack IEEE float into Vorbis 32-bit float (sign, 10-bit biased exp, 21-bit mantissa).
uint32_t PackVorbisFloat(double x) {
    if (x == 0.0 || !std::isfinite(x)) return 0;
    const uint32_t sign = x < 0.0 ? 1u : 0u;
    const double ax = std::fabs(x);
    int e = 0;
    const double m = std::frexp(ax, &e);
    uint32_t mant = (uint32_t)std::llround(std::ldexp(m, 21));
    int exp = e - 21;
    while (mant >= (1u << 21)) { mant >>= 1; ++exp; }
    while (mant && !(mant & 1u) && exp < 235) { mant >>= 1; ++exp; }
    const uint32_t biased = (uint32_t)std::clamp(exp + 788, 0, 1023);
    return (sign << 31) | (biased << 21) | (mant & 0x1FFFFFu);
}

float UnpackVorbisFloat(uint32_t v) {
    double mant = v & 0x1FFFFFu;
    if (v >> 31) mant = -mant;
    return (float)std::ldexp(mant, (int)((v >> 21) & 1023) - 788);
}

// 256-entry Vorbis Floor 1 dB table matching VorbisDecoder::DbTable().
const std::array<float, 256>& DbTable() {
    static const auto table = [] {
        std::array<float, 256> v{};
        for (unsigned i = 0; i < 256; ++i) v[i] = (float)std::exp((int(i) - 255) * 0.062961308689135045);
        return v;
    }();
    return table;
}

// Exact integer line draw matching VorbisDecoder::Render().
void RenderLine(unsigned x0, int y0, unsigned x1, int y1, float* curve, unsigned n) {
    const int delta = y1 - y0, dx = (int)(x1 - x0);
    if (dx <= 0) return;
    const int base = delta / dx;
    const int step = base + (delta < 0 ? -1 : 1);
    const int rem = std::abs(delta) - std::abs(base) * dx;
    int err = 0, y = y0;
    const auto& db = DbTable();
    for (unsigned x = x0; x < std::min(x1, n); ++x) {
        curve[x] = db[(size_t)std::clamp(y, 0, 255)];
        err += rem;
        if (err >= dx) { err -= dx; y += step; }
        else y += base;
    }
}

struct Codebook {
    unsigned dim = 1;
    unsigned entries = 0;
    std::vector<uint8_t> lengths;
    std::vector<uint32_t> revCodes;
    bool hasLookup = false;
    uint32_t minPacked = 0, deltaPacked = 0;
    float minVal = 0.0f, deltaVal = 0.0f, invDeltaVal = 0.0f;
    unsigned multCount = 0;

    void BuildFromWeights(const std::vector<uint64_t>& weights) {
        entries = (unsigned)weights.size();
        lengths.assign(entries, 0);
        revCodes.assign(entries, 0);
        if (entries == 1) {
            lengths[0] = 1;
            revCodes[0] = 0;
            return;
        }
        struct Node { uint64_t w; int left, right, sym; };
        std::vector<Node> nodes;
        nodes.reserve(entries * 2);
        auto cmp = [&](int a, int b) { return nodes[(size_t)a].w > nodes[(size_t)b].w; };
        std::priority_queue<int, std::vector<int>, decltype(cmp)> pq(cmp);
        for (unsigned i = 0; i < entries; ++i) {
            const int id = (int)nodes.size();
            nodes.push_back({std::max<uint64_t>(1, weights[i]), -1, -1, (int)i});
            pq.push(id);
        }
        while (pq.size() > 1) {
            const int a = pq.top(); pq.pop();
            const int b = pq.top(); pq.pop();
            const int id = (int)nodes.size();
            nodes.push_back({nodes[(size_t)a].w + nodes[(size_t)b].w, a, b, -1});
            pq.push(id);
        }
        auto walk = [&](auto&& self, int id, unsigned depth) -> void {
            const Node& nd = nodes[(size_t)id];
            if (nd.sym >= 0) {
                lengths[(size_t)nd.sym] = (uint8_t)std::clamp(depth, 1u, 24u);
                return;
            }
            self(self, nd.left, depth + 1);
            self(self, nd.right, depth + 1);
        };
        walk(walk, pq.top(), 0);
        AssignVorbisCodes();
    }

    void AssignVorbisCodes() {
        revCodes.assign(entries, 0);
        std::vector<uint32_t> free[33];
        free[0].push_back(0);
        auto greater = [](uint32_t a, uint32_t b) { return a > b; };
        for (unsigned entry = 0; entry < entries; ++entry) {
            const unsigned length = lengths[entry];
            if (!length) continue;
            uint32_t prefix = UINT32_MAX;
            unsigned depth = 33;
            for (unsigned j = 0; j <= length; ++j)
                if (!free[j].empty() && (depth == 33 || free[j][0] < prefix)) { prefix = free[j][0]; depth = j; }
            std::pop_heap(free[depth].begin(), free[depth].end(), greater);
            free[depth].pop_back();
            while (depth < length) {
                const uint32_t right = prefix | (uint32_t(1) << (31 - depth));
                ++depth;
                free[depth].push_back(right);
                std::push_heap(free[depth].begin(), free[depth].end(), greater);
            }
            const uint32_t code = prefix >> (32 - length);
            uint32_t rev = 0;
            for (unsigned j = 0; j < length; ++j) rev |= ((code >> (length - 1 - j)) & 1u) << j;
            revCodes[entry] = rev;
        }
    }

    void WriteHeader(LsbBitWriter& bw) const {
        bw.Put(0x564342u, 24);
        bw.Put(dim, 16);
        bw.Put(entries, 24);
        bw.Put(0, 1);  // unordered
        bw.Put(0, 1);  // not sparse
        for (uint8_t l : lengths) bw.Put((uint32_t)(l - 1), 5);
        if (!hasLookup) {
            bw.Put(0, 4);
        } else {
            bw.Put(1, 4);
            bw.Put(minPacked, 32);
            bw.Put(deltaPacked, 32);
            const unsigned valBits = std::max(1u, Ilog(multCount - 1));
            bw.Put(valBits - 1, 4);
            bw.Put(0, 1);  // sequence_p = false
            for (unsigned m = 0; m < multCount; ++m) bw.Put(m, valBits);
        }
    }

    void Encode(LsbBitWriter& bw, unsigned sym) const {
        bw.Put(revCodes[sym], lengths[sym]);
    }
};

// Pure ternary (3-level: {-step, 0, +step}) dim-4 VQ book (81 entries, strong zero weight ->
// all-zero quad takes just 1 bit = 0.25 bits/sample!).
Codebook MakeTernaryBook(double step, double zeroBoost) {
    Codebook cb;
    cb.dim = 4;
    cb.hasLookup = true;
    cb.multCount = 3;
    cb.deltaPacked = PackVorbisFloat(step);
    cb.deltaVal = UnpackVorbisFloat(cb.deltaPacked);
    cb.invDeltaVal = 1.0f / cb.deltaVal;
    cb.minPacked = PackVorbisFloat(-(double)cb.deltaVal);
    cb.minVal = UnpackVorbisFloat(cb.minPacked);
    std::vector<uint64_t> weights(81);
    for (unsigned i = 0; i < 81; ++i) {
        unsigned idx = i, nz = 0;
        for (unsigned d = 0; d < 4; ++d) {
            if ((idx % 3) != 1) ++nz;
            idx /= 3;
        }
        if (nz == 0) weights[i] = (uint64_t)std::llround(100000.0 * zeroBoost);
        else weights[i] = (uint64_t)std::max<long long>(1, std::llround(100000.0 * std::pow(0.18, (double)nz)));
    }
    cb.BuildFromWeights(weights);
    return cb;
}

inline unsigned QuantizeTernary(const Codebook& cb, float* rem) {
    const float inv = cb.invDeltaVal;
    const float step = cb.deltaVal;
    auto q1 = [&](float& r) -> unsigned {
        const float x = r * inv;
        const int q = x > 0.5f ? 1 : (x < -0.5f ? -1 : 0);
        r -= (float)q * step;
        return (unsigned)(q + 1);
    };
    const unsigned q0 = q1(rem[0]);
    const unsigned q1v = q1(rem[1]);
    const unsigned q2 = q1(rem[2]);
    const unsigned q3 = q1(rem[3]);
    return q0 + q1v * 3u + q2 * 9u + q3 * 27u;
}

// Hierarchical Bark-spaced Floor 1 X-positions (32 points total: 0, 1024 + 30 interior points).
constexpr unsigned kFloorPoints = 32;
constexpr unsigned kFloorX[kFloorPoints] = {
    0, 1024,
    64, 192, 384, 640, 864,
    16, 32, 96, 128, 160,
    4, 8, 24, 48, 80,
    240, 288, 336, 448, 512,
    576, 704, 768, 816, 928,
    2, 12, 112, 416, 976
};

// Residue 2 parameters: partition = 16 interleaved samples (8 stereo bins) so silent bands cost 0 bits.
constexpr unsigned kPartSize = 16;
constexpr unsigned kNumClasses = 8;
constexpr unsigned kClassBookDim = 2;  // 8^2 = 64 entries

enum BookId : int {
    kBookFloor = 0,
    kBookClass = 1,
    kBookS9 = 2,      // step 9.0
    kBookS3 = 3,      // step 3.0
    kBookS1 = 4,      // step 1.0
    kBookS1_3 = 5,    // step 1/3
    kBookS1_9 = 6,    // step 1/9
    kBookS1_27 = 7,   // step 1/27
    kBookS1_81 = 8,   // step 1/81 (45+ dB precision!)
    kBookCount = 9
};

// 8 classes covering coarse-to-ultra-fine across ranges up to ±13.5 with zero gaps:
constexpr int kResBooks[kNumClasses][6] = {
    {-1, -1, -1, -1, -1, -1},                                          // 0: silent
    {kBookS1, kBookS1_3, -1, -1, -1, -1},                              // 1: coarse (peak <= 1.5, step 1/3)
    {kBookS1_3, kBookS1_9, kBookS1_27, -1, -1, -1},                    // 2: small fine (peak <= 0.5, step 1/27)
    {kBookS1, kBookS1_3, kBookS1_9, kBookS1_27, -1, -1},               // 3: med (peak <= 1.5, step 1/27)
    {kBookS1, kBookS1_3, kBookS1_9, kBookS1_27, kBookS1_81, -1},       // 4: med ultra (peak <= 1.5, step 1/81)
    {kBookS3, kBookS1, kBookS1_3, kBookS1_9, kBookS1_27, -1},          // 5: large (peak <= 4.5, step 1/27)
    {kBookS3, kBookS1, kBookS1_3, kBookS1_9, kBookS1_27, kBookS1_81},  // 6: large ultra (peak <= 4.5, step 1/81)
    {kBookS9, kBookS3, kBookS1, kBookS1_3, kBookS1_9, kBookS1_27},     // 7: huge (peak <= 13.5, step 1/27)
};

}  // namespace

struct VorbisEncoder::Impl {
    unsigned bitrate = 128;
    unsigned resEnd = 2048;
    nativeaudio::Mdct mdct;
    float window[kLongBlock]{};
    std::vector<Codebook> books;
    unsigned floorSorted[kFloorPoints]{};
    unsigned floorLow[kFloorPoints]{};
    unsigned floorHigh[kFloorPoints]{};
    float bitsReservoir = 0.0f;
    LsbBitWriter bw;

    void Init(unsigned kbps) {
        bitrate = kbps;
        const unsigned maxBins = kbps >= 180 ? 960u : kbps >= 120 ? 864u : 736u;
        resEnd = ((maxBins * 2) / kPartSize) * kPartSize;
        mdct.Init(kLongBlock);
        for (unsigned i = 0; i < kHalf; ++i) {
            const double inner = std::sin(kPi * (i + 0.5) / kLongBlock);
            const float w = (float)std::sin(kPi * 0.5 * inner * inner);
            window[i] = w;
            window[kLongBlock - 1 - i] = w;
        }
        std::iota(std::begin(floorSorted), std::end(floorSorted), 0u);
        for (unsigned i = 1; i < kFloorPoints; ++i) {
            unsigned v = floorSorted[i], j = i;
            while (j > 0 && kFloorX[floorSorted[j - 1]] > kFloorX[v]) { floorSorted[j] = floorSorted[j - 1]; --j; }
            floorSorted[j] = v;
        }
        for (unsigned i = 2; i < kFloorPoints; ++i) {
            floorLow[i] = 0;
            floorHigh[i] = 1;
            for (unsigned j = 0; j < i; ++j) {
                if (kFloorX[j] < kFloorX[i] && kFloorX[j] > kFloorX[floorLow[i]]) floorLow[i] = j;
                if (kFloorX[j] > kFloorX[i] && kFloorX[j] < kFloorX[floorHigh[i]]) floorHigh[i] = j;
            }
        }
        books.resize(kBookCount);
        {
            books[kBookFloor].dim = 1;
            books[kBookFloor].hasLookup = false;
            std::vector<uint64_t> w(128);
            for (unsigned i = 0; i < 128; ++i)
                w[i] = (uint64_t)std::max<long long>(1, std::llround(100000.0 * std::exp(-0.22 * i)));
            books[kBookFloor].BuildFromWeights(w);
        }
        {
            books[kBookClass].dim = kClassBookDim;
            books[kBookClass].hasLookup = false;
            static constexpr double kCW[8] = {30.0, 6.0, 10.0, 14.0, 14.0, 10.0, 8.0, 4.0};
            std::vector<uint64_t> w(kNumClasses * kNumClasses);
            for (unsigned a = 0; a < kNumClasses; ++a)
                for (unsigned b = 0; b < kNumClasses; ++b)
                    w[a * kNumClasses + b] = (uint64_t)std::llround(100.0 * kCW[a] * kCW[b]);
            books[kBookClass].BuildFromWeights(w);
        }
        books[kBookS9]    = MakeTernaryBook(9.0, 4.0);
        books[kBookS3]    = MakeTernaryBook(3.0, 3.0);
        books[kBookS1]    = MakeTernaryBook(1.0, 2.5);
        books[kBookS1_3]  = MakeTernaryBook(1.0 / 3.0, 2.0);
        books[kBookS1_9]  = MakeTernaryBook(1.0 / 9.0, 1.5);
        books[kBookS1_27] = MakeTernaryBook(1.0 / 27.0, 1.2);
        books[kBookS1_81] = MakeTernaryBook(1.0 / 81.0, 1.0);
        bitsReservoir = 0.0f;
    }

    void ForwardMdct(const float* in, float* spec) {
        constexpr unsigned q = kLongBlock / 4;
        alignas(16) float f[kHalf];
        const __m128 negZero = _mm_set1_ps(-0.0f);
        for (unsigned p = 0; p < q; p += 4) {
            const unsigned rev = 3 * q - 4 - p;
            const __m128 a = _mm_mul_ps(_mm_loadu_ps(in + rev), _mm_loadu_ps(window + rev));
            const __m128 ar = _mm_shuffle_ps(a, a, _MM_SHUFFLE(0, 1, 2, 3));
            const __m128 b = _mm_mul_ps(_mm_loadu_ps(in + 3 * q + p), _mm_loadu_ps(window + 3 * q + p));
            _mm_store_ps(f + p, _mm_xor_ps(_mm_add_ps(ar, b), negZero));
        }
        for (unsigned p = 0; p < q; p += 4) {
            const unsigned rev = 2 * q - 4 - p;
            const __m128 a = _mm_mul_ps(_mm_loadu_ps(in + p), _mm_loadu_ps(window + p));
            const __m128 b = _mm_mul_ps(_mm_loadu_ps(in + rev), _mm_loadu_ps(window + rev));
            const __m128 br = _mm_shuffle_ps(b, b, _MM_SHUFFLE(0, 1, 2, 3));
            _mm_store_ps(f + q + p, _mm_sub_ps(a, br));
        }
        mdct.Dct(f, spec);
        const __m128 vs = _mm_set1_ps(4.0f / (float)kLongBlock);
        for (unsigned k = 0; k < kHalf; k += 4)
            _mm_storeu_ps(spec + k, _mm_mul_ps(_mm_loadu_ps(spec + k), vs));
    }

    // Fits Floor 1 to the spectral envelope so |spec[b]| / curve[b] stays cleanly within [0, 4.5]
    // (never clipping ±13.5) while keeping curve tight around local RMS for high SNR.
    void FitFloor(const float* spec, int yOut[kFloorPoints], float curve[kHalf]) const {
        constexpr int kRange = 128;
        constexpr double kInvDb = 1.0 / (2.0 * 0.062961308689135045);  // multiplier = 2
        for (unsigned rank = 0; rank < kFloorPoints; ++rank) {
            const unsigned idx = floorSorted[rank];
            const unsigned xLo = rank ? kFloorX[floorSorted[rank - 1]] : 0;
            const unsigned xHi = rank + 1 < kFloorPoints ? kFloorX[floorSorted[rank + 1]] : kHalf;
            double sumSq = 0.0, peak = 0.0;
            unsigned cnt = 0;
            for (unsigned b = xLo; b < std::min(xHi, kHalf); ++b) {
                const double a = std::fabs((double)spec[b]);
                sumSq += a * a;
                if (a > peak) peak = a;
                ++cnt;
            }
            const double rms = cnt ? std::sqrt(sumSq / cnt) : 0.0;
            // Target curve ~ max(rms, peak / 2.5) so peaks sit around ~1.0..2.5 in whitened units.
            const double level = std::max({rms, peak * 0.4, 1e-7});
            const int y = (int)std::lround(127.5 + std::log(level) * kInvDb);
            yOut[idx] = std::clamp(y, 0, kRange - 1);
        }

        auto renderCurve = [&]() {
            bool active[kFloorPoints]{};
            active[0] = active[1] = true;
            int yRec[kFloorPoints]{};
            yRec[0] = yOut[0];
            yRec[1] = yOut[1];
            for (unsigned i = 2; i < kFloorPoints; ++i) {
                const unsigned lo = floorLow[i], hi = floorHigh[i];
                const int dy = yRec[hi] - yRec[lo];
                const int off = std::abs(dy) * (int)(kFloorX[i] - kFloorX[lo]) / (int)(kFloorX[hi] - kFloorX[lo]);
                const int pred = yRec[lo] + (dy < 0 ? -off : off);
                if (yOut[i] != pred) {
                    active[lo] = active[hi] = active[i] = true;
                    yRec[i] = yOut[i];
                } else {
                    yRec[i] = pred;
                }
            }
            unsigned lx = 0;
            int ly = yRec[0] * 2;
            for (unsigned rank = 0; rank < kFloorPoints; ++rank) {
                const unsigned idx = floorSorted[rank];
                if (idx && active[idx]) {
                    const int hy = yRec[idx] * 2;
                    RenderLine(lx, ly, kFloorX[idx], hy, curve, kHalf);
                    lx = kFloorX[idx];
                    ly = hy;
                }
            }
            if (lx < kHalf) RenderLine(lx, ly, kHalf, ly, curve, kHalf);
        };

        renderCurve();
        // Guarantee no bin exceeds 11x its floor curve (preventing any clipping against ±13.5).
        bool raised = false;
        for (unsigned rank = 0; rank + 1 < kFloorPoints; ++rank) {
            const unsigned idxA = floorSorted[rank], idxB = floorSorted[rank + 1];
            const unsigned xA = kFloorX[idxA], xB = std::min(kFloorX[idxB], kHalf);
            double maxRatio = 0.0;
            for (unsigned b = xA; b < xB; ++b) {
                const double r = std::fabs((double)spec[b]) / std::max((double)curve[b], 1e-12);
                if (r > maxRatio) maxRatio = r;
            }
            if (maxRatio > 11.0) {
                const int bump = (int)std::ceil(std::log(maxRatio / 4.0) * kInvDb);
                yOut[idxA] = std::clamp(yOut[idxA] + bump, 0, kRange - 1);
                yOut[idxB] = std::clamp(yOut[idxB] + bump, 0, kRange - 1);
                raised = true;
            }
        }
        if (raised) renderCurve();
    }

    void EncodeFloor(LsbBitWriter& outBw, const int yTarget[kFloorPoints], bool nonzero) const {
        if (!nonzero) { outBw.Put(0, 1); return; }
        outBw.Put(1, 1);
        constexpr int kRange = 128;
        outBw.Put((uint32_t)yTarget[0], 7);
        outBw.Put((uint32_t)yTarget[1], 7);
        int y[kFloorPoints]{};
        y[0] = yTarget[0];
        y[1] = yTarget[1];
        for (unsigned i = 2; i < kFloorPoints; ++i) {
            const unsigned lo = floorLow[i], hi = floorHigh[i];
            const int dy = y[hi] - y[lo];
            const int off = std::abs(dy) * (int)(kFloorX[i] - kFloorX[lo]) / (int)(kFloorX[hi] - kFloorX[lo]);
            const int pred = y[lo] + (dy < 0 ? -off : off);
            const int highroom = kRange - pred, lowroom = pred, room = 2 * std::min(highroom, lowroom);
            const int diff = yTarget[i] - pred;
            int val = 0;
            if (diff > 0) val = diff * 2 < room ? diff * 2 : diff + lowroom;
            else if (diff < 0) val = (-diff) * 2 <= room ? (-diff) * 2 - 1 : -diff + highroom - 1;
            books[kBookFloor].Encode(outBw, (unsigned)std::clamp(val, 0, kRange - 1));
            y[i] = yTarget[i];
        }
    }

    static void ClassifyPartitions(const float partFloor[128], const float partPeakSpec[128],
                                   const float partPeakInter[128], unsigned partCount, float qThresh,
                                   uint8_t cls[128]) {
        for (unsigned p = 0; p < partCount; ++p) {
            // Mild high-frequency psychoacoustic weighting above 8 kHz (bin 341).
            const float binMid = (float)(p * (kPartSize / 2) + kPartSize / 4);
            const float hfWeight = binMid > 340.0f ? (1.0f + (binMid - 340.0f) * 0.004f) : 1.0f;
            const float thresh = qThresh * hfWeight;
            if (partPeakSpec[p] < thresh * 1.5f) {
                cls[p] = 0;
                continue;
            }
            const float pk = partPeakInter[p];
            const bool wantUltra = (partFloor[p] * (1.0f / 27.0f) > thresh * 0.7f);
            const bool wantCoarse = (partFloor[p] * (1.0f / 3.0f) <= thresh * 2.0f);
            if (pk <= 0.48f) {
                cls[p] = wantCoarse ? 1 : 2;
            } else if (pk <= 1.48f) {
                cls[p] = wantCoarse ? 1 : (wantUltra ? 4 : 3);
            } else if (pk <= 4.48f) {
                cls[p] = wantUltra ? 6 : 5;
            } else {
                cls[p] = 7;
            }
        }
    }

#ifdef _MSC_VER
    __declspec(noinline)
#else
    __attribute__((noinline))
#endif
    uint16_t CountPassBits(int bIdx, float rem[kPartSize]) const {
        const Codebook& cb = books[(size_t)bIdx];
        uint16_t bits = 0;
        for (unsigned off = 0; off < kPartSize; off += 4)
            bits = (uint16_t)(bits + cb.lengths[QuantizeTernary(cb, rem + off)]);
        return bits;
    }

    // Precompute exact per-partition bit costs for all classes reachable under partPeakInter[p],
    // so rate-control bisection evaluates bit counts in O(partCount) integer ops instead of re-quantizing.
    void ComputePartitionBits(const float inter[kLongBlock], const float partPeakSpec[128],
                              const float partPeakInter[128], unsigned partCount,
                              uint16_t partBits[128][kNumClasses]) const {
        for (unsigned p = 0; p < partCount; ++p) {
            partBits[p][0] = 0;
            if (partPeakSpec[p] < 1.5e-5f) continue;  // always class 0 across [-100, -10] dB
            const float* src = inter + p * kPartSize;
            const float pk = partPeakInter[p];
            float r[kPartSize];
            if (pk <= 0.48f) {
                memcpy(r, src, sizeof(r));
                partBits[p][1] = (uint16_t)(CountPassBits(kBookS1, r) + CountPassBits(kBookS1_3, r));
                memcpy(r, src, sizeof(r));
                partBits[p][2] = (uint16_t)(CountPassBits(kBookS1_3, r) + CountPassBits(kBookS1_9, r) +
                                            CountPassBits(kBookS1_27, r));
            } else if (pk <= 1.48f) {
                memcpy(r, src, sizeof(r));
                uint16_t b = (uint16_t)(CountPassBits(kBookS1, r) + CountPassBits(kBookS1_3, r));
                partBits[p][1] = b;
                b = (uint16_t)(b + CountPassBits(kBookS1_9, r) + CountPassBits(kBookS1_27, r));
                partBits[p][3] = b;
                partBits[p][4] = (uint16_t)(b + CountPassBits(kBookS1_81, r));
            } else if (pk <= 4.48f) {
                memcpy(r, src, sizeof(r));
                uint16_t b = (uint16_t)(CountPassBits(kBookS3, r) + CountPassBits(kBookS1, r) +
                                        CountPassBits(kBookS1_3, r) + CountPassBits(kBookS1_9, r) +
                                        CountPassBits(kBookS1_27, r));
                partBits[p][5] = b;
                partBits[p][6] = (uint16_t)(b + CountPassBits(kBookS1_81, r));
            } else {
                memcpy(r, src, sizeof(r));
                partBits[p][7] = (uint16_t)(CountPassBits(kBookS9, r) + CountPassBits(kBookS3, r) +
                                            CountPassBits(kBookS1, r) + CountPassBits(kBookS1_3, r) +
                                            CountPassBits(kBookS1_9, r) + CountPassBits(kBookS1_27, r));
            }
        }
    }

    // Encode Residue 2 for already-classified partitions.
    void EmitResidue(const float inter[kLongBlock], const uint8_t cls[128], unsigned partCount,
                     LsbBitWriter& outBw) const {
        constexpr unsigned kPasses = 6;
        float rem[kLongBlock];
        memcpy(rem, inter, resEnd * sizeof(float));
        for (unsigned pass = 0; pass < kPasses; ++pass) {
            for (unsigned p = 0; p < partCount;) {
                if (pass == 0) {
                    const unsigned c0 = cls[p];
                    const unsigned c1 = (p + 1 < partCount) ? cls[p + 1] : 0u;
                    books[kBookClass].Encode(outBw, c0 * kNumClasses + c1);
                }
                for (unsigned i = 0; i < kClassBookDim && p < partCount; ++i, ++p) {
                    const int bIdx = kResBooks[cls[p]][pass];
                    if (bIdx < 0) continue;
                    const Codebook& cb = books[(size_t)bIdx];
                    float* dst = rem + p * kPartSize;
                    for (unsigned off = 0; off < kPartSize; off += 4) {
                        const unsigned sym = QuantizeTernary(cb, dst + off);
                        cb.Encode(outBw, sym);
                    }
                }
            }
        }
    }
};

VorbisEncoder::VorbisEncoder() : impl_(new Impl()) {}
VorbisEncoder::~VorbisEncoder() { delete impl_; }

bool VorbisEncoder::Open(unsigned bitrateKbps) {
    if (bitrateKbps < 64 || bitrateKbps > 320) return false;
    bitrate_ = bitrateKbps;
    impl_->Init(bitrateKbps);
    ready_ = true;
    return true;
}

std::string VorbisEncoder::IdentHeader() const {
    std::string h;
    h.reserve(30);
    auto putLe = [&](uint32_t v, unsigned bytes) {
        for (unsigned i = 0; i < bytes; ++i) h.push_back((char)((v >> (i * 8)) & 0xFFu));
    };
    h.push_back(1);
    h.append("vorbis", 6);
    putLe(0, 4);
    h.push_back((char)kChannels);
    putLe(kSampleRate, 4);
    putLe(0, 4);
    putLe(bitrate_ * 1000u, 4);
    putLe(0, 4);
    h.push_back((char)((11u << 4) | 8u));
    h.push_back(1);
    return h;
}

std::string VorbisEncoder::CommentHeader(const std::vector<std::string>& comments) const {
    std::string h;
    auto putLe = [&](uint32_t v) {
        for (unsigned i = 0; i < 4; ++i) h.push_back((char)((v >> (i * 8)) & 0xFFu));
    };
    h.push_back(3);
    h.append("vorbis", 6);
    putLe(8);
    h.append("cordinal", 8);
    putLe((uint32_t)comments.size());
    for (const auto& c : comments) {
        putLe((uint32_t)c.size());
        h += c;
    }
    h.push_back(1);
    return h;
}

std::string VorbisEncoder::SetupHeader() const {
    LsbBitWriter bw;
    bw.Put(5, 8);
    for (char c : std::string_view("vorbis")) bw.Put((uint8_t)c, 8);

    // 1. Codebooks
    bw.Put((uint32_t)(impl_->books.size() - 1), 8);
    for (const auto& cb : impl_->books) cb.WriteHeader(bw);

    // 2. Time domain transforms
    bw.Put(0, 6);
    bw.Put(0, 16);

    // 3. Floors
    bw.Put(0, 6);
    bw.Put(1, 16);
    bw.Put(6, 5);
    for (unsigned p = 0; p < 6; ++p) bw.Put(0, 4);
    bw.Put(4, 3);
    bw.Put(0, 2);
    bw.Put(kBookFloor + 1, 8);
    bw.Put(1, 2);
    bw.Put(10, 4);
    for (unsigned i = 2; i < kFloorPoints; ++i) bw.Put(kFloorX[i], 10);

    // 4. Residues
    bw.Put(0, 6);
    bw.Put(2, 16);
    bw.Put(0, 24);
    bw.Put(impl_->resEnd, 24);
    bw.Put(kPartSize - 1, 24);
    bw.Put(kNumClasses - 1, 6);
    bw.Put(kBookClass, 8);
    for (unsigned c = 0; c < kNumClasses; ++c) {
        unsigned mask = 0;
        for (unsigned pass = 0; pass < 6; ++pass)
            if (kResBooks[c][pass] >= 0) mask |= 1u << pass;
        bw.Put(mask & 7u, 3);
        const bool hi = (mask >> 3) != 0;
        bw.Put(hi ? 1u : 0u, 1);
        if (hi) bw.Put(mask >> 3, 5);
    }
    for (unsigned c = 0; c < kNumClasses; ++c)
        for (unsigned pass = 0; pass < 6; ++pass)
            if (kResBooks[c][pass] >= 0) bw.Put((uint32_t)kResBooks[c][pass], 8);

    // 5. Mappings
    bw.Put(0, 6);
    bw.Put(0, 16);
    bw.Put(0, 1);
    bw.Put(1, 1);
    bw.Put(0, 8);
    bw.Put(0, 1);
    bw.Put(1, 1);
    bw.Put(0, 2);
    bw.Put(0, 8);
    bw.Put(0, 8);
    bw.Put(0, 8);

    // 6. Modes
    bw.Put(0, 6);
    bw.Put(1, 1);
    bw.Put(0, 16);
    bw.Put(0, 16);
    bw.Put(0, 8);
    bw.Put(1, 1);

    const std::vector<uint8_t> bytes = bw.Finish();
    return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

bool VorbisEncoder::EncodeWindow(const float* left, const float* right, std::string& packet) {
    if (!ready_) return false;
    float spec[2][kHalf];
    impl_->ForwardMdct(left, spec[0]);
    impl_->ForwardMdct(right, spec[1]);

    // Fit and encode the header + Floor 1 once per frame.
    LsbBitWriter& bw = impl_->bw;
    bw.Clear();
    bw.Reserve(1024);
    bw.Put(0, 1);
    bw.Put(1, 1);
    bw.Put(1, 1);

    int y[2][kFloorPoints]{};
    float curve[2][kHalf]{};
    bool nz[2]{};
    for (unsigned c = 0; c < 2; ++c) {
        float maxAbs = 0.0f;
        for (unsigned i = 0; i < kHalf; ++i) maxAbs = std::max(maxAbs, std::fabs(spec[c][i]));
        nz[c] = maxAbs > 1e-7f;
        if (nz[c]) impl_->FitFloor(spec[c], y[c], curve[c]);
        impl_->EncodeFloor(bw, y[c], nz[c]);
    }
    if (!nz[0] && !nz[1]) {
        const std::vector<uint8_t>& bytes = bw.BytesVector();
        packet.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        return true;
    }

    // Whiten and couple stereo channels once per frame.
    float inter[kLongBlock]{};
    const unsigned maxBin = impl_->resEnd / 2;
    const unsigned partCount = impl_->resEnd / kPartSize;
    float partFloor[128]{}, partPeakSpec[128]{}, partPeakInter[128]{};
    for (unsigned i = 0; i < maxBin; ++i) {
        const float c0 = std::max(curve[0][i], 1e-12f), c1 = std::max(curve[1][i], 1e-12f);
        const float L = nz[0] ? (spec[0][i] / c0) : 0.0f;
        const float R = nz[1] ? (spec[1][i] / c1) : 0.0f;
        float m, a;
        if (std::fabs(L) >= std::fabs(R)) {
            m = L;
            a = L > 0.0f ? (L - R) : (R - L);
        } else {
            m = R;
            a = R > 0.0f ? (L - R) : (R - L);
        }
        inter[i * 2] = m;
        inter[i * 2 + 1] = a;
        const unsigned p = (i * 2) / kPartSize;
        partFloor[p] = std::max({partFloor[p], c0, c1});
        partPeakSpec[p] = std::max({partPeakSpec[p], std::fabs(spec[0][i]), std::fabs(spec[1][i])});
        partPeakInter[p] = std::max({partPeakInter[p], std::fabs(m), std::fabs(a)});
    }

    // Precompute exact per-partition bit costs once, then bisect qThresh in pure integer arithmetic.
    uint16_t partBits[128][kNumClasses]{};
    impl_->ComputePartitionBits(inter, partPeakSpec, partPeakInter, partCount, partBits);

    const float avgBits = (float)bitrate_ * 1000.0f * (float)kHopSamples / (float)kSampleRate;
    const float targetBits = std::clamp(avgBits + impl_->bitsReservoir * 0.25f, avgBits * 0.5f, avgBits * 1.6f);
    const size_t prefixBits = bw.Bits();
    const uint8_t* classLen = impl_->books[kBookClass].lengths.data();

    double loDb = -100.0, hiDb = -10.0;
    uint8_t trialCls[128]{}, bestCls[128]{};
    bool haveBest = false;
    for (int iter = 0; iter < 8; ++iter) {
        const double midDb = 0.5 * (loDb + hiDb);
        const float qThresh = (float)std::pow(10.0, midDb / 20.0);
        Impl::ClassifyPartitions(partFloor, partPeakSpec, partPeakInter, partCount, qThresh, trialCls);
        size_t totalBits = prefixBits;
        for (unsigned p = 0; p < partCount; p += 2) {
            const unsigned c0 = trialCls[p];
            const unsigned c1 = (p + 1 < partCount) ? trialCls[p + 1] : 0u;
            totalBits += classLen[c0 * kNumClasses + c1];
            totalBits += partBits[p][c0];
            if (p + 1 < partCount) totalBits += partBits[p + 1][c1];
        }
        if ((float)totalBits <= targetBits) {
            memcpy(bestCls, trialCls, partCount);
            haveBest = true;
            hiDb = midDb;  // try finer quality
        } else {
            loDb = midDb;  // need fewer bits
        }
    }
    if (!haveBest) {
        Impl::ClassifyPartitions(partFloor, partPeakSpec, partPeakInter, partCount,
                                 (float)std::pow(10.0, hiDb / 20.0), bestCls);
    }
    impl_->EmitResidue(inter, bestCls, partCount, bw);

    impl_->bitsReservoir = std::clamp(impl_->bitsReservoir + (avgBits - (float)bw.Bits()), -avgBits * 4.0f, avgBits * 4.0f);
    const std::vector<uint8_t>& bytes = bw.BytesVector();
    packet.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    return !packet.empty();
}

}  // namespace cordinal::encode
