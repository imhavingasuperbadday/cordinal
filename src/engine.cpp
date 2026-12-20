// The playback engine: a decode thread, the output's render thread, and a ring buffer between
// them, driven by commands from the application (engine.h documents the token protocol and the
// events posted back). The decode thread owns the decoder, the tempo stage, the resampler and the
// ring's write end; the render thread owns the ring's read end, the EQ and the effects after it, the
// volume and the fades. Both serialize on ringMx.
#include "engine.h"

#include "asio.h"
#include "audio_output.h"
#include "audio_live.h"
#include "decoder.h"
#include "native_audio.h"
#include "peaks.h"
#include "tags.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>
#include <cstdio>
#include <emmintrin.h>

namespace {

// Keeps the benchmark's rendered samples observable, so the compiler can't drop the render work.
__declspec(noinline) void ObservePipelinePcm(const float* samples,size_t frames) {
    static volatile float sink;
    if (frames) sink=samples[0]+samples[frames*2-1];
}

// A point in the ring where what plays changes: a track start or a seek pushes one. The render
// thread reads the marker in effect at its read position for the gain and duration there, and
// Housekeeping reports the audible track from the marker the device has reached.
struct Marker {
    unsigned long long pos;  // ring frame where the track (or a seek) starts
    unsigned long long token;
    double offset;           // track time at `pos`
    float gain;
    double duration;
    PlayItem item;
    double stretch = 1;  // track seconds per output second: speed times tempo
    bool glide = false;  // the gain came from a quick estimate: move to it slowly (see Render)
    // A DSD stream's payload travels through the ring unchanged (dsd.h): the renderer must hand it
    // on bit for bit, with no gain, fade, EQ, effects, limiter, clipping or scope, and silence it
    // with DSD idle rather than zeros. None is ordinary PCM.
    DsdTransport dsd = DsdTransport::None;
};

struct Command {
    enum Type { Play, SetNext, Stop, Seek, Reopen, Retime } type;
    PlayItem item;
    bool hasItem = false;
    bool paused = false;  // Play: open the track without starting the output
    unsigned long long after = 0;
    double seconds = 0;
    unsigned newRate = 0;
};

// What a PlayItem plays: its file, limited to its range or else looped by the file's loop points
// (read here, on the decode thread). Decode thread only.
std::unique_ptr<Decoder> OpenItem(const PlayItem& item, unsigned rate, int loops, double fade, std::wstring& error) {
    if (item.live) {
        auto decoder = OpenLiveAudio(item.live);
        if (!decoder) {
            error = item.live->Problem();
            if (error.empty()) error = L"The radio stream is unavailable or uses an unsupported format";
        }
        return decoder;
    }
    if (item.start < 0) {  // a CUE track whose sheet is gone (see MakeItem)
        error = L"The CUE sheet for this track is gone";
        return nullptr;
    }
    std::unique_ptr<Decoder> d = OpenDecoder(item.path, rate, error);
    if (!d) return d;
    if (item.start > 0 || item.end > 0) {  // a range turns the loop points off
        d = OpenRange(std::move(d), item.start, item.end);
        if (!d) error = L"Couldn't seek to the track's start";
        if (!d) return nullptr;
    }
    if (item.loopEnd > item.loopStart) {
        const unsigned sourceRate = d->Rate();
        return OpenLooped(std::move(d), (int64_t)std::llround(item.loopStart * sourceRate),
                          (int64_t)std::llround(item.loopEnd * sourceRate), 0, 0);
    }
    if (item.start > 0 || item.end > 0) return d;
    // A sub-track ("file|N") is one song of a game-music file, not the file as a whole.
    int64_t loopStart = 0, loopEnd = 0;
    if (loops <= 0 || item.path.find(L'|') != std::wstring::npos || !ReadLoopPoints(item.path, loopStart, loopEnd))
        return d;
    if (d->Duration() > 0 && (double)loopEnd > d->Duration() * d->Rate()) return d;  // points past the end: ignored
    return OpenLooped(std::move(d), loopStart, loopEnd, loops, fade);
}

// DSD's silent pattern as the float payload the engine carries (dsd.h): two idle bytes for DoP, one
// for ASIO native. A DoP DAC that is fed zeros or nothing drops out of DSD mode and clicks.
inline float DsdIdle(DsdTransport t) {
    return t == DsdTransport::AsioNative ? DsdBytePayload(kDsdIdle) : DopPayload(0x6969);
}

// The real file behind a "file|N" sub-track (a CUE track or a game song) and whether it is DSD.
// A Windows file name can't hold |, so the last one always starts the index.
bool DsdPath(const std::wstring& path, std::wstring& file) {
    file = path;
    if (const size_t bar = file.rfind(L'|'); bar != std::wstring::npos) file.resize(bar);
    const size_t dot = file.rfind(L'.');
    if (dot == std::wstring::npos) return false;
    const std::wstring ext = file.substr(dot + 1);
    return _wcsicmp(ext.c_str(), L"dsf") == 0 || _wcsicmp(ext.c_str(), L"dff") == 0;
}

// The decode-side crossfade (Engine::SetCrossfade). While the decoding track is in its last seconds,
// its output collects here instead of in the ring (Holding); once it has ended (Held), the next
// track's first output is mixed with it as it is written (Mixing), or, with no crossfade to make, it
// is written out as it was (Draining). Decode thread only.
struct CrossfadeTail {
    enum State { None, Holding, Held, Mixing, Draining } state = None;
    std::vector<float> tail;  // interleaved stereo at the output rate
    size_t at = 0;            // frames of the tail already written
    size_t limit = 0;         // the most frames held: the fade's length
    float ratio = 1;          // outgoing gain over incoming gain (the renderer applies the incoming one)
    bool fadeOut = false;     // Draining: the incoming track ended inside the fade, so keep fading
    unsigned long long markerPos = ~0ull;  // the incoming track's marker, where the mix starts

    size_t Frames() const { return tail.size() / 2; }
    void Reset() {
        state = None;
        std::vector<float>().swap(tail);
        at = 0;
        ratio = 1;
        fadeOut = false;
        markerPos = ~0ull;
    }
    // Equal power: the sum stays as loud as either track through the fade.
    static void Weights(size_t i, size_t n, float& out, float& in) {
        const double t = ((double)i + 0.5) / (double)std::max<size_t>(n, 1) * 1.5707963267948966;
        out = (float)std::cos(t);
        in = (float)std::sin(t);
    }
    // Appends to the tail; past the limit (a length that was off), the oldest frames go to `spill`
    // a block at a time. Returns the frames spilled.
    size_t Hold(const float* data, size_t frames, std::vector<float>& spill) {
        tail.insert(tail.end(), data, data + frames * 2);
        if (Frames() <= limit + 16384) return 0;
        const size_t excess = Frames() - limit;
        spill.assign(tail.begin(), tail.begin() + excess * 2);
        tail.erase(tail.begin(), tail.begin() + excess * 2);
        return excess;
    }
    // Mixes the incoming `data` with the tail from `at`, in place; returns the frames mixed.
    size_t Mix(float* data, size_t frames) {
        const size_t total = Frames(), n = std::min(frames, total - at);
        for (size_t i = 0; i < n; ++i) {
            float out, in;
            Weights(at + i, total, out, in);
            const float* a = tail.data() + (at + i) * 2;
            data[i * 2] = data[i * 2] * in + a[0] * out * ratio;
            data[i * 2 + 1] = data[i * 2 + 1] * in + a[1] * out * ratio;
        }
        at += n;
        return n;
    }
    // The rest of the tail into `out` (up to `frames`), faded when fadeOut says so.
    size_t Drain(std::vector<float>& out, size_t frames) {
        const size_t total = Frames(), n = std::min(frames, total - at);
        out.assign(tail.begin() + at * 2, tail.begin() + (at + n) * 2);
        if (fadeOut)
            for (size_t i = 0; i < n; ++i) {
                float w, unused;
                Weights(at + i, total, w, unused);
                out[i * 2] *= w * ratio;
                out[i * 2 + 1] *= w * ratio;
            }
        at += n;
        return n;
    }
};

}  // namespace

std::vector<float> CrossfadePcm(const std::vector<float>& a, const std::vector<float>& b, unsigned rate, double seconds,
                                float gainA, float gainB) {
    std::vector<float> out, spill, chunk;
    CrossfadeTail xf;
    xf.limit = (size_t)std::llround(seconds * rate);
    const size_t framesA = a.size() / 2, framesB = b.size() / 2, block = 2048;
    const size_t holdFrom = framesA > xf.limit ? framesA - xf.limit : 0;
    for (size_t i = 0; i < framesA;) {  // a as the decode thread writes it, held from exactly the fade's start
        size_t n = std::min(block, framesA - i);
        if (xf.state == CrossfadeTail::None && i + n > holdFrom) {
            if (i < holdFrom) n = holdFrom - i;
            else xf.state = CrossfadeTail::Holding;
        }
        if (xf.state == CrossfadeTail::Holding) {
            const size_t spilled = xf.Hold(a.data() + i * 2, n, spill);
            out.insert(out.end(), spill.begin(), spill.begin() + spilled * 2);
        } else out.insert(out.end(), a.begin() + i * 2, a.begin() + (i + n) * 2);
        i += n;
    }
    xf.state = CrossfadeTail::Mixing;
    xf.ratio = gainB > 1e-6f ? gainA / gainB : 1.0f;
    for (size_t i = 0; i < framesB; i += block) {
        const size_t n = std::min(block, framesB - i);
        chunk.assign(b.begin() + i * 2, b.begin() + (i + n) * 2);
        if (xf.state == CrossfadeTail::Mixing) xf.Mix(chunk.data(), n);
        out.insert(out.end(), chunk.begin(), chunk.end());
    }
    if (xf.at < xf.Frames()) {  // b ended inside the fade
        xf.fadeOut = true;
        xf.Drain(chunk, xf.Frames());
        out.insert(out.end(), chunk.begin(), chunk.end());
    }
    return out;
}

float VolumeCurveGain(float slider, int curve) {
    const float s = std::clamp(slider, 0.0f, 1.0f);
    switch (curve) {
        case 1: return s;
        case 2: return s * s * s;
        case 3: return s <= 0.0f ? 0.0f : std::pow(10.0f, (s - 1.0f) * 3.0f);  // 60 dB from the top to just above 0
        default: return s * s;
    }
}

inline bool FiniteFloat(float v) { uint32_t b; memcpy(&b, &v, 4); return (b & 0x7F800000u) != 0x7F800000u; }

void ClipPcm(float* samples, size_t count) {
    const __m128 hi = _mm_set1_ps(1.0f), lo = _mm_set1_ps(-1.0f);
    size_t i = 0;
    for (; i + 4 <= count; i += 4) {
        // MINPS/MAXPS forward their second operand for NaNs. Keeping the input
        // there preserves its bits without a separate comparison and blend.
        __m128 value = _mm_loadu_ps(samples + i);
        _mm_storeu_ps(samples + i, _mm_min_ps(hi, _mm_max_ps(lo, value)));
    }
    for (; i < count; ++i) samples[i] = std::clamp(samples[i], -1.0f, 1.0f);
}

// Single-pass copy (with optional gain), non-finite zeroing and [-1, 1] clamp for the
// steady DSP-bypass render path; matches separate copy -> finite -> ClipPcm bit-for-bit.
void CopySanitizeClip(float* dst, const float* src, size_t count, float gain) {
    const __m128 absMask = _mm_castsi128_ps(_mm_set1_epi32(0x7FFFFFFF));
    const __m128 inf = _mm_set1_ps(std::numeric_limits<float>::infinity());
    const __m128 hi = _mm_set1_ps(1.0f), lo = _mm_set1_ps(-1.0f);
    size_t i = 0;
    if (gain == 1.0f) {
        for (; i + 4 <= count; i += 4) {
            __m128 v = _mm_loadu_ps(src + i);
            v = _mm_and_ps(v, _mm_cmplt_ps(_mm_and_ps(v, absMask), inf));
            _mm_storeu_ps(dst + i, _mm_min_ps(hi, _mm_max_ps(lo, v)));
        }
        for (; i < count; ++i) {
            float v = src[i];
            dst[i] = FiniteFloat(v) ? std::clamp(v, -1.0f, 1.0f) : 0.0f;
        }
    } else {
        const __m128 scale = _mm_set1_ps(gain);
        for (; i + 4 <= count; i += 4) {
            __m128 v = _mm_mul_ps(_mm_loadu_ps(src + i), scale);
            v = _mm_and_ps(v, _mm_cmplt_ps(_mm_and_ps(v, absMask), inf));
            _mm_storeu_ps(dst + i, _mm_min_ps(hi, _mm_max_ps(lo, v)));
        }
        for (; i < count; ++i) {
            float v = src[i] * gain;
            dst[i] = FiniteFloat(v) ? std::clamp(v, -1.0f, 1.0f) : 0.0f;
        }
    }
}

// ---------------------------------------------------------------------------

