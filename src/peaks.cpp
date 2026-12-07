// Waveform peaks and the background service that computes and caches them (see peaks.h). A track
// reduces to kPeakBuckets loudness values and a moodbar; the cache key hashes path+size+time+range
// and the .pk stores a copy of that key, so a collision or a stale file is recomputed, not misread.
// One low-priority worker thread, started by StartPeaks and owned by the file-static PeakService.
#include "sort.h"
#include "peaks.h"

#include "cue.h"
#include "decoder.h"
#include "library.h"

#include <shlobj.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <deque>
#include <emmintrin.h>
#include <functional>
#include <mutex>
#include <optional>
#include <thread>

namespace {

constexpr size_t kFailedCount = 64;
constexpr size_t kMemoryCount = 8;
constexpr size_t kListCount = 256;  // Mood column results kept in memory
constexpr size_t kListQueue = 64;   // Mood column requests waiting; the oldest scrolled away first
constexpr uint64_t kCacheLimit = 20ull << 20;  // bytes of .pk files kept on disk
constexpr unsigned kPruneRetry = 64;           // writes before re-listing a folder that would not shrink
constexpr auto kRequestDelay = std::chrono::milliseconds(400);  // let rapid track changes settle
constexpr auto kProgressInterval = std::chrono::milliseconds(100);
constexpr auto kPreviewBudget = std::chrono::milliseconds(35);
// Version 2 added the RMS levels and version 3 the moodbar; an older file is recomputed rather than read.
constexpr char kMagic[4] = {'C', 'P', 'K', '3'};
constexpr DWORD kFileSize = 4 + 8 + (2 + kMoodBands) * kPeakBuckets;

// Cache key: FNV-1a over the lowercased path, then the file's identity and the range in ms.
uint64_t KeyOf(const std::wstring& path, uint64_t fileSize, uint64_t fileTime, double start, double end) {
    uint64_t h = 1469598103934665603ull;
    auto mix = [&](uint64_t v) { h = (h ^ v) * 1099511628211ull; };
    for (wchar_t c : path) mix((uint64_t)towlower(c));
    mix(fileSize);
    mix(fileTime);
    mix((uint64_t)std::llround(std::max(start, 0.0) * 1000));
    mix((uint64_t)std::llround(std::max(end, 0.0) * 1000));
    return h;
}

// Stored as: magic, key (little endian), kPeakBuckets peak bytes, kPeakBuckets RMS bytes, then the
// moodbar's bass, mid and treble bytes. The key is checked on load so a hash collision or a damaged
// file is simply recomputed.
bool ReadPeakFile(const std::wstring& file, uint64_t key, Peaks& out) {
    HANDLE h = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    unsigned char buf[kFileSize];
    DWORD got = 0;
    bool ok = ReadFile(h, buf, sizeof(buf), &got, nullptr) && got == kFileSize;
    CloseHandle(h);
    if (!ok || std::memcmp(buf, kMagic, 4) != 0) return false;
    uint64_t stored = 0;
    for (int i = 7; i >= 0; --i) stored = stored << 8 | buf[4 + i];
    if (stored != key) return false;
    std::memcpy(out.v, buf + 12, kPeakBuckets);
    std::memcpy(out.rms, buf + 12 + kPeakBuckets, kPeakBuckets);
    std::memcpy(out.mood, buf + 12 + 2 * kPeakBuckets, sizeof(out.mood));
    return true;
}

bool WritePeakFile(const std::wstring& file, uint64_t key, const Peaks& p) {
    unsigned char buf[kFileSize];
    std::memcpy(buf, kMagic, 4);
    for (int i = 0; i < 8; ++i) buf[4 + i] = (unsigned char)(key >> (8 * i));
    std::memcpy(buf + 12, p.v, kPeakBuckets);
    std::memcpy(buf + 12 + kPeakBuckets, p.rms, kPeakBuckets);
    std::memcpy(buf + 12 + 2 * kPeakBuckets, p.mood, sizeof(p.mood));
    // A temp name unique to this thread: two workers may store the same key at once.
    std::wstring tmp = file + L"." + std::to_wstring(GetCurrentThreadId()) + L".tmp";
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    bool ok = WriteFile(h, buf, sizeof(buf), &written, nullptr) && written == sizeof(buf);
    CloseHandle(h);
    if (!ok || !MoveFileExW(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    return true;
}

struct CacheEntry {
    std::wstring file;
    uint64_t size;
    FILETIME written;
};

// Deletes the oldest .pk files until the folder is under kCacheLimit, and returns what is left.
// Returns quickly when the folder is already under budget, so the caller decides when to look.
uint64_t PruneCache(const std::wstring& dir) {
    std::vector<CacheEntry> entries;
    uint64_t total = 0;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + kPathSep + L"*.pk").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        uint64_t size = (uint64_t)fd.nFileSizeHigh << 32 | fd.nFileSizeLow;
        entries.push_back({dir + kPathSep + fd.cFileName, size, fd.ftLastWriteTime});
        total += size;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    if (total <= kCacheLimit) return total;
    SortObjects(entries.begin(), entries.end(), [](const CacheEntry& a, const CacheEntry& b) {
        return CompareFileTime(&a.written, &b.written) < 0;
    });
    for (const auto& e : entries) {
        if (total <= kCacheLimit) break;
        if (DeleteFileW(e.file.c_str())) total -= e.size;
    }
    return total;
}

}  // namespace

// ---------------------------------------------------------------------------
// Decoding

bool PreviewPeaks(Decoder& dec, double start, double seconds, Peaks& out, const std::atomic<bool>* cancel) {
    if (!dec.CanPreview() || !dec.Rate() || !(seconds > 0) || !std::isfinite(seconds)) return false;
    constexpr int count = 32;
    struct Sample { double at; uint8_t peak, rms; double bands[kMoodBands]; };
    std::array<Sample, count> samples{};
    const auto deadline = std::chrono::steady_clock::now() + kPreviewBudget;
    float buf[4096 * 2];
    int sampled = 0;
    for (int i = 0; i < count; ++i) {
        if ((cancel && cancel->load(std::memory_order_relaxed)) ||
            (i >= 4 && std::chrono::steady_clock::now() >= deadline)) break;
        // Visit the middle, beginning, and then progressively smaller gaps, so an interrupted
        // preview still covers the whole song rather than just its first few seconds.
        unsigned bits = (unsigned)i ^ 1u, index = 0;
        for (int bit = 0; bit < 5; ++bit) { index = (index << 1) | (bits & 1); bits >>= 1; }
        double offset = seconds * (index + 0.5) / count;
        double position = start + offset;
        if (!dec.PreviewSeek(position) || position < start || position >= start + seconds) continue;
        size_t frames = (size_t)std::min<double>({4096.0, (double)std::max(1u, dec.Rate() / 50),
                                                   (start + seconds - position) * dec.Rate()});
        size_t n = dec.Read(buf, frames);
        if (!n) continue;
        float peak = 0;
        double squares = 0;
        for (size_t j = 0; j < n * 2; ++j) peak = std::max(peak, std::fabs(buf[j])), squares += (double)buf[j] * buf[j];
        Sample& sample = samples[sampled++];
        sample = {(position - start) / seconds, CompandPeak(peak), CompandPeak((float)std::sqrt(squares / (n * 2)))};
        MoodSplit split;  // a fresh split per read: the reads are far apart
        split.Begin(dec.Rate());
        split.Add(buf, n, sample.bands);
        for (double& band : sample.bands) band /= n;
    }
    if (sampled < 2 || (cancel && cancel->load(std::memory_order_relaxed))) return false;
    SortObjects(samples.begin(), samples.begin() + sampled, [](const Sample& a, const Sample& b) { return a.at < b.at; });
    int right = 0;
    std::vector<double> energy(kPeakBuckets * kMoodBands);
    for (int i = 0; i < kPeakBuckets; ++i) {
        double at = (i + 0.5) / kPeakBuckets;
        while (right < sampled - 1 && samples[right].at < at) ++right;
        const Sample& a = samples[std::max(0, right - 1)];
        const Sample& b = samples[right];
        double fraction = a.at == b.at ? 0 : std::clamp((at - a.at) / (b.at - a.at), 0.0, 1.0);
        out.v[i] = (uint8_t)std::lround(a.peak + (b.peak - a.peak) * fraction);
        out.rms[i] = (uint8_t)std::lround(a.rms + (b.rms - a.rms) * fraction);
        for (int band = 0; band < kMoodBands; ++band)
            energy[i * kMoodBands + band] = a.bands[band] + (b.bands[band] - a.bands[band]) * fraction;
    }
    FillMood(energy.data(), out);
    return true;
}

static bool ComputePeaksImpl(const std::wstring& path, double start, double end, Peaks& out,
                             const std::atomic<bool>* cancel, const std::function<void(const Peaks&)>* progress,
                             const std::function<bool()>* waitForSettled) {
    if (cancel && cancel->load(std::memory_order_relaxed)) return false;
    // [start, end) is in seconds of the file itself. For a CUE track that is the track's range
    // of it, which the caller resolves (app_waveform.cpp Request): mapping the track's offset
    // here as well would decode past the track - or nothing at all.
    std::wstring error;
    auto dec = OpenDecoder(AudioFileOf(path), 48000, error);
    if (!dec || !dec->Rate()) return false;
    const unsigned rate = dec->Rate();
    if (start < 0) start = 0;
    if (end > 0 && end <= start) return false;
    // Seconds to read; zero or negative when the length isn't known.
    double seconds = end > 0 ? end - start : dec->Duration() - start;
    uint64_t limit = seconds > 0 ? (uint64_t)(seconds * rate) : UINT64_MAX;
    Peaks preview{};
    bool sampled = progress && PreviewPeaks(*dec, start, seconds, preview, cancel);
    if (cancel && cancel->load(std::memory_order_relaxed)) return false;
    if (sampled) (*progress)(preview);
    if ((start > 0 || (progress && dec->CanPreview())) && !dec->Seek(start)) return false;
    if (waitForSettled && !(*waitForSettled)()) return false;
    PeakAccumulator acc;
    acc.Begin(seconds > 0 ? limit : 0, rate);
    float buf[4096 * 2];
    uint64_t done = 0;
    auto nextProgress = std::chrono::steady_clock::time_point{};
    while (done < limit && !(cancel && cancel->load(std::memory_order_relaxed))) {
        size_t want = (size_t)std::min<uint64_t>(4096, limit - done);
        size_t n = dec->Read(buf, want);
        if (!n) break;
        acc.Add(buf, n);
        done += n;
        if (progress && seconds > 0 && std::chrono::steady_clock::now() >= nextProgress) {
            Peaks partial{};
            if (acc.Preview(partial)) {
                if (sampled) {
                    int covered = std::min(kPeakBuckets, (int)std::ceil((long double)done * kPeakBuckets / limit));
                    std::copy(partial.v, partial.v + covered, preview.v);
                    std::copy(partial.rms, partial.rms + covered, preview.rms);
                    for (int band = 0; band < kMoodBands; ++band)
                        std::copy(partial.mood[band], partial.mood[band] + covered, preview.mood[band]);
                    (*progress)(preview);
                } else (*progress)(partial);
            }
            nextProgress = std::chrono::steady_clock::now() + kProgressInterval;
        }
    }
    if (cancel && cancel->load(std::memory_order_relaxed)) return false;
    return acc.Finish(out);
}

bool ComputePeaks(const std::wstring& path, double start, double end, Peaks& out, const std::atomic<bool>* cancel) {
    return ComputePeaksImpl(path, start, end, out, cancel, nullptr, nullptr);
}

// ---------------------------------------------------------------------------
// PeakAccumulator

void PeakAccumulator::Begin(uint64_t totalFrames, unsigned rate) {
    maxima_.clear();
    maxima_.reserve(kMaxBlocks);
    squares_.clear();
    squares_.reserve(kMaxBlocks);
    bands_.clear();
    bands_.reserve(kMaxBlocks * kMoodBands);
    split_.Begin(rate);
    inBlock_ = 0;
    blockMax_ = 0;
    blockSquares_ = 0;
    std::fill_n(blockBands_, kMoodBands, 0.0);
    totalFrames_ = totalFrames;
    // Start with about four blocks per bucket when the length is known.
    blockFrames_ = totalFrames ? std::max<uint64_t>(1, totalFrames / (kPeakBuckets * 4)) : 512;
}

bool PeakAccumulator::Preview(Peaks& out) const {
    if (!totalFrames_ || (maxima_.empty() && !inBlock_)) return false;
    std::memset(out.v, 0, sizeof(out.v));
    std::memset(out.rms, 0, sizeof(out.rms));
    // Each bucket's mean band energy over the blocks that reach it; buckets not decoded stay unknown.
    std::vector<double> energy(kPeakBuckets * kMoodBands, -1.0);
    std::vector<int> blocks(kPeakBuckets);
    for (size_t i = 0; i < maxima_.size() + (inBlock_ != 0); ++i) {
        const uint64_t start = (uint64_t)i * blockFrames_;
        if (start >= totalFrames_) break;
        const uint64_t length = i < maxima_.size() ? blockFrames_ : inBlock_;
        const uint64_t end = start + std::min(totalFrames_ - start, length);
        const int first = std::min(kPeakBuckets - 1, (int)((long double)start * kPeakBuckets / totalFrames_));
        const int last = std::min(kPeakBuckets - 1, (int)std::ceil((long double)end * kPeakBuckets / totalFrames_) - 1);
        const uint8_t peak = CompandPeak(i < maxima_.size() ? maxima_[i] : blockMax_);
        const uint8_t rms = CompandPeak((float)std::sqrt(i < squares_.size() ? squares_[i] : blockSquares_ / inBlock_));
        for (int bucket = first; bucket <= last; ++bucket) {
            out.v[bucket] = std::max(out.v[bucket], peak);
            out.rms[bucket] = std::max(out.rms[bucket], rms);
            double* e = &energy[bucket * kMoodBands];
            if (!blocks[bucket]++) std::fill_n(e, kMoodBands, 0.0);
            for (int band = 0; band < kMoodBands; ++band)
                e[band] += i < maxima_.size() ? bands_[i * kMoodBands + band] : blockBands_[band] / inBlock_;
        }
    }
    for (int bucket = 0; bucket < kPeakBuckets; ++bucket)
        if (blocks[bucket])
            for (int band = 0; band < kMoodBands; ++band) energy[bucket * kMoodBands + band] /= blocks[bucket];
    FillMood(energy.data(), out);
    return true;
}

// The per-frame loop uses SSE scalar intrinsics because this file builds without inlining, where
// std::max is a call. maxss(x, y) is `x > y ? x : y`, exactly std::max(y, x)'s choice, NaN included
// (a NaN left sample hides the right one, as it always did).
void PeakAccumulator::Add(const float* stereo, size_t frames) {
    const __m128 magnitude = _mm_castsi128_ps(_mm_set1_epi32(0x7FFFFFFF));
    while (frames) {
        size_t count = (size_t)std::min<uint64_t>(frames, blockFrames_ - inBlock_);
        const float* end = stereo + count * 2;
        __m128 maximum = _mm_set_ss(blockMax_);
        __m128d squares = _mm_setzero_pd();
        for (; stereo != end; stereo += 2) {
            const __m128 left = _mm_load_ss(stereo), right = _mm_load_ss(stereo + 1);
            const __m128 louder = _mm_max_ss(_mm_and_ps(right, magnitude), _mm_and_ps(left, magnitude));
            maximum = _mm_max_ss(louder, maximum);
            // In float, as `l * l + r * r` is, then added in double.
            const __m128 power = _mm_add_ss(_mm_mul_ss(left, left), _mm_mul_ss(right, right));
            squares = _mm_add_sd(squares, _mm_cvtss_sd(squares, power));
        }
        blockMax_ = _mm_cvtss_f32(maximum);
        blockSquares_ += _mm_cvtsd_f64(squares) * 0.5;
        split_.Add(end - count * 2, count, blockBands_);
        inBlock_ += count;
        frames -= count;
        if (inBlock_ == blockFrames_) Push();
    }
}

void PeakAccumulator::Push() {
    maxima_.push_back(blockMax_);
    squares_.push_back(blockSquares_ / inBlock_);
    for (double& band : blockBands_) bands_.push_back(band / inBlock_), band = 0;
    blockMax_ = 0;
    blockSquares_ = 0;
    inBlock_ = 0;
    if (maxima_.size() == kMaxBlocks) Merge();
}

// Halves the number of blocks by keeping the larger peak and the mean power of each pair, so
// memory stays bounded.
void PeakAccumulator::Merge() {
    // Push only calls this with the even kMaxBlocks count.
    for (size_t i = 0; i < kMaxBlocks / 2; ++i) {
        maxima_[i] = std::max(maxima_[2 * i], maxima_[2 * i + 1]);
        squares_[i] = (squares_[2 * i] + squares_[2 * i + 1]) / 2;
        for (int band = 0; band < kMoodBands; ++band)
            bands_[i * kMoodBands + band] = (bands_[2 * i * kMoodBands + band] + bands_[(2 * i + 1) * kMoodBands + band]) / 2;
    }
    maxima_.resize(kMaxBlocks / 2);
    squares_.resize(kMaxBlocks / 2);
    bands_.resize(kMaxBlocks / 2 * kMoodBands);
    blockFrames_ *= 2;
}

bool PeakAccumulator::Finish(Peaks& out) {
    if (inBlock_) Push();
    if (maxima_.empty()) return false;
    size_t n = maxima_.size();
    std::vector<double> energy(kPeakBuckets * kMoodBands);
    for (size_t i = 0; i < kPeakBuckets; ++i) {
        size_t lo = i * n / kPeakBuckets, hi = std::max(lo + 1, (i + 1) * n / kPeakBuckets);
        float m = 0;
        double power = 0;
        for (size_t k = lo; k < hi; ++k) {
            m = std::max(m, maxima_[k]), power += squares_[k];
            for (int band = 0; band < kMoodBands; ++band) energy[i * kMoodBands + band] += bands_[k * kMoodBands + band];
        }
        out.v[i] = CompandPeak(m);
        out.rms[i] = CompandPeak((float)std::sqrt(power / (hi - lo)));
        for (int band = 0; band < kMoodBands; ++band) energy[i * kMoodBands + band] /= (double)(hi - lo);
    }
    FillMood(energy.data(), out);
    maxima_.clear();
    squares_.clear();
    bands_.clear();
    return true;
}

// ---------------------------------------------------------------------------
// Moodbar

void MoodSplit::Begin(unsigned rate) {
    auto coefficient = [rate](double hz) { return (float)(1 - std::exp(-2 * 3.14159265358979 * hz / std::max(1u, rate))); };
    a = coefficient(250);
    b = coefficient(4000);
    primed = false;
}

void MoodSplit::Add(const float* stereo, size_t frames, double sums[kMoodBands]) {
    if (!frames) return;
    if (!primed) {
        // As if the first sample had always been there: the low-passes hold it, the high-passes 0.
        const float x = (stereo[0] + stereo[1]) * 0.5f;
        bass[0] = bass[1] = midHigh[0] = treble[0] = x;
        midHigh[1] = midLow[0] = midLow[1] = treble[1] = 0;
        primed = true;
    }
    // The states live in locals for the loop: as members they could alias `stereo`, so each
    // sample would store and reload them and wait on that round trip.
    float l1 = bass[0], l2 = bass[1], h1 = midHigh[0], h2 = midHigh[1], m3 = midLow[0], m4 = midLow[1];
    float t1 = treble[0], t2 = treble[1];
    double low = 0, mid = 0, high = 0;
    for (const float* end = stereo + frames * 2; stereo != end; stereo += 2) {
        const float x = (stereo[0] + stereo[1]) * 0.5f;
        l1 += a * (x - l1);
        l2 += a * (l1 - l2);
        h1 += a * (x - h1);
        const float m1 = x - h1;
        h2 += a * (m1 - h2);
        const float m2 = m1 - h2;
        m3 += b * (m2 - m3);
        m4 += b * (m3 - m4);
        t1 += b * (x - t1);
        const float u1 = x - t1;
        t2 += b * (u1 - t2);
        const float u2 = u1 - t2;
        low += (double)l2 * l2;
        mid += (double)m4 * m4;
        high += (double)u2 * u2;
    }
    bass[0] = l1, bass[1] = l2, midHigh[0] = h1, midHigh[1] = h2, midLow[0] = m3, midLow[1] = m4;
    treble[0] = t1, treble[1] = t2;
    sums[kMoodBass] += low;
    sums[kMoodMid] += mid;
    sums[kMoodTreble] += high;
    // A long silence would otherwise decay the states into slow denormals.
    for (float* state : {bass, midHigh, midLow, treble})
        for (int i = 0; i < 2; ++i)
            if (std::fabs(state[i]) < 1e-20f) state[i] = 0;
}

void FillMood(const double* energy, Peaks& out) {
    constexpr double kRange = 45;     // dB of detail under the track's ceiling
    constexpr double kSilent = -100;  // dB: quieter than this is silence
    std::memset(out.mood, 0, sizeof(out.mood));
    auto decibels = [](double e) { return e > 0 ? 10 * std::log10(e) : -HUGE_VAL; };
    std::vector<double> levels;
    levels.reserve(kPeakBuckets * kMoodBands);
    for (int i = 0; i < kPeakBuckets * kMoodBands; ++i)
        if (double d = decibels(energy[i]); d > kSilent) levels.push_back(d);
    if (levels.empty()) return;
    // One ceiling for all three bands keeps their balance; at the 97th percentile, the loudest few
    // percent clip rather than set the scale.
    const size_t at = (levels.size() - 1) * 97 / 100;
    std::nth_element(levels.begin(), levels.begin() + at, levels.end());
    const double floor = levels[at] - kRange;
    for (int bucket = 0; bucket < kPeakBuckets; ++bucket)
        for (int band = 0; band < kMoodBands; ++band)
            if (double d = decibels(energy[bucket * kMoodBands + band]); d > kSilent)
                out.mood[band][bucket] = (uint8_t)std::lround(std::clamp((d - floor) / kRange, 0.0, 1.0) * 255);
}

float MoodCenter(const Peaks& p, int buckets) {
    double sum = 0;
    int count = 0;
    for (int i = 0; i < std::min(buckets, kPeakBuckets); ++i)
        if (p.mood[kMoodBass][i] || p.mood[kMoodMid][i] || p.mood[kMoodTreble][i]) {
            sum += (p.mood[kMoodTreble][i] - p.mood[kMoodBass][i]) / 255.0;
            ++count;
        }
    return count ? (float)(sum / count) : 0;
}

MoodTone MoodOf(const Peaks& p, int first, int last, float center, int buckets) {
    buckets = std::clamp(buckets, 1, kPeakBuckets);
    first = std::clamp(first, 0, buckets - 1);
    last = std::clamp(last, first + 1, buckets);
    int sums[kMoodBands] = {}, level = 0;
    for (int i = first; i < last; ++i)
        for (int band = 0; band < kMoodBands; ++band) {
            sums[band] += p.mood[band][i];
            level = std::max(level, (int)p.mood[band][i]);
        }
    MoodTone tone;
    tone.level = level / 255.0f;
    for (int band = 0; band < kMoodBands; ++band) tone.bands[band] = sums[band] / 255.0f / (last - first);
    // A track's balance swings by a few tenths of the scale at most; 2.5 spreads that over the hues.
    if (level) tone.bright = std::clamp((tone.bands[kMoodTreble] - tone.bands[kMoodBass] - center) * 2.5f, -1.0f, 1.0f);
    return tone;
}

float LiveMood::Scale(const float* energy, int buckets, Peaks& out, double seconds) {
    constexpr double kRange = 45, kSilent = -100;
    constexpr double kFallPerSecond = 4.5;  // dB the ceiling sinks after a loud moment
    constexpr double kFollow = 0.03;        // how far a 30 fps frame moves the balance: about a second to settle
    // The first frame counts as one 30 fps frame; a long gap (a stall, a hidden window) as at most three.
    const double frames = last_ < 0 ? 1.0 : std::clamp(seconds - last_, 0.0, 0.1) * 30;
    last_ = seconds;
    const double kFall = kFallPerSecond / 30 * frames;
    const double follow = 1 - std::pow(1 - kFollow, frames);
    buckets = std::clamp(buckets, 0, kPeakBuckets);
    auto decibels = [](double e) { return e > 0 ? 10 * std::log10(e) : -HUGE_VAL; };
    double loudest = -HUGE_VAL;
    for (int i = 0; i < buckets * kMoodBands; ++i) loudest = std::max(loudest, decibels(energy[i]));
    if (loudest > kSilent) {
        ceiling_ = started_ ? std::max(loudest, ceiling_ - kFall) : loudest;
        started_ = true;
    }
    const double floor = ceiling_ - kRange;
    double balance = 0;
    int lit = 0;
    for (int i = 0; i < buckets; ++i) {
        for (int band = 0; band < kMoodBands; ++band) {
            double d = decibels(energy[i * kMoodBands + band]);
            out.mood[band][i] =
                started_ && d > kSilent ? (uint8_t)std::lround(std::clamp((d - floor) / kRange, 0.0, 1.0) * 255) : 0;
        }
        if (out.mood[kMoodBass][i] || out.mood[kMoodMid][i] || out.mood[kMoodTreble][i]) {
            balance += (out.mood[kMoodTreble][i] - out.mood[kMoodBass][i]) / 255.0;
            ++lit;
        }
    }
    if (lit) center_ += (balance / lit - center_) * follow;
    return (float)center_;
}

const Peaks& SongPeaks::Get(const Peaks& peaks, bool smooth, int radius) {
    if (!valid_ || smooth != smooth_ || radius != radius_ || std::memcmp(&peaks, &source_, sizeof(Peaks)) != 0) {
        source_ = peaks;
        smooth_ = smooth;
        radius_ = radius;
        valid_ = true;
        if (smooth) SmoothPeaks(source_, smoothed_, radius);
        center_ = MoodCenter(smooth ? smoothed_ : source_);
    }
    return smooth ? smoothed_ : source_;
}

void SmoothPeaks(const Peaks& in, Peaks& out, int radius) {
    if (&in == &out) {
        Peaks copy = in;
        SmoothPeaks(copy, out, radius);
        return;
    }
    // Two box blurs make a soft bell: outlines round off and neighbouring colours blend.
    radius = std::clamp(radius, 0, kPeakBuckets / 4);
    auto blur = [radius](const uint8_t* from, uint8_t* to) {
        uint8_t temp[kPeakBuckets];
        const uint8_t* source = from;
        for (uint8_t* target : {temp, to}) {
            int sum = 0, count = 0;
            for (int i = -radius; i < kPeakBuckets + radius; ++i) {
                if (int add = i + radius; add < kPeakBuckets) sum += source[add], ++count;
                if (int drop = i - radius - 1; drop >= 0) sum -= source[drop], --count;
                if (i >= 0 && i < kPeakBuckets) target[i] = (uint8_t)((sum + count / 2) / std::max(1, count));
            }
            source = temp;
        }
    };
    blur(in.v, out.v);
    blur(in.rms, out.rms);
    for (int band = 0; band < kMoodBands; ++band) blur(in.mood[band], out.mood[band]);
}

namespace {

Rgb MixRgb(Rgb a, Rgb b, int percent) {  // `percent` of the way from a to b
    Rgb out = 0;
    for (int shift : {16, 8, 0}) {
        int x = (a >> shift) & 0xFF, y = (b >> shift) & 0xFF;
        out |= (Rgb)(x + (y - x) * percent / 100) << shift;
    }
    return out;
}

double Luma(Rgb c) { return 0.299 * (c >> 16 & 0xFF) + 0.587 * (c >> 8 & 0xFF) + 0.114 * (c & 0xFF); }

// What has not played yet: the colour mostly grayed, then pulled toward the background.
Rgb Unplayed(Rgb c, Rgb background) {
    return MixRgb(MixRgb(c, (Rgb)std::lround(Luma(c)) * 0x010101, 65), background, 45);
}

struct Hsl {
    double h, s, l;  // h 0..360, s and l 0..1
};

Hsl ToHsl(Rgb c) {
    double r = (c >> 16 & 0xFF) / 255.0, g = (c >> 8 & 0xFF) / 255.0, b = (c & 0xFF) / 255.0;
    double hi = std::max({r, g, b}), lo = std::min({r, g, b}), l = (hi + lo) / 2, d = hi - lo;
    if (d <= 0) return {0, 0, l};
    double s = d / (1 - std::fabs(2 * l - 1));
    double h = hi == r ? std::fmod((g - b) / d + 6, 6.0) : hi == g ? (b - r) / d + 2 : (r - g) / d + 4;
    return {h * 60, s, l};
}

Rgb FromHsl(Hsl c) {
    double h = std::fmod(std::fmod(c.h, 360.0) + 360, 360.0) / 60, chroma = (1 - std::fabs(2 * c.l - 1)) * c.s;
    double x = chroma * (1 - std::fabs(std::fmod(h, 2.0) - 1)), m = c.l - chroma / 2;
    double rgb[3] = {};
    // Per 60-degree sector: the channel that takes the chroma, then the one that takes x.
    const int order[6][2] = {{0, 1}, {1, 0}, {1, 2}, {2, 1}, {2, 0}, {0, 2}};
    const int sector = std::clamp((int)h, 0, 5);
    rgb[order[sector][0]] = chroma, rgb[order[sector][1]] = x;
    auto byte = [m](double v) { return (Rgb)std::clamp(std::lround((v + m) * 255), 0L, 255L); };
    return byte(rgb[0]) << 16 | byte(rgb[1]) << 8 | byte(rgb[2]);
}

// The hue turn can land on a shade the background swallows (yellow on white): move the lightness
// away from the background until it stands out as much as an accent must.
Rgb StandOut(Hsl tone, Rgb background, bool darkBackground) {
    Rgb full = FromHsl(tone);
    for (int step = 0; step < 34 && Contrast(full, background) < 3; ++step) {
        tone.l = std::clamp(tone.l + (darkBackground ? 0.03 : -0.03), 0.0, 1.0);
        full = FromHsl(tone);
    }
    return full;
}

}  // namespace

Rgb WaveColorOn(int choice, Rgb background) {
    // Hues in WaveColors order from Red; Grey, Black and White take no saturation.
    static constexpr double kHueOf[] = {0, 28, 50, 125, 175, 215, 270, 325, 0, 0, 0};
    static_assert(std::size(kHueOf) == kWaveColorChoices - 1);
    if (choice <= kWaveTheme || choice >= kWaveColorChoices) return kNoRgb;
    const bool darkBackground = ToHsl(background).l < 0.5;
    if (choice == kWaveBlack) return StandOut({0, 0.0, 0.05}, background, darkBackground);
    if (choice == kWaveWhite) return StandOut({0, 0.0, 1.0}, background, darkBackground);
    const Hsl tone{kHueOf[choice - 1], choice == kWaveGrey ? 0.0 : 0.85, darkBackground ? 0.62 : 0.42};
    return StandOut(tone, background, darkBackground);
}

Rgb FadedWaveColor(Rgb played, Rgb background) {
    return MixRgb(played, background, 60);
}

void MoodPalette::Make(Rgb accentColor, Rgb backgroundColor, int colors) {
    accent = accentColor;
    background = backgroundColor;
    scheme = colors;
    const bool darkBackground = ToHsl(background).l < 0.5;
    const Hsl base = ToHsl(accent);
    const double light = darkBackground ? 0.6 : 0.42, away = darkBackground ? 1 : -1;
    // A grey, black or white base has no hue to turn: Theme then varies it as Single colour does.
    const int kind = scheme == kMoodTheme && base.s < 0.05 ? kMoodSingle : scheme;
    for (int h = 0; h < kHues; ++h) {
        const double side = 2.0 * h / (kHues - 1) - 1;  // -1 the bassiest hue, 1 the most treble
        const double t = (side + 1) * 0.5;              // 0 bass .. 1 treble
        Hsl tone = base;
        switch (kind) {
            // Vivid runs most of the wheel either side of the base.
            case kMoodVivid: tone = {base.h + 120 * side, 1.0, light}; break;
            case kMoodWarm: tone = {380 + 35 * side, 0.95, darkBackground ? 0.58 : 0.45}; break;  // red..yellow
            case kMoodCool: tone = {218 - 48 * side, 0.85, light}; break;                         // violet..teal
            // Blue and orange stay apart under protan, deutan and tritan vision; the middle is grey.
            case kMoodColorBlind: tone = {side < 0 ? 212.0 : 32.0, 0.12 + 0.83 * std::fabs(side), light}; break;
            case kMoodBlack:
                // Obsidian noir: deep onyx bass through gunmetal to crisp silver on dark, or charcoal to pitch ink on light.
                tone = {228.0, 0.07 * (1.0 - t), darkBackground ? (0.34 + 0.46 * t) : (0.36 - 0.34 * t)};
                break;
            case kMoodWhite:
                // Crystalline snow: pearl mist to blinding white on dark, or frost silver to cool slate on light.
                tone = {215.0, 0.08 * (1.0 - t), darkBackground ? (0.62 + 0.38 * t) : (0.53 - 0.27 * t)};
                break;
            case kMoodSingle:
                if (base.s < 0.05) {
                    // Achromatic bases span a full monochrome sweep tailored to obsidian, grey, or snow white.
                    double lo = 0, hi = 0;
                    if (darkBackground) {
                        if (base.l > 0.82) lo = 0.58, hi = 1.0;
                        else if (base.l < 0.58) lo = 0.34, hi = 0.80;
                        else lo = 0.44, hi = 0.90;
                    } else {
                        if (base.l < 0.22) lo = 0.40, hi = 0.02;
                        else if (base.l > 0.46) lo = 0.53, hi = 0.24;
                        else lo = 0.50, hi = 0.14;
                    }
                    tone = {0, 0, lo + (hi - lo) * t};
                } else {
                    tone.s = std::max(base.s, 0.6);
                    tone.l = std::clamp(base.l + away * 0.12 * side, 0.0, 1.0);
                }
                break;
            // Theme keeps the base's hue but always reads as a colour, turning 60 degrees either way.
            default: tone = {base.h + 60 * side, std::max(base.s, 0.85), base.l}; break;
        }
        const Rgb full = StandOut(tone, background, darkBackground);
        for (int l = 0; l < kLevels; ++l) {
            played[h][l] = MixRgb(background, full, 55 + 45 * l / (kLevels - 1));
            rest[h][l] = Unplayed(played[h][l], background);
        }
    }
}

Rgb MoodPalette::Pick(MoodTone tone, bool isPlayed) const {
    if (!(tone.level > 0)) return background;  // silence
    if (scheme == kMoodSpectrum) {
        // The bands as channels, the strongest at full, quantized to eight steps each so a paint
        // still uses a bounded set of colours; quiet moments darken toward black.
        const float top = std::max({tone.bands[0], tone.bands[1], tone.bands[2], 1e-6f});
        const float strength = 0.35f + 0.65f * std::min(tone.level, 1.0f);
        Rgb c = 0;
        for (int band = 0; band < kMoodBands; ++band) {
            float v = tone.bands[band] / top;
            v *= v;  // squared, so the leading band shows instead of every slice going white
            c = c << 8 | (Rgb)std::lround(std::round(v * strength * 7) / 7 * 255);
        }
        return isPlayed ? c : Unplayed(c, background);
    }
    const int h = std::clamp((int)std::lround((tone.bright + 1) * (kHues - 1) / 2), 0, kHues - 1);
    const int l = std::clamp((int)std::ceil(tone.level * kLevels) - 1, 0, kLevels - 1);
    return isPlayed ? played[h][l] : rest[h][l];
}

// ---------------------------------------------------------------------------
// Background service

namespace {

struct Job {
    uint32_t id;
    uint64_t key;
    std::wstring path;
    double start, end;
    std::chrono::steady_clock::time_point ready;
};

struct CachedPeaks {
    uint64_t key;
    Peaks peaks;
};

// Owns the one worker thread and the memory/disk peak cache. mx_ guards every member; disk I/O
// happens outside the lock, so the cache is re-checked after it. Stop() joins the thread.
class PeakService {
public:
    ~PeakService() { Stop(); }

