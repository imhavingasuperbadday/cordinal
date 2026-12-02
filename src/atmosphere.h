// Track feel (Preferences > View, "Track feel", off by default): senses whether the playing track
// feels Warm, Cool, Dark, Bright, Dreamy or Electric from its sound (Peaks or live audio bands) and
// cover art, shaping palette warmth, cover halation, waveform glow, playing-row underglow, and a
// depth-layered 2.5D field of overlapping beat-pulsing circles behind the track list.
//
// Everything here is pure portable C++20: zero platform dependencies, zero per-frame allocations,
// and every palette transformation backs off until PaletteLegibility passes.
#pragma once

#include "theme_palette.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

struct Peaks;

namespace atmosphere {

enum class FeelKind : uint8_t {
    None = 0,
    Warm,      // cozy hearthlight amber & terracotta warmth
    Cool,      // frosted cyan & twilight slate clarity
    Dark,      // deep velvet obsidian & nocturnal indigo
    Bright,    // sunlit champagne-gold & sky ivory lift
    Dreamy,    // soft twilight lavender & blush rose
    Electric,  // vivid harmonized accent & midnight contrast
    Count
};

constexpr int kStrengthChoices = 3;  // 0 Subtle, 1 Normal (default), 2 Rich
constexpr int kStrengths = 4;        // effective levels: 0 Off, 1 Subtle, 2 Normal, 3 Rich

struct FeelConfig {
    bool enabled = false;  // Preferences > View > Track feel (toggle, off by default)
    int strength = 1;      // Preferences > View > Track feel strength (0 Subtle, 1 Normal, 2 Rich)
    int EffectiveStrength() const { return enabled ? std::clamp(strength, 0, kStrengthChoices - 1) + 1 : 0; }
};

FeelConfig& TrackFeelConfig();  // UI thread only

struct ArtProfile {
    bool valid = false;
    double hue = -1;       // CoverHue result (-1 gray, 0..360 chromatic, kCoverBlack/kCoverWhite)
    float warmth = 0;      // -1 icy cool .. +1 warm ember/gold
    float luma = 0.5f;     // 0 pitch black .. 1 bright white
    float chroma = 0;      // 0 muted/monochrome .. 1 vivid saturated
    float contrast = 0;    // 0 flat/hazy .. 1 stark light/dark spread
};

struct AudioProfile {
    bool valid = false;
    float bass = 0;      // normalized share of spectral energy, 0..1
    float mid = 0;       // normalized share of spectral energy, 0..1
    float treble = 0;    // normalized share of spectral energy, 0..1
    float energy = 0;    // mean loudness / density, 0..1
    float crest = 0;     // transient punchiness (peak - rms), 0..1
    float dynamics = 0;  // loudness variance across the track, 0..1
};

struct TrackFeel {
    FeelKind kind = FeelKind::None;
    float intensity = 0;     // 0..1
    float warmth = 0;        // -1 cool .. +1 warm
    float luma = 0;          // -1 dark .. +1 bright
    float energy = 0;        // 0..1 serene .. kinetic
    Rgb primary = kNoRgb;    // main atmospheric light colour
    Rgb secondary = kNoRgb;  // harmonic secondary light colour

    bool Active() const { return kind != FeelKind::None && intensity > 0.01f; }
    bool operator==(const TrackFeel&) const = default;
};

// Smoothly crossfades between TrackFeel states over ~450 ms so track switches glide organically.
class FeelSmoother {
public:
    void SetTarget(const TrackFeel& target, double nowSeconds, bool animate = true);
    void Clear();
    bool Step(double nowSeconds);
    bool Transitioning() const { return active_; }
    const TrackFeel& Current() const { return current_; }
    const TrackFeel& Target() const { return target_; }

private:
    TrackFeel from_{}, current_{}, target_{};
    double start_ = 0;
    bool active_ = false;
};

// One 2.5D translucent circle behind the track list. Orbs hold a fixed depth `z` (0 far back .. 1
// closest foreground) and are always drawn sorted back-to-front with true alpha blending so
// overlapping layers never pop or cut holes into each other.
struct Orb {
    bool active = false;
    uint32_t serial = 0;     // monotonic tie-breaker for stable back-to-front order
    uint8_t tier = 1;        // 0 large anchor, 1 medium, 2 small/tiny satellite
    bool spinner = false;    // gently rotates a soft orbital crescent sheen that kicks on beats
    bool useSecondary = false;
    float z = 0.5f;          // 0..1 depth layer (controls parallax speed, scale & beat swell)
    float x = 0, y = 0;      // normalized 0..1 in the ambient area
    float vx = 0, vy = 0;    // current smooth velocity (normalized units / second)
    float driftX = 0, driftY = 0;  // natural ambient drift velocity
    float radius = 0.08f;    // base radius as fraction of min(width, height)
    float age = 0, life = 1; // seconds (negative age = staggered bloom delay)
    float weight = 0.5f;     // 0..1 peak opacity weight (kept deliberately low & quiet)
    float phase = 0;         // gentle sway phase
    float angle = 0;         // current rotation angle in radians (used by spinners)
    float spinVel = 0;       // current angular velocity (rad/s)
    float baseSpin = 0;      // calm resting spin velocity (rad/s)
    float pulse = 0;         // damped harmonic beat swell (0..1)
    float pulseVel = 0;      // harmonic spring velocity
};

// Fixed-size, zero-allocation 2.5D orb field behind the track list. Combines three size tiers
// (large anchors, medium orbs with an occasional gentle spinner, and small drifting orbs), soft
// orb-to-orb buoyancy physics, smooth beat springs, cursor wake, and scroll parallax.
class OrbField {
public:
    static constexpr size_t kMaxOrbs = 14;