// Everything the engine owns. Three threads touch it: the UI thread (commands and queries), the
// decode thread and the render thread. Locking is per-subsystem (ringMx for the ring and markers,
// cmdMx for the command queue, eqMx for the EQ), and the small shared flags are atomics.
struct Engine::Impl {
    HWND notify = nullptr;
    AudioOutput out;
    std::mutex outputMx;  // serializes first device creation with UI output requests
    std::atomic<bool> outputStarted{false};
    std::atomic<unsigned> rate{48000};
    std::atomic<unsigned> inputRate{0};  // resampler input rate, for Output()'s bit-perfect query

    // Ring buffer of processed stereo frames, plus track markers. Guarded by ringMx.
    // Invariants: ring holds cap interleaved frames; writePos - readPos is what is buffered;
    // markers are ordered by pos, the front being the one now audible; gains is the per-token
    // ReplayGain applied when a marker is made (and updated in place by SetGain).
    mutable std::mutex ringMx;
    std::vector<float> ring;
    size_t cap = 0;
    unsigned long long writePos = 0, readPos = 0;
    WaveformMotion waveMotion;
    unsigned long long wavePos = 0, waveStart = 0;  // analyzed through here; history starts after a flush
    std::deque<Marker> markers;
    std::unordered_map<unsigned long long, float> gains;
    std::atomic<float> playingGain{1.0f};  // gain of the audible track (for the bit-perfect check)

    // Render thread
    unsigned renderRate = 0;
    float renderStep = 0, renderGlide = 1, renderFollow = 0;
    Equalizer eq;
    std::mutex eqMx;
    EqSettings eqPending;
    std::atomic<bool> eqDirty{false};
    std::atomic<bool> eqActive{false};  // mirrors eq.Active(), which the render thread updates
    std::atomic<float> volume{1.0f};
    // Float steps can round away before the fade reaches unity at high
    // sample rates, leaving every later frame on the scalar mixing path.
    double smoothGain = 0;
    float glideGain = 1;
    // After the EQ, in this order: night mode, loudness compensation, bitcrush, reverb. The limiter
    // follows.
    NightCompressor night;
    LoudnessContour contour;
    Bitcrusher crusher;
    Reverb reverb;
    std::mutex fxMx;  // reverbPending, crushPending
    ReverbSettings reverbPending;
    BitcrushSettings crushPending;
    unsigned fxRate = 0;
    std::atomic<bool> reverbDirty{false}, reverbClear{false}, crushDirty{false};
    std::atomic<bool> loudnessOn{false}, nightOn{false};
    std::atomic<bool> effectsActive{false};  // any of them is changing the sound
    std::atomic<bool> reverbRinging{false};  // a tail is still decaying, so the device keeps running
    // EQ boosts and crossfeed need the same peak protection as ReplayGain, even when ReplayGain is
    // off. The plain EQ-off/ReplayGain-off path keeps its exact samples and has no look-ahead delay.
    PeakLimiter limiter;
    float lastOut[2] = {};  // the last frame rendered, to join the limiter in without a gap
    std::atomic<bool> limiterOn{false};
    std::atomic<float> limiterHeadroom{0};
    float limiterAppliedHeadroom = 0;
    bool limiterActive = false;
    unsigned limiterRate = 0;
    // Apollo's short output history. The render thread never waits for the display's lock. The
    // buffer is made by SetScope: a player that never opens the scope view holds none of it.
    static constexpr size_t kScope = 2048;
    std::atomic<bool> scopeOn{false};
    std::mutex scopeMx;
    std::vector<float> scope;
    size_t scopeAt = 0;
    unsigned scopeRate = 0;
    // Fades (see Render). pauseReq is set by the UI; the rest is guarded by ringMx.
    std::atomic<bool> pauseReq{false};
    bool holdReq = false, held = false;  // holdReq: the decode thread wants silence; held: it's silent
    float ramp = 1.0f;
    std::condition_variable rampCv;
    ULONGLONG silentSince = 0;  // decode thread: when a pause had faded out (see Housekeeping)

    // Decode thread
    std::thread thread;
    std::mutex cmdMx;
    std::mutex liveMx;
    std::shared_ptr<LiveAudioSource> requestedLive;
    std::condition_variable cv;
    std::deque<Command> cmds;
    std::atomic<bool> quit{false};
    std::atomic<int> loopCount{2};       // loop points: passes through the loop (0 = off), see SetLoops
    std::atomic<double> loopFade{8.0};   // seconds of fade-out after the last pass
    std::atomic<double> crossfadeSeconds{0};  // see SetCrossfade
    std::atomic<bool> nativeDsd{false};       // play DSF/DSDIFF as DSD (SetNativeDsd)
    CrossfadeTail xf;
    std::vector<float> xfBuf;  // the mix or spill being written
    double curDuration = 0;    // the decoding track's length in its own seconds, 0 if unknown
    std::unique_ptr<Decoder> dec;
    std::unique_ptr<Decoder> waiting;  // exclusive output: the next track, held until the device can switch rate
    PlayItem waitingItem;
    PlayItem curItem;
    // The decoding track's DSD transport (None for PCM), and the look-ahead track's, so a track
    // boundary can tell a gapless join from a device switch.
    DsdTransport curDsd = DsdTransport::None, waitDsd = DsdTransport::None;
    unsigned waitDsdRate = 0;
    Resampler rs;
    std::vector<float> readBuf, rsOut, tsOut;
    // Speed is the resampler's ratio (pitch follows); tempo is the stretch before it (pitch kept);
    // pitch scales the resampler and divides the stretch so tempo stays exact.
    // Requested by the UI, applied by the decode thread when rates are set up (InitRates).
    std::atomic<double> speedReq{1.0}, tempoReq{1.0}, pitchReq{1.0};
    double speed = 1.0;
    TimeStretch stretch;
    unsigned stretchRate = 0;
    // The quick loudness estimate of a track without ReplayGain data (see Estimate).
    std::unique_ptr<LoudnessMeter> estimator;
    unsigned long long estimateToken = 0;
    size_t estimateFrames = 0;
    unsigned estimateRate = 0;
    std::unordered_map<unsigned long long, double> estimates;  // LUFS by token, guarded by ringMx
    // What the application answered SetNext with: Unknown until it does, then Known (play
    // nextItem) or None (drain and end). Reset each time a track opens.
    enum class Next { Unknown, Known, None } nextState = Next::Unknown;
    PlayItem nextItem;
    Command pendingNext{Command::SetNext};
    bool havePendingNext = false;
    unsigned long long decodingToken = 0;
    double decodedTo = 0;  // seconds into the decoding track, for saying where a damaged file stopped
    bool idle = true, drained = false, endedPosted = false;
    std::atomic<unsigned long long> audible{0};

    std::mutex errMx;
    // Decode look-ahead can fail on several tracks before the UI handles their events.
    std::deque<std::pair<unsigned long long, std::wstring>> errors;

    // Real-time DJ turntable scratch state (allocated ONLY while dragging the disc; freed on EndScratch).
    std::atomic<bool> scratchActive{false};
    std::atomic<double> scratchTargetSec{0.0};
    std::atomic<double> scratchAudibleSec{0.0};
    std::atomic<bool> scratchNeedRefill{false};
    std::mutex scratchMx;
    std::vector<float> scratchBuf;
    double scratchWinStart = 0.0;
    unsigned scratchRate = 48000;
    size_t scratchFrames = 0;
    PlayItem scratchItem;
    double scratchDuration = 0.0;
    // Render-thread-only scratch physics state (reset when scratchInit is false).
    double scratchPlaySec = 0.0;
    double scratchVel = 0.0;
    float scratchGain = 0.0f;
    std::atomic<bool> scratchInit{false};

    void CancelScratch() {
        scratchActive = false;
        scratchNeedRefill = false;
        scratchInit = false;
        std::lock_guard<std::mutex> lock(scratchMx);
        std::vector<float>().swap(scratchBuf);
        scratchFrames = 0;
        scratchItem = PlayItem{};
    }

    static inline float CatmullRom(float y0, float y1, float y2, float y3, float t) {
        float t2 = t * t;
        float t3 = t2 * t;
        return 0.5f * ((2.0f * y1) + (-y0 + y2) * t +
                       (2.0f * y0 - 5.0f * y1 + 4.0f * y2 - y3) * t2 +
                       (-y0 + 3.0f * y1 - 3.0f * y2 + y3) * t3);
    }

    void FillScratchWindow(double centerSec) {
        PlayItem item;
        double dur = 0.0;
        {
            std::lock_guard<std::mutex> lock(scratchMx);
            item = scratchItem;
            dur = scratchDuration;
        }
        if (item.path.empty() || item.live) return;
        std::wstring err;
        std::unique_ptr<Decoder> sdec = OpenItem(item, rate.load(), 0, 0, err);
        if (!sdec) return;
        const unsigned srate = std::max(1u, sdec->Rate());
        double winStart = std::max(0.0, centerSec - 6.0);
        if (dur > 12.0 && winStart > dur - 12.0) winStart = std::max(0.0, dur - 12.0);
        if (!sdec->Seek(winStart)) return;

        const size_t wantFrames = (size_t)srate * 12;  // 12s stereo PCM window (~4.6 MB, freed on release)
        std::vector<float> tmp;
        tmp.reserve(wantFrames * 2);
        std::vector<float> chunk(2048 * 2);
        size_t got = 0;
        while (got < wantFrames && scratchActive.load(std::memory_order_relaxed) && !quit.load()) {
            size_t toRead = std::min<size_t>(2048, wantFrames - got);
            size_t n = sdec->Read(chunk.data(), toRead);
            if (!n) break;
            tmp.insert(tmp.end(), chunk.begin(), chunk.begin() + n * 2);
            got += n;
        }
        if (!scratchActive.load(std::memory_order_relaxed) || got < 4) return;
        std::lock_guard<std::mutex> lock(scratchMx);
        scratchBuf.swap(tmp);
        scratchWinStart = winStart;
        scratchRate = srate;
        scratchFrames = got;
    }

    // ---- helpers

    void Post(EngineEvent e, unsigned long long token) {
        if (notify) PostMessageW(notify, WM_ENGINE, (WPARAM)e, (LPARAM)token);
    }

    bool StartOutput(std::wstring& error) {
        std::lock_guard<std::mutex> lock(outputMx);
        if (outputStarted) return true;
        // A re-open the output did on its own (a new default device, or a DSD stream the device
        // dropped) comes back through Reopen, which re-opens the track at the heard position.
        if (!out.Start([this](float* samples, size_t n, unsigned long long& pos) { return Render(samples, n, pos); },
                       [this](unsigned newRate) {
                           Command c{Command::Reopen};
                           c.newRate = newRate;
                           Enqueue(std::move(c));
                       },
                       error)) {
            out.Stop();
            return false;
        }
        rate = out.Rate();
        eqDirty = true;
        outputStarted = true;
        return true;
    }

    void Enqueue(Command c) {
        if (c.type == Command::Play || c.type == Command::Stop) {
            std::lock_guard<std::mutex> lock(liveMx);
            auto next = c.type == Command::Play ? c.item.live : nullptr;
            if (requestedLive && requestedLive != next) requestedLive->Abort();
            requestedLive = std::move(next);
        }
        {
            std::lock_guard<std::mutex> lock(cmdMx);
            if (c.type == Command::Play || c.type == Command::Stop) {
                std::erase_if(cmds, [](const Command& pending) { return pending.type != Command::Reopen; });
            } else if (c.type == Command::Seek) {
                std::erase_if(cmds, [](const Command& pending) { return pending.type == Command::Seek; });
            } else if (c.type == Command::SetNext) {
                std::erase_if(cmds, [&](const Command& pending) { return pending.type == Command::SetNext && pending.after == c.after; });
            } else if (c.type == Command::Reopen || c.type == Command::Retime) {
                std::erase_if(cmds, [&](const Command& pending) { return pending.type == c.type; });
            }
            cmds.push_back(std::move(c));
        }
        // After the queue lock. The command is already visible to DecodeLoop's first swap,
        // so a wakeup that lands before the thread waits is not lost.
        EnsureDecodeThread();
        cv.notify_one();
    }

    // The decode thread locks cmdMx as soon as it runs, but it only waits on that mutex: the
    // constructor returns while the new thread blocks, so holding cmdMx across the start cannot
    // deadlock. The same lock stops Shutdown from observing a not-yet-joinable thread and
    // returning while a start is still in progress.
    void EnsureDecodeThread() {
        std::lock_guard<std::mutex> lock(cmdMx);
        if (quit.load() || thread.joinable()) return;
        thread = std::thread([this] { DecodeLoop(); });
    }

    void AllocateRing() {
        std::lock_guard<std::mutex> lock(ringMx);
        // 0.65 s of decode look-ahead plus 0.35 s retained behind playback for the live waveform
        // (0.25 s window plus device latency) and scope. RingSpace enforces the 0.65 s limit.
        cap = (size_t)rate.load();
        std::vector<float>(cap * 2).swap(ring);
        readPos = writePos;
        waveMotion = {};
        wavePos = waveStart = writePos;
    }

    const Marker* MarkerAt(unsigned long long pos) const {  // caller holds ringMx
        const Marker* m = nullptr;
        for (const Marker& k : markers) {
            if (k.pos > pos) break;
            m = &k;
        }
        return m;
    }

    // ---- render thread