    void Start(HWND notify, UINT msg, const std::wstring& dir) {
        Stop();
        {
            std::lock_guard<std::mutex> lock(mx_);
            notify_ = notify;
            msg_ = msg;
            dir_ = dir;
        }
        SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
        stop_ = false;  // the worker starts with the first job (StartWorker); it lists the cache
    }

    void Stop() {
        {
            std::lock_guard<std::mutex> lock(mx_);
            stop_ = true;
            cancel_ = true;
            jobs_.clear();
            prefetch_.reset();
            list_.clear();
            listCache_.clear();
            nextList_ = 0;
            failed_.clear();
            dir_.clear();
            cacheCount_ = nextCache_ = 0;
            pruned_ = false;
            cacheBytes_ = 0;
            current_ = 0;
            currentId_ = 0;
            currentPrefetch_ = currentList_ = false;
            progressId_ = 0;
            queuedBefore_ = false;
            workerActive_ = false;
            exited_.clear();
        }
        std::vector<std::thread> all;
        {
            std::lock_guard<std::mutex> lock(mx_);
            all.swap(threads_);
        }
        cv_.notify_all();
        for (auto& t : all) if (t.joinable()) t.join();
    }

    void Cancel() {
        {
            std::lock_guard<std::mutex> lock(mx_);
            jobs_.clear();
            prefetch_.reset();
            cancel_ = true;
        }
        cv_.notify_one();
    }