    explicit OrbField(uint32_t seed = 0x51A7C3D9u) : rng_(seed ? seed : 1) {}

    void Step(const TrackFeel& feel, const float bands[3], float beat, bool heard, float dt);
    void SetPointer(float nx, float ny, bool inside);
    void NudgeScroll(float deltaY);
    void Clear();

    bool Active() const { return activeCount_ > 0 && masterFade_ > 0.002f; }
    float Beat() const { return beatSpring_; }
    float MasterFade() const { return masterFade_; }
    FeelKind Kind() const { return kind_; }
    Rgb Primary() const { return primary_; }
    Rgb Secondary() const { return secondary_; }
    const std::array<Orb, kMaxOrbs>& Orbs() const { return orbs_; }

    size_t SortedOrder(size_t out[kMaxOrbs]) const;
    static float OrbAlpha(const Orb& o);

private:
    float Rand01();
    float RandRange(float lo, float hi) { return lo + (hi - lo) * Rand01(); }
    void SpawnOne(FeelKind kind, float delay);

    std::array<Orb, kMaxOrbs> orbs_{};
    size_t activeCount_ = 0;
    uint32_t nextSerial_ = 1;
    FeelKind kind_ = FeelKind::None;
    Rgb primary_ = kNoRgb, secondary_ = kNoRgb;
    float colorR1_ = 0, colorG1_ = 0, colorB1_ = 0;
    float colorR2_ = 0, colorG2_ = 0, colorB2_ = 0;
    bool colorInit_ = false;
    float beatSpring_ = 0;
    float prevBeat_ = 0;
    float swell_ = 0;
    float masterFade_ = 0;
    float spawnAccum_ = 0;
    float ptrX_ = 0.5f, ptrY_ = 0.5f;
    float ptrVx_ = 0.0f, ptrVy_ = 0.0f;
    bool ptrInside_ = false;
    uint32_t rng_ = 1;
};

ArtProfile AnalyzeArt(const uint8_t* pixels, size_t count, bool bgr);
AudioProfile AnalyzePeaks(const Peaks& peaks);
AudioProfile AnalyzeLive(const float* bands, const uint8_t* peaks, int buckets);
TrackFeel Evaluate(const AudioProfile& audio, const ArtProfile& art);

bool FeelPalette(const Palette& base, const TrackFeel& feel, int strength, Palette& out);
Rgb FeelPlayerSurface(const Palette& p, Rgb baseSurface, const TrackFeel& feel, int strength);
Rgb FeelWaveGlow(Rgb waveColor, const TrackFeel& feel, int strength, float pos01, float beat);
Rgb FeelPlayingRowBg(Rgb rowBg, const TrackFeel& feel, int strength, bool dark, float pos01, float beat);
Rgb FeelCoverRim(const Palette& p, const TrackFeel& feel, int strength, float breath);
void RenderCoverAura(uint32_t* pixels, int w, int h, int coverX, int coverY, int coverW, int coverH, Rgb bg, bool dark,
                     const TrackFeel& feel, int strength, float phase, float beat, bool bgr);

Rgb MixRgb(Rgb a, Rgb b, float t);
const wchar_t* FeelName(FeelKind kind);
const wchar_t* FeelGlyph(FeelKind kind);

}  // namespace atmosphere