    // Fades (see Engine::SetPaused) are applied here, to what is rendered. `ramp` falls toward 0
    // while paused or while the decode thread holds the output (BeginHold), per output frame, so
    // it reaches 0 even when the ring is empty. It rises toward 1 per consumed frame, so new audio
    // fades in from its first sample. Outside the fades `ramp` is exactly 1, and the gain multiply
    // leaves the samples untouched. Nothing is consumed while paused at 0.
    // Short enough to feel instantaneous on clicks/seeks while staying click-free.
    static constexpr double kRampSeconds = 0.005;
    // An estimated ReplayGain moves at this many dB per second (see Render), and every other gain
    // or volume change follows over about kGainSeconds.
    static constexpr double kGlideDbPerSecond = 5, kGainSeconds = 1.0 / 96;

    // Multiplies or divides `gain` by `factor` (> 1) toward `target`: an even speed in loudness.
    static float GlideDb(float gain, float target, float factor) {
        if (!(gain > 0.0f)) return target;
        return gain < target ? std::min(target, gain * factor) : std::max(target, gain / factor);
    }

    size_t Render(float* dst, size_t frames, unsigned long long& sourcePos) {
        const unsigned curRate = rate.load();
        if (eqDirty.exchange(false)) {
            std::lock_guard<std::mutex> lock(eqMx);
            eq.Configure(eqPending, curRate);
            eqActive = eq.Active();
        }
        if (curRate != renderRate) {
            renderRate = curRate;
            renderStep = (float)(1.0 / (kRampSeconds * curRate));
            renderGlide = (float)std::pow(10.0, kGlideDbPerSecond / 20.0 / curRate);
            // The same glide time at any output rate (0.002 per frame at 48 kHz): a fixed per-frame
            // share shortened it to under 3 ms at 192 kHz, where a volume step could zipper.
            renderFollow = (float)(1.0 / (kGainSeconds * curRate));
        }
        const float step = renderStep;
        const float glide = renderGlide;
        const float follow = renderFollow;
        const float vol = volume.load();
        const bool paused = pauseReq.load();
        const bool nightWanted = nightOn.load();
        const bool loudnessWanted = loudnessOn.load();
        const bool replayGainWanted = limiterOn.load();
        const bool dspBypass = !eq.Active() && fxRate == curRate &&
                               !reverbDirty.load(std::memory_order_relaxed) &&
                               !crushDirty.load(std::memory_order_relaxed) &&
                               !reverbClear.load(std::memory_order_relaxed) &&
                               !nightWanted && !loudnessWanted &&
                               !night.Active() && !contour.Active() && !crusher.Active() && !reverb.Active() &&
                               !replayGainWanted && !limiterActive;
        bool allFused = dspBypass;
        size_t n = 0;
        bool bits = false;  // this block carried DSD payload: no processing may touch it
        bool quiet = false;
        if (scratchActive.load(std::memory_order_relaxed)) {
            allFused = false;
            const unsigned outRate = std::max(1u, curRate);
            const double invOutRate = 1.0 / (double)outRate;
            const double velSmooth = 1.0 - std::exp(-1.0 / (0.008 * (double)outRate));
            const float fadeStep = (float)(1.0 / (0.006 * (double)outRate));
            const float gain = playingGain.load() * vol;
            bool needMore = false;
            {
                std::lock_guard<std::mutex> lock(scratchMx);
                if (!scratchInit.exchange(true, std::memory_order_relaxed)) {
                    scratchPlaySec = scratchTargetSec.load(std::memory_order_relaxed);
                    scratchVel = 0.0;
                    scratchGain = 0.0f;
                }
                const double target = scratchTargetSec.load(std::memory_order_relaxed);
                const double srate = (double)std::max(1u, scratchRate);
                const double maxDur = scratchDuration > 0.0 ? scratchDuration : 1e9;
                for (size_t i = 0; i < frames; ++i) {
                    double err = target - scratchPlaySec;
                    double wantVel = std::clamp(err * 24.0, -7.5, 7.5);
                    scratchVel += (wantVel - scratchVel) * velSmooth;
                    scratchPlaySec += scratchVel * invOutRate;
                    if (scratchPlaySec < 0.0) { scratchPlaySec = 0.0; scratchVel = 0.0; }
                    else if (scratchPlaySec > maxDur) { scratchPlaySec = maxDur; scratchVel = 0.0; }
                    scratchGain = StepFade(scratchGain, 1.0f, fadeStep);

                    // Authentic turntable velocity-to-amplitude curve: holding the disc still smoothly silences it!
                    float velEnv = std::clamp((float)(std::fabs(scratchVel) / 0.09), 0.0f, 1.0f);
                    velEnv = velEnv * (2.0f - velEnv);
                    float outL = 0.0f, outR = 0.0f;
                    if (scratchFrames >= 4 && velEnv > 0.001f) {
                        double fIdx = (scratchPlaySec - scratchWinStart) * srate;
                        if (fIdx >= 1.0 && fIdx < (double)(scratchFrames - 2)) {
                            size_t idx = (size_t)fIdx;
                            float frac = (float)(fIdx - (double)idx);
                            const float* p = scratchBuf.data();
                            outL = CatmullRom(p[(idx - 1) * 2], p[idx * 2], p[(idx + 1) * 2], p[(idx + 2) * 2], frac);
                            outR = CatmullRom(p[(idx - 1) * 2 + 1], p[idx * 2 + 1], p[(idx + 1) * 2 + 1], p[(idx + 2) * 2 + 1], frac);
                            // Soft edge taper if scratching reaches the edge of the 12s buffer before refill finishes
                            float edge = 1.0f;
                            if (fIdx < 64.0) edge = std::min(edge, (float)(fIdx / 64.0));
                            double rem = (double)(scratchFrames - 2) - fIdx;
                            if (rem < 64.0) edge = std::min(edge, (float)(rem / 64.0));
                            float amp = gain * scratchGain * velEnv * edge;
                            outL *= amp;
                            outR *= amp;
                        }
                    }
                    dst[i * 2] = outL;
                    dst[i * 2 + 1] = outR;
                }
                scratchAudibleSec.store(scratchPlaySec, std::memory_order_relaxed);
                double winLen = scratchFrames > 0 ? (double)scratchFrames / srate : 0.0;
                if ((scratchPlaySec < scratchWinStart + 2.2 && scratchWinStart > 0.05) ||
                    (winLen > 0.0 && scratchPlaySec > scratchWinStart + winLen - 2.2 &&
                     scratchWinStart + winLen + 0.1 < maxDur)) {
                    needMore = true;
                }
            }
            if (needMore && !scratchNeedRefill.exchange(true)) cv.notify_one();
            {
                std::lock_guard<std::mutex> lock(ringMx);
                sourcePos = readPos;
            }
            n = frames;
        } else {
            std::lock_guard<std::mutex> lock(ringMx);
            // A device flush was armed under ringMx after swapping the ring; wait for
            // AudioOutput to process it so we never consume the new track's first frames
            // before the old WASAPI/PipeWire buffer is dropped.
            if (out.FlushPending()) {
                memset(dst, 0, frames * 2 * sizeof(float));
                sourcePos = readPos;
                return 0;
            }
            unsigned long long segEnd = 0;
            const Marker* m = nullptr;
            for (size_t i = 0; i < frames; ++i) {
                if (readPos >= segEnd) {  // a track boundary (or the first one): look up its marker
                    m = MarkerAt(readPos);
                    segEnd = ~0ull;
                    for (const Marker& k : markers)
                        if (k.pos > readPos) { segEnd = k.pos; break; }
                }
                if (m && m->dsd != DsdTransport::None) {
                    // DSD payload goes out exactly as it came in. Pause and a seek's hold stop it at
                    // once, with DSD idle in place of what isn't consumed, so the DAC stays locked.
                    const DsdTransport dsd = m->dsd;
                    bits = true;
                    playingGain = 1.0f;
                    if (paused || holdReq) {
                        if (holdReq && !held) {
                            held = true;
                            rampCv.notify_all();
                        }
                        // The ramp's state still drives Housekeeping's idle release, which lets the
                        // device go while nothing plays; DSD itself is never faded.
                        if (paused) ramp = 0.0f;
                        dst[i * 2] = dst[i * 2 + 1] = DsdIdle(dsd);
                        continue;
                    }
                    if (readPos >= writePos) {  // starved: the output layer fills idle past the count
                        dst[i * 2] = dst[i * 2 + 1] = DsdIdle(dsd);
                        continue;
                    }
                    const size_t at = (size_t)(readPos % cap);
                    const size_t count = (size_t)std::min<unsigned long long>(
                        {frames - i, writePos - readPos, segEnd - readPos, cap - at});
                    // DSD can't be turned down, but mute (volume 0) must still silence it: the stream
                    // keeps moving and the DAC hears idle.
                    if (vol == 0.0f) std::fill_n(dst + i * 2, count * 2, DsdIdle(dsd));
                    else memcpy(dst + i * 2, ring.data() + at * 2, count * 2 * sizeof(float));
                    readPos += count;
                    n += count;
                    i += count - 1;
                    continue;
                }
                const float target = paused || holdReq ? 0.0f : 1.0f;
                const bool consume = readPos < writePos && !(paused && ramp <= 0.0f);
                if (consume || ramp > target) ramp = StepFade(ramp, target, step);
                if (holdReq && !held && ramp <= 0.0f) {
                    held = true;
                    rampCv.notify_all();
                }
                if (!consume) {
                    dst[i * 2] = dst[i * 2 + 1] = 0.0f;
                    continue;
                }
                const float gain = m ? m->gain : 1.0f;
                playingGain = gain;
                // An estimated gain arrives once, seconds into the track: it moves at 5 dB per second
                // instead of the usual 10 ms, so the change is heard as a gentle fader move. Even in
                // dB, a cut doesn't speed up as it goes (as a straight line in amplitude did) nor a
                // lift lurch at the start; the usual 3 dB takes about as long as before (0.6 s).
                glideGain = m && m->glide ? GlideDb(glideGain, gain, glide) : gain;
                const float goal = glideGain * vol;
                if (!paused && !holdReq && ramp==1.0f && smoothGain==goal) {
                    // A steady segment can be copied/scaled as one contiguous
                    // span. Fades and marker transitions retain the scalar path.
                    size_t at=(size_t)(readPos%cap);
                    size_t count=(size_t)std::min<unsigned long long>({frames-i,writePos-readPos,segEnd-readPos,cap-at});
                    if (allFused) {
                        CopySanitizeClip(dst + i * 2, ring.data() + at * 2, count * 2, goal);
                    } else if (goal==1.0f) memcpy(dst+i*2,ring.data()+at*2,count*2*sizeof(float));
                    else {
                        __m128 scale=_mm_set1_ps(goal);size_t j=0;
                        for (;j+4<=count*2;j+=4) _mm_storeu_ps(dst+i*2+j,_mm_mul_ps(_mm_loadu_ps(ring.data()+at*2+j),scale));
                        for (;j<count*2;++j) dst[i*2+j]=ring[at*2+j]*goal;
                    }
                    readPos+=count;n+=count;i+=count-1;continue;
                }
                allFused = false;
                smoothGain += (goal - smoothGain) * follow;
                if (std::fabs(goal - smoothGain) < 1e-6) smoothGain = goal;
                const size_t r = (size_t)(readPos % cap) * 2;
                const float g = (float)smoothGain * ramp;
                dst[i * 2] = ring[r] * g;
                dst[i * 2 + 1] = ring[r + 1] * g;
                ++readPos;
                ++n;
            }
            sourcePos = readPos;
            quiet = ramp <= 0.0f;  // faded out (paused, seeking, idle) before this block
        }
        if (bits) return n;  // a DSD stream: no EQ, effects, limiter, clipping or scope may touch it
        if (dspBypass) {
            if (!allFused) CopySanitizeClip(dst, dst, frames * 2, 1.0f);
            eqActive = false;
            effectsActive = false;
            reverbRinging = false;
        } else {
            // Replace any non-finite sample from a damaged decoder with 0.0f before recursive DSP state
            // sees it; every finite sample stays bit-identical.
            {
                const __m128 absMask = _mm_castsi128_ps(_mm_set1_epi32(0x7FFFFFFF));
                const __m128 inf = _mm_set1_ps(std::numeric_limits<float>::infinity());
                size_t i = 0;
                const size_t total = frames * 2;
                for (; i + 4 <= total; i += 4) {
                    __m128 v = _mm_loadu_ps(dst + i);
                    __m128 finite = _mm_cmplt_ps(_mm_and_ps(v, absMask), inf);
                    _mm_storeu_ps(dst + i, _mm_and_ps(v, finite));
                }
                for (; i < total; ++i)
                    if (!FiniteFloat(dst[i])) dst[i] = 0.0f;
            }
            eq.Process(dst, frames);
            eqActive = eq.Active();
            if (fxRate != curRate) {
                fxRate = curRate;
                night.Configure(fxRate);
                contour.Configure(fxRate);
                reverbDirty = true;
                crushDirty = true;
            }
            if (reverbDirty.exchange(false)) {
                std::lock_guard<std::mutex> lock(fxMx);
                reverb.Configure(reverbPending, fxRate);
            }
            if (crushDirty.exchange(false)) {
                std::lock_guard<std::mutex> lock(fxMx);
                crusher.Configure(crushPending, fxRate);
            }
            if (reverbClear.exchange(false)) {
                reverb.Clear();
                crusher.Clear();
            }
            night.Process(dst, frames, vol, nightWanted);
            contour.Process(dst, frames, vol, loudnessWanted);
            crusher.Process(dst, frames);
            reverb.Process(dst, frames);
            effectsActive = night.Active() || contour.Active() || crusher.Active() || reverb.Active();
            reverbRinging = reverb.Active();
            // The contour fades out after a volume increase, so its old boost can briefly exceed
            // the new attenuation even though its steady-state target never does.
            const bool want =
                replayGainWanted || eq.Active() || night.Active() || contour.Active() || crusher.Active() || reverb.Active();
            const float headroom = replayGainWanted ? limiterHeadroom.load() : 0;
            // Engaging adds the look-ahead delay and leaving drops it, so mid-song the limiter is held
            // with the last frame out when it comes in (no gap) and only leaves once the output is
            // faded out (no jump). Lingering is harmless: below its ceiling it only delays.
            if (want && (!limiterActive || limiterRate != curRate)) {
                limiter.Configure(curRate, headroom);
                if (!quiet) limiter.Prime(lastOut[0], lastOut[1]);
                limiterActive = true;
                limiterRate = curRate;
                limiterAppliedHeadroom = headroom;
            } else if (!want && limiterActive && quiet) limiterActive = false;
            if (limiterActive && headroom != limiterAppliedHeadroom) {
                limiter.SetHeadroom(headroom);
                limiterAppliedHeadroom = headroom;
            }
            if (limiterActive) limiter.Process(dst, frames);
            ClipPcm(dst, frames * 2);
        }
        if (frames) {
            lastOut[0] = dst[frames * 2 - 2];
            lastOut[1] = dst[frames * 2 - 1];
        }
        if (scopeOn.load(std::memory_order_acquire) && scopeMx.try_lock()) {
            if (!scope.empty()) {
                const size_t capacity = scope.size() / 2;
                if (scopeRate != rate.load()) {
                    std::fill(scope.begin(), scope.end(), 0.0f);
                    scopeAt = 0;
                    scopeRate = rate.load();
                }
                const float unit = vol > 0.01f ? 1.0f / vol : 1.0f;
                for (size_t i = frames > capacity ? frames - capacity : 0; i < frames; ++i) {
                    scope[scopeAt * 2] = dst[i * 2] * unit;
                    scope[scopeAt * 2 + 1] = dst[i * 2 + 1] * unit;
                    if (++scopeAt == capacity) scopeAt = 0;
                }
            }
            scopeMx.unlock();
        }
        return n;
    }