    void ClearCache() {
        {
            std::lock_guard<std::mutex> lock(mx_);
            jobs_.clear();
            prefetch_.reset();
            list_.clear();
            std::vector<CachedPeaks>().swap(listCache_);
            nextList_ = 0;
            failed_.clear();
            failed_.shrink_to_fit();
            cacheCount_ = nextCache_ = 0;
            cacheBytes_ = 0;
            pruned_ = false;
            cancel_ = true;
        }
        cv_.notify_one();
    }

    void TrimMemory() {
        std::lock_guard<std::mutex> lock(mx_);
        std::vector<CachedPeaks>().swap(listCache_);
        nextList_ = 0;
        if (failed_.empty()) failed_.shrink_to_fit();
    }

    bool Get(const std::wstring& path, uint64_t size, uint64_t time, double start, double end, Peaks& out,
             uint32_t& requestId) {
        requestId = 0;
        uint64_t key = KeyOf(path, size, time, start, end);
        std::wstring dir;
        {
            std::lock_guard<std::mutex> lock(mx_);
            if (!running()) return false;
            if (std::erase_if(jobs_, [&](const Job& j) { return j.key != key; })) cv_.notify_one();
            if (currentId_ && current_ != key && (!currentPrefetch_ || currentList_)) { cancel_ = true; cv_.notify_one(); }
            if (ReadMemory(key, out)) return true;
            if (std::find(failed_.begin(), failed_.end(), key) != failed_.end()) return false;
            if (currentId_ && current_ == key && !cancel_) {
                currentPrefetch_ = currentList_ = false;
                requestId = currentId_;
                return false;
            }
            for (const Job& j : jobs_)
                if (j.key == key) {
                    requestId = j.id;
                    return false;
                }
            dir = dir_;
        }
        bool hit = ReadPeakFile(dir + kPathSep + KeyName(key), key, out);
        std::vector<std::thread> dead;
        {
            std::lock_guard<std::mutex> lock(mx_);
            if (!running()) return hit;
            if (hit) {
                Remember(key, out);
                return true;
            }
            // The worker or a scanner may have finished while disk I/O was in progress.
            if (ReadMemory(key, out)) return true;
            if (std::find(failed_.begin(), failed_.end(), key) != failed_.end()) return false;
            if (currentId_ && current_ == key && !cancel_) {
                currentPrefetch_ = currentList_ = false;
                requestId = currentId_;
                return false;
            }
            for (const Job& j : jobs_)
                if (j.key == key) {
                    requestId = j.id;
                    return false;
                }
            std::erase_if(jobs_, [&](const Job& j) { return j.key != key; });
            if (currentId_ && current_ != key) { cancel_ = true; cv_.notify_one(); }
            const auto now = std::chrono::steady_clock::now();
            const bool rapid = queuedBefore_ && now - lastQueued_ < kRequestDelay;
            lastQueued_ = now;
            queuedBefore_ = true;
            if (prefetch_ && prefetch_->key == key) {
                requestId = prefetch_->id;
                prefetch_->ready = now + (rapid ? kRequestDelay : std::chrono::milliseconds(0));
                jobs_.push_back(std::move(*prefetch_));
                prefetch_.reset();
                StartWorker(dead);
            } else {
                if (!++nextId_) ++nextId_;  // zero means no queued request
                requestId = nextId_;
                jobs_.push_back({requestId, key, path, start, end, now + (rapid ? kRequestDelay : std::chrono::milliseconds(0))});
                StartWorker(dead);
            }
        }
        cv_.notify_one();
        for (auto& t : dead) if (t.joinable()) t.join();
        return false;
    }