    // ---- decode thread

    void WriteRing(const float* data, size_t frames) {
        if (!frames) return;
        std::lock_guard<std::mutex> lock(ringMx);
        size_t done=0,at=(size_t)(writePos%cap);
        while (done<frames) {
            size_t count=std::min(frames-done,cap-at);
            memcpy(ring.data()+at*2,data+done*2,count*2*sizeof(float));
            done+=count;at=0;
        }
        writePos += frames;
    }

    // Decoded output on its way to the ring, through the crossfade: held back near a track's end,
    // or mixed with the held tail at the start of the next one.
    void Emit(const float* data, size_t frames) {
        if (!frames) return;
        if (xf.state == CrossfadeTail::Mixing) {
            xfBuf.assign(data, data + frames * 2);
            xf.Mix(xfBuf.data(), frames);
            WriteRing(xfBuf.data(), frames);
            if (xf.at >= xf.Frames()) xf.Reset();
            return;
        }
        if (xf.state == CrossfadeTail::Holding) {
            if (size_t spilled = xf.Hold(data, frames, xfBuf)) WriteRing(xfBuf.data(), spilled);
            return;
        }
        WriteRing(data, frames);
    }

    // Starts holding the decoding track's output once it is within the fade of its end, when what
    // follows can fade in. A section loop, a radio stream or an unknown length never ends on cue.
    void MaybeHold() {
        const double fade = crossfadeSeconds.load();
        if (xf.state != CrossfadeTail::None || fade <= 0 || curItem.live || curDuration <= 0 ||
            curItem.loopEnd > curItem.loopStart || nextState == Next::None ||
            (nextState == Next::Known && (!nextItem.crossfade || nextItem.live)))
            return;
        // A DSD stream never fades: its payload can't be scaled, so a DSD track joins gaplessly.
        if (curDsd != DsdTransport::None || DsdItem(nextItem)) return;
        if (curDuration - decodedTo > fade * Stretch()) return;
        xf.state = CrossfadeTail::Holding;
        xf.limit = (size_t)std::llround(fade * rate);
        xf.tail.reserve((xf.limit + 4096) * 2);
    }

    size_t QueueDecoded(const float* data,size_t frames) {
        if (stretch.Active()) {
            stretch.Process(data,frames,tsOut);
            data=tsOut.data();frames=tsOut.size()/2;
        }
        return QueueResampled(data,frames);
    }
    size_t QueueResampled(const float* data,size_t frames) {
        if (rs.Passthrough()) { Emit(data,frames);return frames; }
        rs.Process(data,frames,rsOut);
        size_t produced=rsOut.size()/2;Emit(rsOut.data(),produced);return produced;
    }

    // The end of the stream, or of one input rate: what the tempo stage and resampler still hold.
    void WriteTail() {
        if (stretch.Active()) {
            tsOut.clear();
            stretch.Flush(tsOut);
            if (!tsOut.empty()) QueueResampled(tsOut.data(), tsOut.size() / 2);
        }
        rsOut.clear();
        rs.Flush(rsOut);
        Emit(rsOut.data(), rsOut.size() / 2);
    }

    unsigned Effective(unsigned inRate) const {
        return std::max(1u, (unsigned)std::lround(inRate * speedReq.load() * pitchReq.load()));
    }

    double TargetStretch() const {
        return std::clamp(tempoReq.load() / pitchReq.load(), 0.25, 4.0);
    }

    // Sets up the resampler and tempo stage for a source rate, at the requested speed, tempo and pitch.
    void InitRates(unsigned inRate) {
        speed = speedReq.load() * pitchReq.load();
        rs.Init(Effective(inRate), rate);
        inputRate = rs.InRate();
        const double tempo = TargetStretch();
        if (tempo != stretch.Tempo() || inRate != stretchRate) {
            stretch.Configure(inRate, tempo);
            stretchRate = inRate;
        }
    }

    // Output frames still owed for the input pushed so far: where a track that follows starts.
    double PendingOutput() const {
        double pending = rs.PendingOutput();
        if (stretch.Active() && rs.InRate()) pending += stretch.PendingOutput() * rate / rs.InRate();
        return pending;
    }

    double Stretch() const { return speed * stretch.Tempo(); }

    // The quick loudness estimate for a track without ReplayGain data (PlayItem::estimate): its
    // first seconds as decoded, measured once and reported as EngineEvent::Estimated. A silent start
    // is given up on after 20 s; a track shorter than 6 s reports what it had. Decode thread only.
    void Estimate(const float* pcm, size_t frames, bool ended) {
        if (!estimator || estimateToken != decodingToken) return;
        estimator->Add(pcm, frames);
        estimateFrames += frames;
        const double seconds = (double)estimateFrames / estimateRate, lufs = estimator->Integrated();
        const bool ready = std::isfinite(lufs) && (seconds >= 6 || (ended && seconds >= 1));
        if (!ready && !ended && seconds < 20) return;
        if (ready) {
            {
                std::lock_guard<std::mutex> lock(ringMx);
                if (estimates.size() > 16) estimates.clear();  // never taken: their tokens are gone
                estimates[estimateToken] = lufs;
            }
            Post(EngineEvent::Estimated, estimateToken);
        }
        estimator.reset();
        estimateToken = 0;
    }

    size_t RingSpace() const {
        std::lock_guard<std::mutex> lock(ringMx);
        const size_t limit = cap - cap * 7 / 20;
        const size_t used = (size_t)(writePos - readPos);
        return used >= limit ? 0 : limit - used;
    }

    // Drops the buffered audio and resets DSP/visual state. When `nextMarker` is provided (instant
    // Play/Seek cut), pre-decodes one initial block (~32 ms) into the existing scratch buffers
    // while the old audio keeps playing (unless paused or live), installs the new marker + audio
    // under ringMx, arms a device flush race-freely, and wakes the output thread outside the lock.
    void FlushAll(const Marker* nextMarker = nullptr, bool flushDevice = false) {
        const float* preData = nullptr;
        size_t preFrames = 0;
        if (nextMarker && !pauseReq.load() && dec && !curItem.live) {
            const size_t n = dec->Read(readBuf.data(), std::min<size_t>(readBuf.size() / 2, 1536u));
            if (n) {
                Estimate(readBuf.data(), n, false);
                decodedTo += (double)n / dec->Rate();
                preData = readBuf.data();
                preFrames = n;
                if (stretch.Active()) {
                    stretch.Process(preData, preFrames, tsOut);
                    preData = tsOut.data();
                    preFrames = tsOut.size() / 2;
                }
                if (!rs.Passthrough()) {
                    rs.Process(preData, preFrames, rsOut);
                    preData = rsOut.data();
                    preFrames = rsOut.size() / 2;
                }
            } else {
                Estimate(nullptr, 0, true);
                if (dec->Failed()) ReportDamage(dec->Problem());
                dec.reset();
            }
        }
        unsigned long long startPos = 0;
        {
            std::lock_guard<std::mutex> lock(ringMx);
            readPos = writePos;
            startPos = writePos;
            markers.clear();
            waveMotion = {};
            wavePos = waveStart = startPos;
            if (nextMarker) {
                if (nextMarker->dsd == DsdTransport::None) ramp = 0.0f;
                markers.push_back(*nextMarker);
                Marker& installed = markers.back();
                installed.pos = startPos;
                auto g = gains.find(installed.token);
                if (installed.dsd != DsdTransport::None) installed.gain = 1.0f;
                else if (g != gains.end()) installed.gain = g->second;
                const size_t n = preData ? std::min(preFrames, cap) : 0;
                size_t done = 0, at = (size_t)(writePos % cap);
                while (done < n) {
                    const size_t count = std::min(n - done, cap - at);
                    memcpy(ring.data() + at * 2, preData + done * 2, count * 2 * sizeof(float));
                    done += count;
                    at = 0;
                }
                writePos += n;
            }
            if (flushDevice) out.PrepareFlush(startPos);
        }
        {
            std::lock_guard<std::mutex> lock(scopeMx);
            std::fill(scope.begin(), scope.end(), 0.0f);
            scopeAt = 0;
        }
        if (!nextMarker) {
            rs.Reset();
            stretch.Reset();
        }
        reverbClear = true;  // a new place in the music: the old tail ducks out
        audible = 0;
        waiting.reset();  // don't keep a held-back next track's file open
        xf.Reset();
        if (flushDevice) out.Wake();
    }

    void Fail(const PlayItem& item, const std::wstring& message) {
        {
            std::lock_guard<std::mutex> lock(errMx);
            errors.emplace_back(item.token, message);
        }
        dec.reset();
        curItem = PlayItem{};
        Post(EngineEvent::Error, item.token);
    }

    // Good samples already queued still play, then the next track can start. Keep the problem
    // with its token so another failure during look-ahead cannot replace this explanation. `why` is
    // the decoder's own account (Decoder::Problem), when it has one.
    void ReportDamage(const std::wstring& why) {
        const auto at = (uint64_t)decodedTo;
        const std::wstring seconds = std::to_wstring(at % 60);
        {
            std::lock_guard<std::mutex> lock(errMx);
            errors.emplace_back(decodingToken, L"Playback failed at " + std::to_wstring(at / 60) + L":" +
                        (seconds.size() < 2 ? L"0" : L"") + seconds + L". " +
                        (why.empty() ? L"The audio is damaged or unreadable." : why + L"."));
        }
        Post(EngineEvent::Damaged, decodingToken);
    }

    // Exclusive and ASIO output both run the device at each track's own rate.
    bool Exclusive() const { return out.WantedMode() != OutputMode::Shared; }

    // True for an item that can play as its own DSD bitstream: a DSF or DSDIFF file (or a range of
    // one), on exclusive or ASIO output, with nothing in the way that would scale or reshape the
    // payload (a live stream, a loop fade, speed or tempo).
    bool DsdItem(const PlayItem& item) const {
        if (!nativeDsd.load() || !Exclusive() || item.live || item.loopEnd > item.loopStart) return false;
        if (speedReq.load() != 1.0 || tempoReq.load() != 1.0 || pitchReq.load() != 1.0) return false;
        std::wstring file;
        return DsdPath(item.path, file);
    }