    void Prefetch(const std::wstring& path, uint64_t size, uint64_t time, double start, double end) {
        const uint64_t key = KeyOf(path, size, time, start, end);
        std::vector<std::thread> dead;
        {
            std::lock_guard<std::mutex> lock(mx_);
            if (!running()) return;
            Peaks cached{};
            if (ReadMemory(key, cached) || std::find(failed_.begin(), failed_.end(), key) != failed_.end() ||
                (currentId_ && current_ == key && !cancel_) ||
                std::any_of(jobs_.begin(), jobs_.end(), [&](const Job& j) { return j.key == key; }) ||
                (prefetch_ && prefetch_->key == key)) return;
            if (!++nextId_) ++nextId_;
            prefetch_ = Job{nextId_, key, path, start, end, std::chrono::steady_clock::now() + kRequestDelay};
            if (currentList_) cancel_ = true;  // the next track matters more than a list cell
            StartWorker(dead);
        }
        cv_.notify_one();
        for (auto& t : dead) if (t.joinable()) t.join();
    }

    bool List(const std::wstring& path, uint64_t size, uint64_t time, double start, double end, Peaks& out) {
        const uint64_t key = KeyOf(path, size, time, start, end);
        std::vector<std::thread> dead;
        {
            std::lock_guard<std::mutex> lock(mx_);
            if (!running()) return false;
            if (ReadMemory(key, out)) return true;
            for (const CachedPeaks& c : listCache_)
                if (c.key == key) {
                    out = c.peaks;
                    return true;
                }
            if (std::find(failed_.begin(), failed_.end(), key) != failed_.end() || (currentId_ && current_ == key)) return false;
            // Newest first: the rows on screen now come before ones scrolled past.
            std::erase_if(list_, [&](const Job& j) { return j.key == key; });
            if (!++nextId_) ++nextId_;
            list_.push_front({nextId_, key, path, start, end, {}});
            if (list_.size() > kListQueue) list_.pop_back();
            StartWorker(dead);
        }
        cv_.notify_one();
        for (auto& t : dead) if (t.joinable()) t.join();
        return false;
    }