    // Opens `item` as a DSD stream when the output can carry it, else as PCM (OpenItem).
    // `connect` sets the device up for the stream, which re-opens it; a look-ahead open passes false
    // and only reports what the track would use, so a run of DSD tracks stays gapless.
    std::unique_ptr<Decoder> OpenStream(const PlayItem& item, DsdTransport& transport, unsigned& dsdRate,
                                        bool connect, std::wstring& error) {
        transport = DsdTransport::None;
        dsdRate = 0;
        std::wstring file;
        if (!DsdItem(item) || !DsdPath(item.path, file))
            return OpenItem(item, rate, loopCount, loopFade, error);
        // A range (a CUE track) plays through OpenRange, which only bounds reads and seeks.
        auto stream = [&](unsigned bytes, unsigned& hz) {
            std::unique_ptr<Decoder> d = OpenDsdStream(file, bytes, hz);
            if (d && (item.start > 0 || item.end > 0)) d = OpenRange(std::move(d), item.start, item.end);
            return d;
        };
        unsigned hz = 0;
        std::unique_ptr<Decoder> d = stream(out.Dsd() == DsdTransport::AsioNative ? 1 : 2, hz);
        if (d && out.Dsd() != DsdTransport::None && out.DsdRate() == hz) {  // already carrying this rate
            transport = out.Dsd();
            dsdRate = hz;
            return d;
        }
        if (!connect) {  // look-ahead: only say which transport and rate this track would take
            if (!d) return OpenItem(item, rate, loopCount, loopFade, error);  // too many channels, say
            transport = out.Dsd() != DsdTransport::None ? out.Dsd()
                        : out.WantedMode() == OutputMode::Asio ? DsdTransport::AsioNative
                                                               : DsdTransport::Dop;
            dsdRate = hz;
            return d;
        }
        d.reset();
        if (out.WantedMode() == OutputMode::Asio) {  // the driver's own DSD mode first, if it has one
            unsigned native = 0;
            std::unique_ptr<Decoder> stream1 = stream(1, native);
            if (stream1) {
                const DsdTransport t = out.RequestDsd(native, true);
                if (t == DsdTransport::AsioNative) {
                    transport = t;
                    dsdRate = native;
                    return stream1;
                }
                if (t == DsdTransport::Dop) {  // the driver took DoP: two DSD bytes a frame instead
                    if ((d = stream(2, hz))) {
                        transport = t;
                        dsdRate = native;
                        return d;
                    }
                    out.RequestRate(rate);  // revert driver from DSD/DoP before falling back to PCM
                    return OpenItem(item, rate, loopCount, loopFade, error);
                }
                return OpenItem(item, rate, loopCount, loopFade, error);  // plays as PCM
            }
        }
        d = stream(2, hz);
        if (d && out.RequestDsd(hz, false) == DsdTransport::Dop) {
            transport = DsdTransport::Dop;
            dsdRate = hz;
            return d;
        }
        return OpenItem(item, rate, loopCount, loopFade, error);  // no DoP: the PCM decoder as before
    }

    // Exclusive output runs the device at the track's rate: switching it means a new ring (and
    // a fresh resampler, which is then a pass-through).
    void SwitchRate(unsigned trackRate) {
        unsigned actual = out.RequestRate(trackRate);
        if (actual != rate) {
            rate = actual;
            AllocateRing();
            rs = Resampler{};
            eqDirty = true;
        }
    }

    // `crossfade`: the held tail of the track before fades out under this one (CrossfadeTail).
    // Exclusive output: the next track opened ahead (`waiting`), so its rate can be compared before
    // it joins. False when it couldn't be opened; the application has been told.
    bool OpenWaiting() {
        if (waiting && waitingItem.token == nextItem.token) return true;
        std::wstring error;
        waitingItem = nextItem;
        waiting = OpenStream(waitingItem, waitDsd, waitDsdRate, false, error);
        if (waiting) return true;
        PlayItem failed = waitingItem;
        nextState = Next::Unknown;
        decodingToken = failed.token;
        Fail(failed, error);
        return false;
    }

    void OpenTrack(const PlayItem& item, double start, bool flush, std::unique_ptr<Decoder> opened = nullptr,
                   bool crossfade = false, DsdTransport openedDsd = DsdTransport::None,
                   unsigned openedDsdRate = 0) {
        if (flush && openedDsd != DsdTransport::None) {  // a boundary switch re-opens and re-connects
            openedDsd = DsdTransport::None;
            opened.reset();
        }
        if (flush) {
            if (!cap) AllocateRing();
            if (readBuf.empty()) readBuf.resize(2048 * 2);
            drained = false;
            endedPosted = false;
        }
        decodingToken = item.token;
        nextState = Next::Unknown;
        idle = false;
        std::wstring error;
        DsdTransport dsd = opened ? openedDsd : DsdTransport::None;
        unsigned dsdRate = opened ? openedDsdRate : 0;
        // Open and seek the new decoder while the old ring/device audio keeps playing (no silence gap).
        dec = opened ? std::move(opened) : OpenStream(item, dsd, dsdRate, flush, error);
        if (!dec) {
            if (flush) FlushAll(nullptr, true);
            Fail(item, error);
            return;
        }
        if (item.loopEnd > item.loopStart)
            start = std::clamp(start, item.loopStart, std::max(item.loopStart, item.loopEnd - 1.0 / dec->Rate()));
        if (start > 0 && !dec->Seek(start)) {
            if (flush) FlushAll(nullptr, true);
            Fail(item, L"Couldn't seek in the file. The audio is damaged or unreadable.");
            return;
        }
        decodedTo = std::max(0.0, start);
        curDsd = dsd;
        unsigned inRate = dec->Rate();
        if (flush) {
            if (dsd != DsdTransport::None) {
                const unsigned actual = out.Rate();
                if (actual != rate) {
                    rate = actual;
                    AllocateRing();
                    rs = Resampler{};
                    eqDirty = true;
                }
            } else if (Exclusive() && (inRate != rate || out.Dsd() != DsdTransport::None)) {
                SwitchRate(inRate);
            }
        }
        if (flush || Effective(inRate) != rs.InRate() || TargetStretch() != stretch.Tempo()) {
            if (!flush) WriteTail();
            InitRates(inRate);
        }
        if (flush) {
            rs.Reset();
            stretch.Reset();
        }
        estimator.reset();
        estimateToken = 0;
        if (item.estimate && dsd == DsdTransport::None) {
            estimator = std::make_unique<LoudnessMeter>(inRate);
            estimateToken = item.token;
            estimateFrames = 0;
            estimateRate = inRate;
        }
        double duration = dec->Duration() > 0 ? dec->Duration() : item.duration;
        curDuration = item.live ? 0 : duration;
        curItem = item;
        drained = false;
        endedPosted = false;
        if (flush) {
            Marker m{0, item.token, start, item.gain, duration, item};
            m.stretch = Stretch();
            m.dsd = dsd;
            FlushAll(&m, true);
        } else {
            std::lock_guard<std::mutex> lock(ringMx);
            auto g = gains.find(item.token);
            const float gain = dsd != DsdTransport::None ? 1.0f : g != gains.end() ? g->second : item.gain;
            unsigned long long pos = crossfade ? writePos : writePos + (unsigned long long)std::llround(PendingOutput());
            if (crossfade) {
                const float before = markers.empty() ? gain : markers.back().gain;
                xf.state = CrossfadeTail::Mixing;
                xf.at = 0;
                xf.ratio = gain > 1e-6f ? before / gain : 1.0f;
                xf.markerPos = pos;
            }
            markers.push_back({pos, item.token, start, gain, duration, item});
            markers.back().stretch = Stretch();
            markers.back().dsd = dsd;
        }
        Post(EngineEvent::NeedNext, item.token);
    }

    void DoSeek(double seconds, const PlayItem* updated) {
        Marker m;
        {
            std::lock_guard<std::mutex> lock(ringMx);
            const Marker* a = MarkerAt(out.PlayedPosition());
            if (!a && !markers.empty()) a = &markers.front();
            if (!a) return;
            m = *a;
        }
        if (updated && updated->token != m.token) return;
        bool changed = updated && updated->token == m.token &&
                       (updated->loopStart != m.item.loopStart || updated->loopEnd != m.item.loopEnd);
        if (changed) m.item = *updated;
        if (m.item.loopEnd > m.item.loopStart)
            seconds = std::clamp(seconds, m.item.loopStart,
                                 std::max(m.item.loopStart, m.item.loopEnd - 1.0 / rate.load()));
        else if (m.duration > 0) seconds = std::min(seconds, std::max(0.0, m.duration - 0.05));
        seconds = std::max(0.0, seconds);
        if (!dec || m.token != curItem.token || changed || (m.dsd != DsdTransport::None) != DsdItem(m.item)) {
            OpenTrack(m.item, seconds, true);
            return;
        }
        // Seek and pre-decode while the old audio keeps playing, then swap the ring and flush
        // the output device in one step so the jump is audible immediately.
        if (!dec->Seek(seconds)) {
            FlushAll(nullptr, true);
            decodingToken = m.token;
            nextState = Next::Unknown;
            drained = endedPosted = idle = false;
            Fail(m.item, L"Couldn't seek in the file. The audio is damaged or unreadable.");
            return;
        }
        rs.Reset();
        stretch.Reset();
        decodedTo = seconds;
        m.offset = seconds;
        m.stretch = Stretch();
        FlushAll(&m, true);
        drained = false;
        endedPosted = false;
        idle = false;
    }

    // Replacing the next track must not seek or discard the song being heard. If decoding has
    // already crossed its boundary, retain the current song in the ring and discard only audio
    // belonging to the old next track. Audio already handed to the device cannot be taken back.
    void SetNext(Command& c) {
        if (havePendingNext && pendingNext.after == c.after) havePendingNext = false;
        bool replaced = false;
        if (c.after != decodingToken) {
            {
                std::lock_guard<std::mutex> lock(ringMx);
                auto current = std::find_if(markers.begin(), markers.end(), [&](const Marker& m) { return m.token == c.after; });
                if (current == markers.end() || ++current == markers.end() || current->pos < readPos) return;
                if (current->pos > writePos) {
                    // The resampler or tempo stage still owes samples from the current song.
                    // Retry after decoding has written them instead of cutting them short.
                    pendingNext = c;
                    havePendingNext = true;
                    return;
                }
                writePos = current->pos;
                // Mixing into the replaced track: the tail is untouched, so it can fade under the
                // new one instead. Any other held tail was the replaced track's own.
                if (xf.state == CrossfadeTail::Mixing && xf.markerPos == current->pos) {
                    xf.state = CrossfadeTail::Held;
                    xf.at = 0;
                } else if (xf.state != CrossfadeTail::None) xf.Reset();
                markers.erase(current, markers.end());
            }
            dec.reset();
            waiting.reset();
            waitDsd = DsdTransport::None;
            waitDsdRate = 0;
            estimator.reset();
            estimateToken = 0;
            rs = Resampler{};
            stretch.Reset();
            inputRate = 0;
            decodingToken = c.after;
            replaced = true;
        }
        nextState = c.hasItem ? Next::Known : Next::None;
        if (c.hasItem) nextItem = c.item;
        else {
            waiting.reset();
            waitDsd = DsdTransport::None;
            waitDsdRate = 0;
        }
        if (replaced || c.hasItem || !drained) {
            drained = false;  // a previously empty next choice may have started draining already
            endedPosted = false;
        }
    }

    void Handle(Command& c) {
        switch (c.type) {
            case Command::Play: {
                havePendingNext = false;
                std::wstring error;
                if (!StartOutput(error)) {
                    decodingToken = c.item.token;
                    idle = false;
                    Fail(c.item, error);
                    break;
                }
                if (c.paused) {
                    out.SetPaused(true);
                    pauseReq = true;
                } else {
                    pauseReq = false;
                }
                OpenTrack(c.item, c.seconds, true);
                if (!c.paused || !dec) {
                    out.SetPaused(false);
                    pauseReq = false;
                }
                break;
            }
            case Command::SetNext:
                SetNext(c);
                break;
            case Command::Stop: {
                havePendingNext = false;
                {
                    std::unique_lock<std::mutex> lock(ringMx);
                    holdReq = true;
                    held = out.Paused() || ramp <= 0.0f;
                    if (held) ramp = 0.0f;
                    rampCv.wait_for(lock, std::chrono::milliseconds(100), [&] { return held; });
                }
                FlushAll();
                dec.reset();
                curItem = nextItem = waitingItem = PlayItem{};
                curDsd = waitDsd = DsdTransport::None;
                waitDsdRate = 0;
                {
                    std::lock_guard<std::mutex> lock(ringMx);
                    std::vector<float>().swap(ring);
                    cap = 0;
                    gains.clear();
                    estimates.clear();
                    holdReq = false;
                    held = false;
                }
                std::vector<float>().swap(readBuf);
                std::vector<float>().swap(rsOut);
                std::vector<float>().swap(tsOut);
                rs = Resampler{};
                stretch = TimeStretch{};
                stretchRate = 0;
                estimator.reset();
                decodingToken = 0;
                idle = true;
                // A stopped player lets DSD go: an idle DoP stream would keep a DAC claimed for nothing.
                if (Exclusive() && out.Dsd() != DsdTransport::None) rate = out.RequestRate(rate.load());
                out.SetPaused(false);
                pauseReq = false;
                break;
            }
            case Command::Seek:
                havePendingNext = false;
                DoSeek(c.seconds, c.hasItem ? &c.item : nullptr);
                break;
            case Command::Reopen: {  // the output's rate changed, or it lost DSD
                havePendingNext = false;
                // Compute the heard position at the old rate before adopting the new device rate.
                double pos = Position();
                Marker m;
                bool any = false;
                {
                    std::lock_guard<std::mutex> lock(ringMx);
                    const Marker* a = MarkerAt(out.PlayedPosition());
                    if (!a && !markers.empty()) a = &markers.front();
                    if (a) { m = *a; any = true; }
                }
                if (c.newRate) rate = c.newRate;
                AllocateRing();
                rs = Resampler{};
                eqDirty = true;
                // A DSD stream the device dropped comes back as DSD if the new device carries it and
                // as PCM otherwise: OpenStream asks again and plays the PCM decoder when refused.
                if (any && !idle) OpenTrack(m.item, m.item.live ? 0 : pos, true);
                break;
            }
            case Command::Retime:  // speed or tempo changed: go on from what is heard, re-timed
                havePendingNext = false;
                if (idle || !cap) break;  // applied when the next track opens
                if (dec) InitRates(dec->Rate());
                if (curItem.live) break;  // live streams cannot seek back to the audible position
                DoSeek(Position(), nullptr);
                break;
        }
    }

    // One decode-thread pass: retire spent markers and post TrackStarted/Ended from the device's
    // played position, and stop the device after a pause/stop so the endpoint can idle.
    void Housekeeping() {
        // A pause that has faded out stops the device once it has played what it held, so the
        // audio endpoint can idle (Bluetooth headphones, laptops). Resuming starts it first.
        bool silent;
        {
            std::lock_guard<std::mutex> lock(ringMx);
            silent = (idle || (pauseReq && ramp <= 0.0f)) && !reverbRinging &&
                     !scratchActive.load(std::memory_order_relaxed);
        }
        if (!silent) {
            silentSince = 0;
        } else if (!out.Paused()) {
            ULONGLONG t = GetTickCount64();
            if (!silentSince) silentSince = t;
            else if (t - silentSince >= 250) {
                // Match SetPaused's lock order so a concurrent resume cannot be overwritten.
                std::lock_guard<std::mutex> outputLock(outputMx);
                std::lock_guard<std::mutex> cmdLock(cmdMx);
                if (idle || pauseReq.load()) out.SetPaused(true);
            }
        }
        unsigned long long played = out.PlayedPosition(), write, now = 0;
        {
            std::lock_guard<std::mutex> lock(ringMx);
            while (markers.size() > 1 && markers[1].pos <= played) markers.pop_front();
            // At the marker itself, the device can still hold silence from before this track.
            // Announce it only once at least one of its samples has actually been consumed.
            if (!markers.empty() && markers.front().pos < played) now = markers.front().token;
            write = writePos;
        }
        if (!idle && now && now != audible) {
            audible = now;
            Post(EngineEvent::TrackStarted, now);
        }
        if (drained && !dec && !idle && played >= write && !endedPosted) {
            endedPosted = true;
            idle = true;
            audible = 0;
            Post(EngineEvent::Ended, 0);
        }
    }

    // Decode thread: drain the command queue, decode as much as the ring has room for, then either
    // open the next track (gapless, or after a device rate switch) or wait. `Ended` is posted
    // later, by Housekeeping, once the device has actually consumed the drained track.
    void DecodeLoop() {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        while (!quit) {
            bool busy = false;
            std::deque<Command> local;
            {
                std::lock_guard<std::mutex> lock(cmdMx);
                local.swap(cmds);
            }
            for (auto& c : local) Handle(c);
            if (havePendingNext) {
                Command pending = std::move(pendingNext);
                havePendingNext = false;
                SetNext(pending);
            }
            Housekeeping();

            if (scratchActive.load(std::memory_order_relaxed)) {
                if (scratchNeedRefill.exchange(false)) {
                    FillScratchWindow(scratchTargetSec.load(std::memory_order_relaxed));
                    busy = true;
                }
                if (!busy) {
                    std::unique_lock<std::mutex> lock(cmdMx);
                    cv.wait_for(lock, std::chrono::milliseconds(10),
                                [&] { return quit || !cmds.empty() || scratchNeedRefill.load() || !scratchActive.load(); });
                }
                continue;
            }

            size_t refillNeed = 0;
            if (dec) {
                double ratio = rs.InRate() ? (double)rate / rs.InRate() : 1.0;
                // A slower tempo makes more frames, and one more segment can come out with them.
                if (stretch.Active()) ratio /= stretch.Tempo();
                const size_t chunk = ratio > 4.0 ? std::max<size_t>(256, (size_t)(8192.0 / ratio)) : 2048;
                refillNeed = (size_t)(chunk * ratio) + (stretch.Active() ? rate / 20 : 0) + 64;
                if (RingSpace() >= refillNeed) {
                    size_t n = dec->Read(readBuf.data(), chunk);
                    if (n) {
                        MaybeHold();
                        Estimate(readBuf.data(), n, false);
                        QueueDecoded(readBuf.data(),n);
                        decodedTo += (double)n / dec->Rate();
                    } else {
                        Estimate(nullptr, 0, true);
                        if (dec->Failed()) ReportDamage(dec->Problem());
                        dec.reset();  // end of this track
                    }
                    busy = true;
                }
            }
            if (!dec && !idle && !drained) {
                // The crossfade first: a held tail waits for what follows, then fades under it or is
                // written out as it was; one the incoming track outlasted ends faded.
                if (xf.state == CrossfadeTail::Holding) xf.state = CrossfadeTail::Held;
                if (xf.state == CrossfadeTail::Mixing) {
                    xf.state = CrossfadeTail::Draining;
                    xf.fadeOut = true;
                }
                if (xf.state == CrossfadeTail::Held && nextState != Next::Unknown) {
                    const bool fade = nextState == Next::Known && nextItem.crossfade && !nextItem.live &&
                                      crossfadeSeconds.load() > 0 && curDsd == DsdTransport::None &&
                                      !DsdItem(nextItem);
                    if (fade && !Exclusive()) {
                        PlayItem next = nextItem;
                        OpenTrack(next, 0, false, nullptr, true);
                        busy = true;
                    } else if (fade && OpenWaiting()) {
                        if ((waiting->Rate() == rate || rs.InRate() == Effective(waiting->Rate())) &&
                            waitDsd == curDsd) {
                            PlayItem next = waitingItem;
                            OpenTrack(next, 0, false, std::move(waiting), true, waitDsd, waitDsdRate);
                            busy = true;
                        } else xf.state = CrossfadeTail::Draining;  // a rate switch can't overlap
                    } else if (!fade) xf.state = CrossfadeTail::Draining;
                }
                if (xf.state == CrossfadeTail::Draining) {
                    if (size_t n = xf.Drain(xfBuf, std::min(RingSpace(), xf.Frames() - xf.at))) {
                        WriteRing(xfBuf.data(), n);
                        busy = true;
                    }
                    if (xf.at >= xf.Frames()) xf.Reset();
                }
            }
            if (!dec && !idle && !drained && xf.state == CrossfadeTail::None) {
                if (nextState == Next::Known && Exclusive()) {
                    // A gapless join needs one transport and one rate. A DSD track next to a PCM one,
                    // or at another DSD rate, plays out and then switches the device like a rate change.
                    if (!OpenWaiting()) continue;
                    if ((waiting->Rate() == rate || rs.InRate() == Effective(waiting->Rate())) &&
                        waitDsd == curDsd) {
                        PlayItem next = waitingItem;
                        OpenTrack(next, 0, false, std::move(waiting), false, waitDsd, waitDsdRate);
                        busy = true;
                    } else {
                        bool tailWritten = rs.InRate() == 0;
                        if (!tailWritten) {
                            WriteTail();
                            rs = Resampler{};
                        }
                        unsigned long long write;
                        {
                            std::lock_guard<std::mutex> lock(ringMx);
                            write = writePos;
                        }
                        if (out.PlayedPosition() >= write) {  // everything before has been heard
                            PlayItem next = waitingItem;
                            OpenTrack(next, 0, true, std::move(waiting), false, waitDsd, waitDsdRate);
                            busy = true;
                        }
                    }
                } else if (nextState == Next::Known) {
                    PlayItem next = nextItem;
                    OpenTrack(next, 0, false);
                    busy = true;
                } else if (nextState == Next::None) {
                    WriteTail();
                    drained = true;
                }
            }
            if (!busy) {
                std::unique_lock<std::mutex> lock(cmdMx);
                auto commanded = [&] { return quit.load() || !cmds.empty(); };
                // No audio can advance while stopped or after a pause has faded out and stopped
                // the device. Commands, resume and shutdown wake us directly.
                // A full ring already holds a second of audio, so wait until playback will have
                // made room for another chunk instead of polling every 10 ms. Pause settling,
                // the end of a track and an exclusive rate switch stay on the short wait: those
                // are not paced by how full the ring is, and a late rate switch would gap.
                int waitMs = 10;
                if (!idle && dec && !pauseReq.load() && audible.load() != decodingToken) {
                    // Track just started: poll briskly so TrackStarted reaches the UI within a few ms.
                    waitMs = 5;
                } else if (dec && refillNeed && !pauseReq.load()) {
                    const size_t space = RingSpace();
                    if (space < refillNeed) {
                        const unsigned outputRate = std::max(1u, rate.load());
                        const unsigned long long deficit = refillNeed - space;
                        waitMs = (int)std::clamp(deficit * 1000 / outputRate, 15ull, 40ull);
                    }
                }
                if ((idle || pauseReq) && out.Paused()) cv.wait(lock, [&] { return commanded() || !out.Paused(); });
                else cv.wait_for(lock, std::chrono::milliseconds(waitMs), commanded);
            }
        }
        dec.reset();
        CoUninitialize();
    }

    // ---- queries

    double Position() const {
        if (scratchActive.load(std::memory_order_relaxed))
            return scratchAudibleSec.load(std::memory_order_relaxed);
        std::lock_guard<std::mutex> lock(ringMx);
        if (markers.empty()) return 0;
        unsigned long long played = out.PlayedPosition();
        const Marker* m = MarkerAt(played);
        if (!m) return markers.front().offset;
        double t = m->offset + (double)(played - m->pos) / rate * m->stretch;
        if (m->item.loopEnd > m->item.loopStart && t >= m->item.loopStart)
            return m->item.loopStart + std::fmod(t - m->item.loopStart, m->item.loopEnd - m->item.loopStart);
        return m->duration > 0 ? std::min(t, m->duration) : t;
    }
};

// ---------------------------------------------------------------------------

Engine::Engine() : impl_(std::make_unique<Impl>()) {}

std::vector<float> RenderPlayerPcm(const float* stereo, size_t frames, unsigned rate,
                                 const EqSettings& eq, bool replayGainLimiter, float trackGain, float outputHeadroomDb,
                                 const RenderEffects* effects) {
    if (!stereo || !frames || !rate) return {};
    Engine::Impl pipeline;
    pipeline.rate = rate;
    pipeline.AllocateRing();
    pipeline.ramp = 1;
    pipeline.smoothGain = trackGain;
    pipeline.markers.push_back({0, 1, 0, trackGain, 0, {}});
    if (effects) {
        pipeline.reverbPending = effects->reverb;
        pipeline.reverbDirty = true;
        pipeline.crushPending = effects->bitcrush;
        pipeline.crushDirty = true;
        pipeline.volume = effects->volume;
        pipeline.smoothGain = trackGain * effects->volume;
        pipeline.loudnessOn = effects->loudness;
        pipeline.nightOn = effects->night;
    }
    pipeline.eqPending = eq;
    pipeline.eqDirty = true;
    pipeline.limiterOn = replayGainLimiter;
    pipeline.limiterHeadroom = outputHeadroomDb;
    std::vector<float> output(frames * 2);
    for (size_t at = 0; at < frames;) {
        if (effects && at == effects->volumeChangeFrame) pipeline.volume = effects->volumeAfter;
        size_t count = std::min<size_t>(137, frames - at);
        if (effects && at < effects->volumeChangeFrame)
            count = std::min(count, effects->volumeChangeFrame - at);
        pipeline.WriteRing(stereo + at * 2, count);
        unsigned long long position = 0;
        if (pipeline.Render(output.data() + at * 2, count, position) != count) return {};
        at += count;
    }
    return output;
}

// Offline DSD payload through the production renderer, with everything that could touch a sample
// switched on: the payload must come out bit for bit, and a paused block must be DSD idle.
std::vector<float> RenderDsdPayload(const float* stereo, size_t frames, unsigned rate, DsdTransport transport,
                                    const EqSettings& eq, const RenderEffects* effects, bool paused) {
    if (!stereo || !frames || !rate || transport == DsdTransport::None) return {};
    Engine::Impl pipeline;
    pipeline.rate = rate;
    pipeline.AllocateRing();
    pipeline.ramp = 1;
    pipeline.markers.push_back({0, 1, 0, 1.0f, 0, {}});
    pipeline.markers.back().dsd = transport;
    pipeline.eqPending = eq;
    pipeline.eqDirty = true;
    pipeline.limiterOn = true;
    pipeline.loudnessOn = true;
    if (effects) {
        pipeline.reverbPending = effects->reverb;
        pipeline.reverbDirty = true;
        pipeline.crushPending = effects->bitcrush;
        pipeline.crushDirty = true;
        pipeline.volume = effects->volume;
    }
    pipeline.pauseReq = paused;
    std::vector<float> output(frames * 2);
    for (size_t at = 0; at < frames;) {
        const size_t count = std::min<size_t>(137, frames - at);
        if (!paused) pipeline.WriteRing(stereo + at * 2, count);
        unsigned long long position = 0;
        if (pipeline.Render(output.data() + at * 2, count, position) != (paused ? 0 : count)) return {};
        at += count;
    }
    return output;
}