    void CancelPrefetch() {
        {
            std::lock_guard<std::mutex> lock(mx_);
            prefetch_.reset();
            if (currentPrefetch_) cancel_ = true;
        }
        cv_.notify_one();
    }

    bool Progress(uint32_t requestId, Peaks& out) {
        std::lock_guard<std::mutex> lock(mx_);
        if (!requestId || requestId != currentId_ || requestId != progressId_ || cancel_) return false;
        out = progress_;
        return true;
    }

    void Store(const std::wstring& path, uint64_t size, uint64_t time, double start, double end, const Peaks& p) {
        uint64_t key = KeyOf(path, size, time, start, end);
        std::wstring dir;
        {
            std::lock_guard<std::mutex> lock(mx_);
            if (!running()) return;
            Remember(key, p);
            dir = dir_;
        }
        if (WritePeakFile(dir + kPathSep + KeyName(key), key, p)) WroteCacheFile(dir);
    }

private:
    // Called after a cache file is written. The folder is listed only once the bytes it should hold
    // reach the limit; listing and sorting thousands of names every few dozen stores for a folder
    // that was already under budget was the bulk of a long scan's cache work.
    void WroteCacheFile(const std::wstring& dir) {
        if (cacheBytes_.fetch_add(kFileSize, std::memory_order_relaxed) + kFileSize <= kCacheLimit) return;
        const uint64_t left = PruneCache(dir);
        // A folder that would not shrink (a file another program holds open) is retried later,
        // rather than listing the whole folder again on every store.
        cacheBytes_.store(left > kCacheLimit ? kCacheLimit - (uint64_t)kFileSize * (kPruneRetry - 1) : left,
                          std::memory_order_relaxed);
    }

    bool running() const { return !dir_.empty(); }

    // Caller holds mx_; the new thread waits for it. A player that never shows a waveform never
    // starts the thread, and an idle worker exits so it doesn't hold a thread stack and COM state
    // between songs.
    void StartWorker(std::vector<std::thread>& dead) {
        if (!exited_.empty()) {
            for (auto it = threads_.begin(); it != threads_.end();) {
                auto done = std::find(exited_.begin(), exited_.end(), it->get_id());
                if (done != exited_.end()) {
                    dead.push_back(std::move(*it));
                    it = threads_.erase(it);
                    exited_.erase(done);
                } else {
                    ++it;
                }
            }
        }
        if (!stop_ && !workerActive_) {
            workerActive_ = true;
            threads_.emplace_back(&PeakService::Run, this);
        }
    }

    // Caller holds mx_. Entries are replaced in insertion order.
    bool ReadMemory(uint64_t key, Peaks& out) const {
        for (size_t i = 0; i < cacheCount_; ++i)
            if (cache_[i].key == key) {
                out = cache_[i].peaks;
                return true;
            }
        return false;
    }

    void Remember(uint64_t key, const Peaks& peaks) {
        std::erase(failed_, key);
        for (size_t i = 0; i < cacheCount_; ++i)
            if (cache_[i].key == key) {
                cache_[i].peaks = peaks;
                return;
            }
        cache_[nextCache_] = {key, peaks};
        nextCache_ = (nextCache_ + 1) % kMemoryCount;
        if (cacheCount_ < kMemoryCount) ++cacheCount_;
    }