bool BenchmarkPlayerPipeline(const std::wstring& path,unsigned outputRate,unsigned passes,PipelineTiming& result) {
    std::wstring error;auto decoder=OpenDecoder(path,outputRate,error);
    if (!decoder || !passes) return false;
    Engine::Impl pipeline;
    if (!outputRate) outputRate=decoder->Rate();
    pipeline.rate=outputRate;pipeline.AllocateRing();
    pipeline.rs.Init(decoder->Rate(),outputRate);
    Resampler reference;reference.Init(decoder->Rate(),outputRate);
    bool verify=true;
    float input[4096];std::vector<float> rendered,gold;
    auto drain=[&](uint64_t& native,uint64_t& output) {
        native=output=0;pipeline.readPos=pipeline.writePos=0;
        pipeline.ramp=1;pipeline.smoothGain=1;
        pipeline.rs.Reset();
        auto render=[&](size_t frames) {
            if (frames>pipeline.cap) return false;
            if (rendered.size()<frames*2) rendered.resize(frames*2);
            unsigned long long position=0;
            if (pipeline.Render(rendered.data(),frames,position)!=frames) return false;
            if (verify) {
                if (frames*2!=gold.size()) return false;
                for (size_t i=0;i<gold.size();++i)
                    if (rendered[i]!=std::clamp(gold[i],-1.0f,1.0f)) return false;
            }
            ObservePipelinePcm(rendered.data(),frames);
            output+=frames;return true;
        };
        while (size_t n=decoder->Read(input,2048)) {
            native+=n;
            if (verify) { gold.clear();reference.Push(input,n,gold); }
            if (!render(pipeline.QueueDecoded(input,n))) return false;
        }
        pipeline.rsOut.clear();pipeline.rs.Flush(pipeline.rsOut);
        if (verify) { gold.clear();reference.Flush(gold); }
        pipeline.WriteRing(pipeline.rsOut.data(),pipeline.rsOut.size()/2);
        return render(pipeline.rsOut.size()/2);
    };
    if (!drain(result.inputFrames,result.outputFrames) || !result.inputFrames) return false;
    verify=false;
    result.inputRate=decoder->Rate();
    LARGE_INTEGER frequency,start,end;QueryPerformanceFrequency(&frequency);QueryPerformanceCounter(&start);
    for (unsigned pass=0;pass<passes;++pass) {
        uint64_t native,output;
        if (!decoder->Seek(0) || !drain(native,output) || native!=result.inputFrames || output!=result.outputFrames) return false;
    }
    QueryPerformanceCounter(&end);
    result.seconds=(end.QuadPart-start.QuadPart)/(double)frequency.QuadPart/passes;
    return true;
}
Engine::~Engine() { Shutdown(); }

bool Engine::Init(HWND notify, std::wstring& error, bool deferOutput) {
    Impl& d = *impl_;
    d.notify = notify;
    d.quit = false;  // a later Init, after Shutdown, may start the decode thread again
    // OpenTrack allocates audio buffers on the first Play command. The decode thread starts
    // with that command too, so an idle window does not keep it.
    d.out.SetPaused(true);  // no silent render stream before the first track
    bool ok = deferOutput || d.StartOutput(error);
    d.eqDirty = true;
    return ok;
}

bool Engine::DecodeThreadStarted() {
    std::lock_guard<std::mutex> lock(impl_->cmdMx);
    return impl_->thread.joinable();
}

void Engine::Shutdown() {
    Impl& d = *impl_;
    d.CancelScratch();
    {
        std::lock_guard<std::mutex> lock(d.liveMx);
        if (d.requestedLive) d.requestedLive->Abort();
        d.requestedLive.reset();
    }
    {
        // Even when the thread was never started: a start that has passed its quit check
        // still assigns the thread under this lock, and then the join below waits for it.
        std::lock_guard<std::mutex> lock(d.cmdMx);
        d.quit = true;
    }
    // The decode thread owns its decoder until it has joined.
    d.cv.notify_all();
    if (d.thread.joinable()) d.thread.join();
    d.out.Stop();
    d.outputStarted = false;
    d.dec.reset();
    d.waiting.reset();
    d.curItem = d.nextItem = d.waitingItem = PlayItem{};
    d.curDsd = d.waitDsd = DsdTransport::None;
    d.waitDsdRate = 0;
    d.idle = true;
    d.drained = false;
    d.endedPosted = false;
    d.audible = 0;
    d.decodingToken = 0;
    d.stretch.Reset();
    d.xf.Reset();
    std::vector<float>().swap(d.readBuf);
    std::vector<float>().swap(d.rsOut);
    std::vector<float>().swap(d.tsOut);
    d.rs = Resampler{};
    {
        std::lock_guard<std::mutex> lock(d.ringMx);
        std::vector<float>().swap(d.ring);
        d.cap = 0;
        d.markers.clear();
        d.gains.clear();
        d.estimates.clear();
        d.readPos = d.writePos;
    }
    { std::lock_guard<std::mutex> lock(d.cmdMx); d.cmds.clear(); }
    { std::lock_guard<std::mutex> lock(d.errMx); d.errors.clear(); }
}

void Engine::Play(const PlayItem& item, double start, bool paused) {
    impl_->CancelScratch();
    Command c{Command::Play};
    c.item = item;
    c.hasItem = true;
    c.seconds = start;
    c.paused = paused;
    // The UI asks "am I paused?" right away: answer before the decode thread reaches the command,
    // which sets the same state again when it opens the track.
    if (paused) impl_->pauseReq = true;
    impl_->Enqueue(std::move(c));
}

void Engine::SetNext(unsigned long long after, const PlayItem* next) {
    Command c{Command::SetNext};
    c.after = after;
    if (next) {
        c.item = *next;
        c.hasItem = true;
    }
    impl_->Enqueue(std::move(c));
}

void Engine::Stop() {
    impl_->CancelScratch();
    impl_->Enqueue({Command::Stop});
}

// Pausing is a fade in Render, so the device never stops mid-wave; once the fade has played out,
// Housekeeping stops the device.
void Engine::SetPaused(bool paused) {
    // Resume does not enqueue a command. Start the thread before the pause flags change so
    // its wait cannot miss the wakeup, and do not start one merely to record a pause.
    if (!paused) impl_->EnsureDecodeThread();
    {
        std::lock_guard<std::mutex> outputLock(impl_->outputMx);
        // Pair with DecodeLoop's wait so resuming an idle endpoint cannot lose its wakeup.
        std::lock_guard<std::mutex> lock(impl_->cmdMx);
        if (!paused) impl_->out.SetPaused(false);  // a pause long enough to stop the device restarts it
        impl_->pauseReq = paused;
    }
    impl_->cv.notify_one();
}

void Engine::Seek(double seconds, const PlayItem* updated) {
    if (!std::isfinite(seconds)) return;
    Command c{Command::Seek};
    c.seconds = seconds;
    if (updated) { c.item = *updated; c.hasItem = true; }
    impl_->Enqueue(std::move(c));
}

bool Engine::BeginScratch(double startSeconds) {
    Impl& d = *impl_;
    if (!std::isfinite(startSeconds)) return false;
    PlayItem item;
    double dur = 0.0;
    std::vector<float> seedBuf;
    double seedStart = 0.0;
    unsigned seedRate = std::max(1u, d.rate.load());
    size_t seedFrames = 0;
    {
        std::lock_guard<std::mutex> lock(d.ringMx);
        if (d.markers.empty()) return false;
        unsigned long long played = d.out.PlayedPosition();
        const Marker* m = d.MarkerAt(played);
        if (!m) m = &d.markers.front();
        if (m->item.path.empty() || m->item.live || m->dsd != DsdTransport::None) return false;
        item = m->item;
        dur = m->duration;
        // Seed immediately from whatever PCM is already in the ring (0ms scratch latency!)
        if (d.cap > 0 && d.writePos > m->pos) {
            unsigned long long oldest = d.writePos > d.cap ? d.writePos - d.cap : 0;
            unsigned long long begin = std::max(oldest, m->pos);
            unsigned long long end = d.writePos;
            if (end > begin + 4) {
                seedFrames = (size_t)(end - begin);
                seedBuf.resize(seedFrames * 2);
                size_t slot = (size_t)(begin % d.cap);
                size_t first = std::min(seedFrames, d.cap - slot);
                memcpy(seedBuf.data(), d.ring.data() + slot * 2, first * 2 * sizeof(float));
                if (first < seedFrames)
                    memcpy(seedBuf.data() + first * 2, d.ring.data(), (seedFrames - first) * 2 * sizeof(float));
                seedStart = m->offset + (double)(begin - m->pos) / (double)seedRate * m->stretch;
            }
        }
    }
    double clamped = std::max(0.0, dur > 0.0 ? std::min(startSeconds, dur) : startSeconds);
    {
        std::lock_guard<std::mutex> lock(d.scratchMx);
        d.scratchItem = std::move(item);
        d.scratchDuration = dur;
        d.scratchBuf.swap(seedBuf);
        d.scratchWinStart = seedStart;
        d.scratchRate = seedRate;
        d.scratchFrames = seedFrames;
    }
    d.scratchTargetSec.store(clamped, std::memory_order_relaxed);
    d.scratchAudibleSec.store(clamped, std::memory_order_relaxed);
    d.scratchInit.store(false, std::memory_order_relaxed);
    d.scratchNeedRefill.store(true, std::memory_order_relaxed);
    d.scratchActive.store(true, std::memory_order_release);

    d.EnsureDecodeThread();
    {
        std::lock_guard<std::mutex> outputLock(d.outputMx);
        d.out.SetPaused(false);
    }
    d.cv.notify_one();
    return true;
}

void Engine::SetScratchPosition(double seconds) {
    Impl& d = *impl_;
    if (!d.scratchActive.load(std::memory_order_relaxed) || !std::isfinite(seconds)) return;
    double dur = 0.0;
    {
        std::lock_guard<std::mutex> lock(d.scratchMx);
        dur = d.scratchDuration;
    }
    double clamped = std::max(0.0, dur > 0.0 ? std::min(seconds, dur) : seconds);
    d.scratchTargetSec.store(clamped, std::memory_order_relaxed);
}

void Engine::EndScratch(bool resumePlay) {
    Impl& d = *impl_;
    if (!d.scratchActive.load(std::memory_order_relaxed)) return;
    double finalPos = d.scratchAudibleSec.load(std::memory_order_relaxed);
    d.CancelScratch();
    Seek(finalPos);
    SetPaused(!resumePlay);
}

void Engine::SetVolume(float linear) { impl_->volume = std::clamp(linear, 0.0f, 1.0f); }

void Engine::SetLoops(int count, double fadeSeconds) {
    impl_->loopCount = std::clamp(count, 0, 100);
    impl_->loopFade = std::max(0.0, fadeSeconds);
}

void Engine::SetCrossfade(double seconds) {
    impl_->crossfadeSeconds = std::isfinite(seconds) ? std::clamp(seconds, 0.0, 12.0) : 0.0;
}

void Engine::SetExclusive(bool exclusive) {
    std::lock_guard<std::mutex> lock(impl_->outputMx);
    impl_->out.SetMode(exclusive ? OutputMode::Exclusive : OutputMode::Shared);
}

void Engine::SetNativeDsd(bool on) { impl_->nativeDsd = on; }

#ifdef _WIN32
void Engine::SetOutputMode(OutputMode mode, const std::wstring& asioDriver) {
    std::lock_guard<std::mutex> lock(impl_->outputMx);
    impl_->out.SetAsioDriver(asioDriver);
    impl_->out.SetMode(mode);
}

bool Engine::ShowAsioPanel() { return impl_->out.ShowAsioPanel(); }

void Engine::OnPowerEvent(bool suspending) {
    if (impl_ && impl_->outputStarted) impl_->out.PowerEvent(suspending);
}

void Engine::SetSpeaker(const std::string& id) {
    std::lock_guard<std::mutex> lock(impl_->outputMx);
    impl_->out.SetSpeaker(id);
}
#endif

void Engine::SetUpmix(bool upmix) {
    std::lock_guard<std::mutex> lock(impl_->outputMx);
    impl_->out.SetUpmix(upmix);
}

#ifndef _WIN32
void Engine::SetOutputDevice(const std::string& node) {
    std::lock_guard<std::mutex> lock(impl_->outputMx);
    impl_->out.SetDevice(node);
}
#endif