    void RememberListed(uint64_t key, const Peaks& peaks) {
        for (CachedPeaks& c : listCache_)
            if (c.key == key) {
                c.peaks = peaks;
                return;
            }
        if (listCache_.size() < kListCount) listCache_.push_back({key, peaks});
        else listCache_[nextList_] = {key, peaks}, nextList_ = (nextList_ + 1) % kListCount;
    }

    static std::wstring KeyName(uint64_t key) {
        wchar_t name[32];
        swprintf_s(name, L"%016llx.pk", (unsigned long long)key);
        return name;
    }

    // Playing-track work takes priority over the one likely-next track, and both over the Mood
    // column's tracks, which yield the moment either arrives. Lowest thread priority keeps every
    // decode out of playback's way.
    void Run() {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
        // Listing the cache folder is this worker's first act, not the UI thread's at startup: a
        // player that never draws a waveform or measures a track never lists it at all.
        bool list = false;
        {
            std::lock_guard<std::mutex> lock(mx_);
            if (!stop_ && !pruned_) {
                pruned_ = true;
                list = true;
            }
        }
        if (list) cacheBytes_.store(PruneCache(dir_), std::memory_order_relaxed);
        bool timedOut = false;
        for (;;) {
            Job job;
            Peaks p{};
            bool cached = false, listed = false;
            std::wstring cacheDir;
            {
                std::unique_lock<std::mutex> lock(mx_);
                if (!cv_.wait_for(lock, std::chrono::seconds(4),
                                  [&] { return stop_ || !jobs_.empty() || prefetch_ || !list_.empty(); })) {
                    if (!stop_) workerActive_ = false;
                    timedOut = true;
                    break;
                }
                if (stop_) break;
                listed = jobs_.empty() && !prefetch_;
                if (listed) {
                    job = std::move(list_.front());
                    list_.pop_front();
                }
                const bool background = jobs_.empty() && !listed;
                const Job& pending = listed ? job : background ? *prefetch_ : jobs_.back();
                const uint32_t latest = pending.id;
                const auto ready = pending.ready;
                if (background && cv_.wait_until(lock, ready, [&] {
                    return stop_ || !jobs_.empty() || !prefetch_ || prefetch_->id != latest;
                }))
                    continue;
                if (background) { job = std::move(*prefetch_); prefetch_.reset(); }
                else if (!listed) { job = std::move(jobs_.back()); jobs_.pop_back(); }
                current_ = job.key;
                currentId_ = job.id;
                currentPrefetch_ = background || listed;
                currentList_ = listed;
                progressId_ = 0;
                cancel_ = false;
                cached = ReadMemory(job.key, p);
                cacheDir = dir_;
            }
            const std::function<void(const Peaks&)> report = [&](const Peaks& preview) {
                HWND notify = nullptr;
                UINT msg = 0;
                {
                    std::lock_guard<std::mutex> lock(mx_);
                    if (stop_ || cancel_ || currentId_ != job.id) return;
                    progress_ = preview;
                    progressId_ = job.id;
                    notify = notify_;
                    msg = msg_;
                }
                if (notify) PostMessageW(notify, msg, job.id, 0);
            };
            const std::function<bool()> waitForSettled = [&] {
                std::unique_lock<std::mutex> lock(mx_);
                cv_.wait_until(lock, job.ready, [&] { return stop_ || cancel_; });
                return !stop_ && !cancel_;
            };
            if (!cached) cached = ReadPeakFile(cacheDir + kPathSep + KeyName(job.key), job.key, p);
            // A list cell has no seek bar to show progress on, and nothing to settle.
            bool ok = cached || ComputePeaksImpl(job.path, job.start, job.end, p, &cancel_, listed ? nullptr : &report,
                                                 listed ? nullptr : &waitForSettled);
            std::wstring dir;
            HWND notify = nullptr;
            UINT msg = 0;
            bool adopted = false;
            {
                std::lock_guard<std::mutex> lock(mx_);
                if (stop_) break;
                // A seek bar request adopted a list job when it asked for the same track.
                adopted = listed && !currentList_;
                current_ = 0;
                currentId_ = 0;
                currentPrefetch_ = currentList_ = false;
                progressId_ = 0;
                if (cancel_) {
                    // A newer track needs the worker; this is not a failed file. A list cell's
                    // track waits for the worker to be free again.
                    if (listed && !adopted) list_.push_front(std::move(job));
                    continue;
                }
                if (!ok) ok = ReadMemory(job.key, p);
                if (ok) {
                    Remember(job.key, p);
                    if (listed) RememberListed(job.key, p);
                } else {
                    // Don't requery a file that can't be decoded: that would loop forever.
                    if (failed_.size() >= kFailedCount) failed_.erase(failed_.begin());
                    failed_.push_back(job.key);
                }
                dir = dir_;
                notify = notify_;
                msg = msg_;
            }
            if (ok && !cached && WritePeakFile(dir + kPathSep + KeyName(job.key), job.key, p)) WroteCacheFile(dir);
            // A list result goes out as request 0, which no seek bar waits on.
            if (notify && (!listed || adopted)) PostMessageW(notify, msg, job.id, 0);
            if (notify && listed) PostMessageW(notify, msg, 0, 0);
        }
        CoUninitialize();
        if (timedOut) {
            std::lock_guard<std::mutex> lock(mx_);
            exited_.push_back(std::this_thread::get_id());
        }
    }