Engine::OutputInfo Engine::Output() const {
    const Impl& d = *impl_;
    OutputInfo o;
    o.ready = d.outputStarted;
    o.exclusive = d.out.Mode() == OutputMode::Exclusive;
    o.waiting = d.out.Waiting();
    o.rate = d.out.Rate();
    o.bits = SampleBits(d.out.Format());
    o.floatFormat = d.out.Format() == SampleFormat::Float32;
#ifdef _WIN32
    o.asio = d.out.Mode() == OutputMode::Asio;
    if (o.asio) {
        o.device = d.out.DeviceName();
        o.bits = AsioSampleBits(d.out.AsioType());
        o.floatFormat = AsioTypeIsFloat(d.out.AsioType());
    }
#endif
    o.problem = d.out.Problem();
    o.upmix = d.out.UpmixLabel();
    o.speaker = d.out.SpeakerName();
    o.dsdRate = d.out.DsdRate();
    o.dsdNative = d.out.Dsd() == DsdTransport::AsioNative;
    // Nothing between the decoder and the device: no resampling, gain, EQ or limiter, and a
    // device format that holds 24-bit samples. ReplayGain on puts the limiter in the path (it
    // delays the output and can hold peaks down), so that is not bit-perfect even at unity gain.
    // A DSD stream has none of that in its path at all: it always arrives bit for bit.
    o.bitPerfect = o.dsdRate != 0 ||
                   ((o.exclusive || o.asio) && d.inputRate.load() == o.rate && d.volume.load() == 1.0f && d.playingGain.load() == 1.0f &&
                    !d.eqActive.load() && !d.limiterOn.load() && !d.effectsActive.load() && d.speedReq.load() == 1.0 &&
                    d.tempoReq.load() == 1.0 && d.pitchReq.load() == 1.0 && (o.floatFormat || o.bits >= 24));
    return o;
}

void Engine::SetEq(const EqSettings& eq) {
    std::lock_guard<std::mutex> lock(impl_->eqMx);
    impl_->eqPending = eq;
    impl_->eqDirty = true;
}

void Engine::SetLimiter(bool on, float headroomDb) {
    impl_->limiterHeadroom = std::isfinite(headroomDb) ? std::clamp(headroomDb, 0.0f, 24.0f) : 0;
    impl_->limiterOn = on;
}

void Engine::SetReverb(const ReverbSettings& reverb) {
    std::lock_guard<std::mutex> lock(impl_->fxMx);
    impl_->reverbPending = reverb;
    impl_->reverbDirty = true;
}

void Engine::SetBitcrush(const BitcrushSettings& bitcrush) {
    std::lock_guard<std::mutex> lock(impl_->fxMx);
    impl_->crushPending = bitcrush;
    impl_->crushDirty = true;
}

void Engine::SetSmartVolume(bool loudness, bool night) {
    impl_->loudnessOn = loudness;
    impl_->nightOn = night;
}

void Engine::SetSpeed(double speed) {
    speed = std::isfinite(speed) ? std::clamp(speed, 0.25, 4.0) : 1.0;
    if (impl_->speedReq.exchange(speed) != speed) impl_->Enqueue({Command::Retime});
}

void Engine::SetTempo(double tempo) {
    tempo = std::isfinite(tempo) ? std::clamp(tempo, 0.25, 4.0) : 1.0;
    if (impl_->tempoReq.exchange(tempo) != tempo) impl_->Enqueue({Command::Retime});
}

void Engine::SetPitch(double pitch) {
    pitch = std::isfinite(pitch) ? std::clamp(pitch, 0.25, 4.0) : 1.0;
    if (impl_->pitchReq.exchange(pitch) != pitch) impl_->Enqueue({Command::Retime});
}

double Engine::TakeEstimate(unsigned long long token) {
    std::lock_guard<std::mutex> lock(impl_->ringMx);
    auto it = impl_->estimates.find(token);
    if (it == impl_->estimates.end()) return std::nan("");
    double lufs = it->second;
    impl_->estimates.erase(it);
    return lufs;
}

void Engine::SetGain(unsigned long long token, float gain, bool glide) {
    std::lock_guard<std::mutex> lock(impl_->ringMx);
    impl_->gains[token] = gain;
    if (impl_->gains.size() > 64) {  // keep only what is still referenced
        for (auto it = impl_->gains.begin(); it != impl_->gains.end();) {
            bool used = it->first == token || std::any_of(impl_->markers.begin(), impl_->markers.end(),
                                                          [&](const Marker& m) { return m.token == it->first; });
            it = used ? std::next(it) : impl_->gains.erase(it);
        }
    }
    for (Marker& m : impl_->markers)
        if (m.token == token) {
            m.gain = gain;
            m.glide = glide;
        }
}

bool Engine::Paused() const { return impl_->pauseReq.load(); }
double Engine::Position() const { return impl_->Position(); }
float Engine::PlayingGain() const { return impl_->playingGain.load(); }
unsigned Engine::Rate() const { return impl_->rate; }

void Engine::SetScope(bool on) {
    Impl& d = *impl_;
    if (on) {
        std::lock_guard<std::mutex> lock(d.scopeMx);
        if (!d.scopeOn) {
            // Made before scopeOn says it exists, so the render thread only ever sees the pair
            // together; it stays for the session once made, like the other playback buffers.
            if (d.scope.empty()) d.scope.assign(Impl::kScope * 2, 0.0f);
            else std::fill(d.scope.begin(), d.scope.end(), 0.0f);
            d.scopeAt = 0;
        }
    }
    d.scopeOn = on;
}

size_t Engine::VisualSamples(float* out, size_t frames, double& time) const {
    Impl& d = *impl_;
    std::fill_n(out, frames * 2, 0.0f);
    if (d.out.Dsd() != DsdTransport::None) return 0;  // DSD payload isn't audio to draw
    std::lock_guard<std::mutex> lock(d.ringMx);
    unsigned rate = d.rate.load();
    if (!rate || !d.cap || !d.writePos) return 0;
    const auto center = d.out.PlayedPosition();
    time = (double)center / rate;
    const int64_t first = (int64_t)center - (int64_t)(frames / 2);
    const auto oldest = d.writePos > d.cap ? d.writePos - d.cap : 0;
    int64_t begin = std::max(first, (int64_t)oldest), end = std::min(first + (int64_t)frames, (int64_t)d.writePos);
    if (begin < end) {
        size_t slot = (size_t)((uint64_t)begin % d.cap), count = (size_t)(end - begin);
        float* dest = out + (begin - first) * 2;
        size_t contiguous = std::min(count, d.cap - slot);
        memcpy(dest, d.ring.data() + slot * 2, contiguous * 2 * sizeof(float));
        if (contiguous < count) memcpy(dest + contiguous * 2, d.ring.data(), (count - contiguous) * 2 * sizeof(float));
    }
    return frames;
}

bool Engine::WaveformPeaks(uint8_t* out, size_t buckets) const {
    if (!out || !buckets || buckets > 4096) return false;
    std::fill_n(out, buckets, uint8_t{});
    Impl& d = *impl_;
    if (d.out.Dsd() != DsdTransport::None) return false;  // DSD payload would read as noise
    std::lock_guard<std::mutex> lock(d.ringMx);
    unsigned rate = d.rate.load();
    if (!rate || !d.cap || !d.writePos) return false;
    uint64_t end = std::min(d.out.PlayedPosition(), d.writePos);
    uint64_t frames = std::max(1u, rate / 4), first = end > frames ? end - frames : 0;
    uint64_t oldest = std::max<uint64_t>(d.waveStart, d.writePos > d.cap ? d.writePos - d.cap : 0);
    if (end <= oldest) return false;
    if (d.wavePos < oldest || d.wavePos > end) {
        d.waveMotion = {};
        d.wavePos = oldest;
    }
    while (d.wavePos < end) {
        size_t slot = (size_t)(d.wavePos % d.cap), count = (size_t)std::min<uint64_t>(end - d.wavePos, d.cap - slot);
        d.waveMotion.Add(d.ring.data() + slot * 2, count, rate);
        d.wavePos += count;
    }
    // Frame `at` falls in bucket (at - base) * buckets / frames, so bucket b runs from frame
    // base + ceil(b * frames / buckets) up to the next bucket's first. Walking each bucket's frames
    // as contiguous runs of the ring keeps the 64-bit divisions out of the per-sample loop, which
    // runs under the lock the audio thread writes through, up to sixty times a second. CompandPeak
    // is monotonic, so each bucket's loudest linear sample is companded once: the same bytes.
    const uint64_t start = std::max(first, oldest);
    const int64_t base = (int64_t)end - (int64_t)frames;
    const float* ring = d.ring.data();
    for (size_t b = 0; b < buckets; ++b) {
        const int64_t lo = base + (int64_t)((b * frames + buckets - 1) / buckets);
        const int64_t hi = base + (int64_t)(((b + 1) * frames + buckets - 1) / buckets);
        uint64_t at = (uint64_t)std::max(lo, (int64_t)start);
        const uint64_t stop = (uint64_t)std::max(std::min(hi, (int64_t)end), (int64_t)at);
        float peak = 0;
        while (at < stop) {
            size_t slot = (size_t)(at % d.cap), count = (size_t)std::min<uint64_t>(stop - at, d.cap - slot);
            for (const float *s = ring + slot * 2, *e = s + count * 2; s != e; s += 2)
                peak = std::max(peak, std::max(std::fabs(s[0]), std::fabs(s[1])));
            at += count;
        }
        out[b] = CompandPeak(peak);
    }
    d.waveMotion.Shape(out, buckets);
    return true;
}

bool Engine::WaveformBands(float* energy, size_t buckets) const {
    if (!energy || !buckets || buckets > 4096) return false;
    std::fill_n(energy, buckets * kMoodBands, 0.0f);
    Impl& d = *impl_;
    if (d.out.Dsd() != DsdTransport::None) return false;  // DSD payload would read as noise
    // Copy the analysis window out under ringMx so the IIR filter pass never holds the audio lock.
    unsigned rate = 0;
    uint64_t end = 0, frames = 0, first = 0;
    std::vector<float> window;
    {
        std::lock_guard<std::mutex> lock(d.ringMx);
        rate = d.rate.load();
        if (!rate || !d.cap || !d.writePos) return false;
        end = std::min(d.out.PlayedPosition(), d.writePos);
        frames = std::max(1u, rate / 4);
        first = end > frames ? end - frames : 0;
        const uint64_t oldest = std::max<uint64_t>(d.waveStart, d.writePos > d.cap ? d.writePos - d.cap : 0);
        first = std::max(first, oldest);
        if (end <= first) return false;
        const size_t total = (size_t)(end - first);
        window.resize(total * 2);
        size_t dstAt = 0;
        for (uint64_t at = first; at < end;) {
            const size_t slot = (size_t)(at % d.cap);
            const size_t count = (size_t)std::min<uint64_t>(end - at, d.cap - slot);
            memcpy(window.data() + dstAt * 2, d.ring.data() + slot * 2, count * 2 * sizeof(float));
            dstAt += count;
            at += count;
        }
    }
    // One bucket's frames at a time, through one split that runs on across the window so the filters
    // stay settled.
    MoodSplit split;
    split.Begin(rate);
    const int64_t base = (int64_t)end - (int64_t)frames;  // before the track's start early on
    for (size_t b = 0; b < buckets; ++b) {
        uint64_t from = (uint64_t)std::max<int64_t>((int64_t)first, base + (int64_t)(frames * b / buckets));
        uint64_t to = (uint64_t)std::max<int64_t>((int64_t)from, base + (int64_t)(frames * (b + 1) / buckets));
        if (to <= from) continue;
        double sums[kMoodBands] = {};
        split.Add(window.data() + (size_t)(from - first) * 2, (size_t)(to - from), sums);
        for (int band = 0; band < kMoodBands; ++band) energy[b * kMoodBands + band] = (float)(sums[band] / (to - from));
    }
    return true;
}

size_t Engine::Scope(float* out, size_t frames) const {
    Impl& d = *impl_;
    if (d.out.Dsd() != DsdTransport::None) {  // DSD has no waveform to show
        std::fill_n(out, frames * 2, 0.0f);
        return 0;
    }
    std::lock_guard<std::mutex> lock(d.scopeMx);
    const size_t capacity = d.scope.size() / 2;
    frames = std::min(frames, capacity);
    for (size_t i = 0; i < frames; ++i) {
        size_t at = (d.scopeAt + capacity - frames + i) % capacity;
        out[i * 2] = d.scope[at * 2];
        out[i * 2 + 1] = d.scope[at * 2 + 1];
    }
    return frames;
}

double Engine::Duration() const {
    std::lock_guard<std::mutex> lock(impl_->ringMx);
    const Marker* m = impl_->MarkerAt(impl_->out.PlayedPosition());
    if (!m && !impl_->markers.empty()) m = &impl_->markers.front();
    return m ? m->duration : 0;
}

std::wstring Engine::TakeError(unsigned long long token) {
    std::lock_guard<std::mutex> lock(impl_->errMx);
    auto& errors = impl_->errors;
    auto at = token ? std::find_if(errors.begin(), errors.end(),
        [token](const auto& error) { return error.first == token; }) : errors.begin();
    if (at == errors.end()) return {};
    std::wstring message = std::move(at->second);
    errors.erase(at);
    return message;
}