    std::mutex mx_;
    std::condition_variable cv_;
    std::vector<std::thread> threads_;
    std::vector<std::thread::id> exited_;
    bool workerActive_ = false;
    std::atomic<bool> stop_{true};
    std::atomic<bool> cancel_{true};
    HWND notify_ = nullptr;
    UINT msg_ = 0;
    std::wstring dir_;
    std::deque<Job> jobs_;
    std::optional<Job> prefetch_;
    std::deque<Job> list_;                // Mood column requests, newest first
    std::vector<CachedPeaks> listCache_;  // their results, replaced in insertion order
    size_t nextList_ = 0;
    std::vector<uint64_t> failed_;
    std::array<CachedPeaks, kMemoryCount> cache_{};
    Peaks progress_{};
    size_t cacheCount_ = 0, nextCache_ = 0;
    uint64_t current_ = 0;
    bool currentPrefetch_ = false, currentList_ = false;
    uint32_t currentId_ = 0, nextId_ = 0, progressId_ = 0;
    std::chrono::steady_clock::time_point lastQueued_{};
    bool queuedBefore_ = false;
    std::atomic<uint64_t> cacheBytes_{0};  // what the .pk folder should hold, from the last listing
    bool pruned_ = false;                  // that listing happens once, on the worker itself
};

PeakService* g_peaks = nullptr;
PeakService& PeaksSvc() {
    if (!g_peaks) g_peaks = new PeakService();
    return *g_peaks;
}

}  // namespace

void StartPeaks(HWND notify, UINT msg, const std::wstring& cacheDir) { PeaksSvc().Start(notify, msg, cacheDir); }

void StopPeaks() {
    if (g_peaks) g_peaks->Stop();
}

void ClearPeaksCache() {
    if (g_peaks) g_peaks->ClearCache();
}

void CancelPeaks() {
    if (g_peaks) g_peaks->Cancel();
}

void PrefetchPeaks(const std::wstring& path, uint64_t fileSize, uint64_t fileTime, double start, double end) {
    PeaksSvc().Prefetch(path, fileSize, fileTime, start, end);
}

void CancelPeakPrefetch() {
    if (g_peaks) g_peaks->CancelPrefetch();
}

void TrimPeaksMemory() {
    if (g_peaks) g_peaks->TrimMemory();
}

bool GetPeaks(const std::wstring& path, uint64_t fileSize, uint64_t fileTime, double start, double end, Peaks& out,
              uint32_t& requestId) {
    return PeaksSvc().Get(path, fileSize, fileTime, start, end, out, requestId);
}

bool GetPeakProgress(uint32_t requestId, Peaks& out) { return g_peaks && g_peaks->Progress(requestId, out); }

bool ListPeaks(const std::wstring& path, uint64_t fileSize, uint64_t fileTime, double start, double end, Peaks& out) {
    return PeaksSvc().List(path, fileSize, fileTime, start, end, out);
}

void StorePeaks(const std::wstring& path, uint64_t fileSize, uint64_t fileTime, double start, double end, const Peaks& p) {
    PeaksSvc().Store(path, fileSize, fileTime, start, end, p);
}

std::wstring PeaksKeyName(const std::wstring& path, uint64_t fileSize, uint64_t fileTime) {
    wchar_t name[24] = {};
    swprintf_s(name, L"%016llx", (unsigned long long)KeyOf(path, fileSize, fileTime, 0, 0));
    return name;
}

float GlowPulse::Step(const uint8_t* peaks, int buckets, double seconds) {
    if (!peaks || buckets <= 0) return value_;
    // The newest eighth of the window, about 30 ms: what is heard now.
    float level = 0;
    for (int b = buckets - std::max(1, buckets / 8); b < buckets; ++b) level = std::max(level, peaks[b] / 255.0f);
    const float dt = last_ < 0 ? 0.0f : (float)std::clamp(seconds - last_, 0.0, 0.1);
    last_ = seconds;
    if (dt <= 0) return value_;
    // A fast follower that jumps up and falls in about a tenth of a second, against a slow one that
    // learns the music's usual level; the gap between them is the beat.
    fast_ = level > fast_ ? level : fast_ + (level - fast_) * std::min(1.0f, dt * 10);
    slow_ += (level - slow_) * std::min(1.0f, dt * 1.2f);
    const float beat = std::clamp((fast_ - slow_) / std::max(slow_, 0.08f) * 1.6f, 0.0f, 1.0f);
    const float target = std::clamp(0.35f * fast_ + 0.65f * beat, 0.0f, 1.0f);
    value_ = target > value_ ? target : value_ + (target - value_) * std::min(1.0f, dt * 5);
    return value_;
}
