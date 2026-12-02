// Track feel & 2.5D beat-pulsing circles implementation (see atmosphere.h).
#include "atmosphere.h"
#include "peaks.h"

#include <algorithm>
#include <cmath>

namespace atmosphere {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kTransitionSeconds = 0.45;
constexpr float kStrengthScale[kStrengths] = {0.0f, 0.58f, 1.0f, 1.42f};

float StrengthScale(int strength) {
    return kStrengthScale[std::clamp(strength, 0, kStrengths - 1)];
}

Rgb BlendRgb(Rgb a, Rgb b, double t) {
    t = std::clamp(t, 0.0, 1.0);
    auto ch = [t](int x, int y) { return std::clamp((int)std::lround(x + (y - x) * t), 0, 255); };
    return (Rgb)(ch(a >> 16 & 255, b >> 16 & 255) << 16 |
                 ch(a >> 8 & 255, b >> 8 & 255) << 8 |
                 ch(a & 255, b & 255));
}

bool IsTintable(const Palette& p) {
    const Palette& root = p.from ? *p.from : p;
    return &root == &LightPalette() || &root == &DarkPalette();
}

Rgb ReadableOn(Rgb c, Rgb ground, Rgb selection, double need, bool dark) {
    for (int i = 0; i < 24 && (Contrast(c, ground) < need || Contrast(c, selection) < 3.0); ++i)
        c = BlendRgb(c, dark ? 0xFFFFFF : 0x000000, 0.10);
    return c;
}

Rgb LegibleSurfaceWash(const Palette& p, Rgb base, Rgb target, double t) {
    for (; t > 0.004; t *= 0.8) {
        Rgb s = BlendRgb(base, target, std::min(t, 0.9));
        if (Contrast(p.text, s) >= 7.0 && Contrast(p.sub, s) >= 4.5 &&
            Contrast(p.accent, s) >= 3.0 && Contrast(p.playing, s) >= 3.0)
            return s;
    }
    return base;
}

float SmoothStep(float x) {
    x = std::clamp(x, 0.0f, 1.0f);
    return x * x * (3.0f - 2.0f * x);
}

void SignatureLights(FeelKind kind, const ArtProfile& art, Rgb& primary, Rgb& secondary) {
    switch (kind) {
        case FeelKind::Warm:     primary = 0xFFA248; secondary = 0xDF6330; break;
        case FeelKind::Cool:     primary = 0x56C8EC; secondary = 0x5E82F0; break;
        case FeelKind::Dark:     primary = 0x6250A8; secondary = 0x352B5E; break;
        case FeelKind::Bright:   primary = 0xFFE38C; secondary = 0xA2D8FA; break;
        case FeelKind::Dreamy:   primary = 0xB892FA; secondary = 0xEC98BC; break;
        case FeelKind::Electric: primary = 0x4EDEF8; secondary = 0xEE5EA4; break;
        default:                 primary = kNoRgb;   secondary = kNoRgb;   return;
    }
    if (art.valid && art.hue >= 0 && !IsAchromaticCover(art.hue)) {
        const Rgb coverVivid = HsvColor(art.hue, 0.66, 0.94);
        const Rgb coverHarmonic = HsvColor(std::fmod(art.hue + 32.0, 360.0), 0.60, 0.90);
        const double blendP = kind == FeelKind::Electric ? 0.56 : kind == FeelKind::Dark ? 0.36 : 0.30;
        const double blendS = kind == FeelKind::Electric ? 0.44 : 0.24;
        primary = BlendRgb(primary, coverVivid, blendP);
        secondary = BlendRgb(secondary, coverHarmonic, blendS);
    }
}

}  // namespace

Rgb MixRgb(Rgb a, Rgb b, float t) { return BlendRgb(a, b, (double)t); }

FeelConfig& TrackFeelConfig() {
    static FeelConfig cfg;
    return cfg;
}

void FeelSmoother::SetTarget(const TrackFeel& target, double nowSeconds, bool animate) {
    if (target == target_ && (active_ || current_ == target)) return;
    target_ = target;
    if (!animate) {
        from_ = current_ = target;
        active_ = false;
        return;
    }
    from_ = current_;
    start_ = nowSeconds;
    active_ = true;
}

void FeelSmoother::Clear() {
    from_ = current_ = target_ = {};
    active_ = false;
}

bool FeelSmoother::Step(double nowSeconds) {
    if (!active_) return false;
    double elapsed = std::max(0.0, nowSeconds - start_);
    if (elapsed >= kTransitionSeconds) {
        current_ = target_;
        active_ = false;
        return false;
    }
    float t = SmoothStep((float)(elapsed / kTransitionSeconds));
    TrackFeel out = target_;
    if (target_.kind == FeelKind::None && t < 0.98f) out.kind = from_.kind;
    out.intensity = from_.intensity + (target_.intensity - from_.intensity) * t;
    out.warmth = from_.warmth + (target_.warmth - from_.warmth) * t;
    out.luma = from_.luma + (target_.luma - from_.luma) * t;
    out.energy = from_.energy + (target_.energy - from_.energy) * t;
    if (from_.primary != kNoRgb && target_.primary != kNoRgb) {
        out.primary = BlendRgb(from_.primary, target_.primary, t);
        out.secondary = BlendRgb(from_.secondary, target_.secondary, t);
    } else if (target_.primary == kNoRgb) {
        out.primary = from_.primary;
        out.secondary = from_.secondary;
    }
    current_ = out;
    return true;
}

// ---------------------------------------------------------------------------
// OrbField: depth-layered 2.5D beat-pulsing circles behind the track list

float OrbField::Rand01() {
    uint32_t x = rng_;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rng_ = x ? x : 1u;
    return (float)(rng_ & 0x00FFFFFFu) / 16777216.0f;
}

float OrbField::OrbAlpha(const Orb& o) {
    if (!o.active || o.life <= 0.0f || o.age <= 0.0f) return 0.0f;
    const float fadeIn = std::min(2.6f, o.life * 0.24f);
    const float fadeOut = std::min(3.2f, o.life * 0.28f);
    float env = 1.0f;
    if (o.age < fadeIn) env = SmoothStep(o.age / fadeIn);
    else if (o.age > o.life - fadeOut) env = SmoothStep((o.life - o.age) / fadeOut);
    // Softly dissolve near the left edge so an orb is never razor-clipped by the area boundary.
    const float leftMargin = std::max(0.08f, o.radius * 0.85f);
    const float edgeL = SmoothStep(std::clamp((o.x - leftMargin) / 0.16f, 0.0f, 1.0f));
    const float edgeR = SmoothStep(std::clamp((1.06f - o.x) / 0.16f, 0.0f, 1.0f));
    const float edgeT = SmoothStep(std::clamp((o.y + 0.06f) / 0.16f, 0.0f, 1.0f));
    const float edgeB = SmoothStep(std::clamp((1.06f - o.y) / 0.16f, 0.0f, 1.0f));
    return o.weight * env * edgeL * edgeR * edgeT * edgeB;
}

void OrbField::Clear() {
    for (auto& o : orbs_) o.active = false;
    activeCount_ = 0;
    kind_ = FeelKind::None;
    primary_ = secondary_ = kNoRgb;
    colorInit_ = false;
    beatSpring_ = 0;
    prevBeat_ = 0;
    swell_ = 0;
    masterFade_ = 0;
    spawnAccum_ = 0;
    ptrInside_ = false;
    ptrVx_ = ptrVy_ = 0;
}

void OrbField::SetPointer(float nx, float ny, bool inside) {
    if (inside && ptrInside_) {
        ptrVx_ = std::clamp((nx - ptrX_) * 18.0f, -1.5f, 1.5f);
        ptrVy_ = std::clamp((ny - ptrY_) * 18.0f, -1.5f, 1.5f);
    } else {
        ptrVx_ = ptrVy_ = 0.0f;
    }
    ptrX_ = nx;
    ptrY_ = ny;
    ptrInside_ = inside;
}

void OrbField::NudgeScroll(float deltaY) {
    if (!activeCount_) return;
    const float dy = std::clamp(deltaY, -0.18f, 0.18f);
    for (auto& o : orbs_) {
        if (!o.active) continue;
        // Foreground orbs shift more than deep background ones for subtle 2.5D scroll parallax.
        const float parallax = 0.18f + 0.52f * o.z;
        o.vy = std::clamp(o.vy + dy * parallax * 1.4f, -0.22f, 0.22f);
        if (o.spinner) o.spinVel += dy * 1.6f;
    }
}

void OrbField::SpawnOne(FeelKind kind, float delay) {
    Orb* slot = nullptr;
    for (auto& o : orbs_) {
        if (!o.active) {
            slot = &o;
            break;
        }
    }
    if (!slot) return;

    int bigCount = 0, midCount = 0, tinyCount = 0, spinners = 0;
    for (const auto& o : orbs_) {
        if (!o.active) continue;
        if (o.tier == 0) ++bigCount;
        else if (o.tier == 1) ++midCount;
        else ++tinyCount;
        if (o.spinner) ++spinners;
    }

    // Balanced scale mix: 2-3 medium-large anchors, 3-4 medium orbs (1-2 gently spinning), 4-5 small orbs.
    uint8_t tier = 2;
    if (bigCount < 3 && bigCount * 2 <= midCount) tier = 0;
    else if (midCount < 4 && midCount <= tinyCount) tier = 1;
    else if (tinyCount < 5) tier = 2;
    else tier = (bigCount <= midCount) ? 0 : 1;

    Orb o{};
    o.active = true;
    o.serial = nextSerial_++;
    o.tier = tier;
    o.phase = RandRange(0.0f, 6.283185f);
    o.useSecondary = Rand01() < 0.44f;

    if (tier == 0) {
        o.z = RandRange(0.06f, 0.42f);
        o.radius = RandRange(0.105f, 0.155f);
        o.weight = RandRange(0.42f, 0.62f);
        o.life = RandRange(15.0f, 22.0f);
    } else if (tier == 1) {
        o.z = RandRange(0.38f, 0.76f);
        o.radius = RandRange(0.056f, 0.094f);
        o.weight = RandRange(0.46f, 0.68f);
        o.life = RandRange(12.0f, 18.0f);
        if (spinners < 2 && (spinners == 0 || Rand01() < 0.45f)) {
            o.spinner = true;
            o.angle = RandRange(0.0f, 6.283185f);
            const float dir = Rand01() < 0.5f ? -1.0f : 1.0f;
            o.baseSpin = dir * RandRange(0.28f, 0.58f);
            o.spinVel = o.baseSpin;
        }
    } else {
        o.z = RandRange(0.56f, 0.98f);
        o.radius = RandRange(0.020f, 0.044f);
        o.weight = RandRange(0.50f, 0.74f);
        o.life = RandRange(9.5f, 15.5f);
    }

    // Pick a quiet open spot away from existing same-tier orbs so nothing spawns right on top of another.
    float bestX = RandRange(0.26f, 0.88f), bestY = RandRange(0.14f, 0.86f);
    float bestDist = -1.0f;
    for (int attempt = 0; attempt < 5; ++attempt) {
        const float cx = RandRange(0.26f, 0.88f);
        const float cy = RandRange(0.14f, 0.86f);
        float minD = 9.0f;
        for (const auto& other : orbs_) {
            if (!other.active) continue;
            const float dx = cx - other.x, dy = cy - other.y;
            const float d = std::sqrt(dx * dx + dy * dy) - (o.radius + other.radius) * 0.5f;
            if (d < minD) minD = d;
        }
        if (minD > bestDist) {
            bestDist = minD;
            bestX = cx;
            bestY = cy;
        }
    }
    o.x = bestX;
    o.y = bestY;

    const float speedScale = (0.45f + 0.65f * o.z) * (tier == 2 ? 1.25f : 1.0f);
    switch (kind) {
        case FeelKind::Warm:
            o.driftX = RandRange(-0.007f, 0.007f) * speedScale;
            o.driftY = -RandRange(0.007f, 0.015f) * speedScale;
            break;
        case FeelKind::Cool:
            o.driftX = -RandRange(0.007f, 0.014f) * speedScale;
            o.driftY = RandRange(-0.005f, 0.005f) * speedScale;
            break;
        case FeelKind::Dark:
            o.driftX = RandRange(-0.005f, 0.005f) * speedScale;
            o.driftY = RandRange(-0.005f, 0.005f) * speedScale;
            break;
        case FeelKind::Bright:
            o.driftX = RandRange(-0.006f, 0.008f) * speedScale;
            o.driftY = -RandRange(0.008f, 0.016f) * speedScale;
            break;
        case FeelKind::Dreamy:
            o.driftX = RandRange(-0.006f, 0.006f) * speedScale;
            o.driftY = RandRange(-0.007f, 0.006f) * speedScale;
            break;
        case FeelKind::Electric:
            o.driftX = -RandRange(0.009f, 0.017f) * speedScale;
            o.driftY = RandRange(-0.008f, 0.008f) * speedScale;
            break;
        default:
            o.driftX = RandRange(-0.006f, 0.006f) * speedScale;
            o.driftY = RandRange(-0.006f, 0.006f) * speedScale;
            break;
    }
    o.vx = o.driftX;
    o.vy = o.driftY;
    // Always start at age <= 0 so every orb blooms smoothly from alpha 0 (zero pop-in).
    o.age = -std::max(0.0f, delay);
    *slot = o;
}

void OrbField::Step(const TrackFeel& feel, const float bands[3], float beat, bool heard, float dt) {
    dt = std::clamp(dt, 0.0f, 0.05f);
    beat = std::clamp(beat, 0.0f, 1.0f);

    const float beatRise = std::max(0.0f, beat - prevBeat_);
    prevBeat_ = beat;
    const float beatRate = beat > beatSpring_ ? 14.0f : 3.8f;
    beatSpring_ += (beat - beatSpring_) * std::min(1.0f, dt * beatRate);

    float bBand = 0, mBand = 0, tBand = 0;
    if (heard && bands) {
        bBand = std::clamp(std::sqrt(std::max(0.0f, bands[0])) * 2.4f, 0.0f, 1.0f);
        mBand = std::clamp(std::sqrt(std::max(0.0f, bands[1])) * 2.4f, 0.0f, 1.0f);
        tBand = std::clamp(std::sqrt(std::max(0.0f, bands[2])) * 2.6f, 0.0f, 1.0f);
    }
    const float audioEnergy = std::clamp((bBand + mBand + tBand) / 3.0f, 0.0f, 1.0f);
    const float targetSwell = heard ? std::clamp(0.16f + audioEnergy * 0.44f + beatSpring_ * 0.50f, 0.0f, 1.0f) : 0.0f;
    swell_ += (targetSwell - swell_) * std::min(1.0f, dt * (targetSwell > swell_ ? 9.0f : 2.8f));

    const bool activeFeel = heard && feel.Active() && feel.primary != kNoRgb;
    const float fadeTarget = activeFeel ? 1.0f : 0.0f;
    masterFade_ += (fadeTarget - masterFade_) * std::min(1.0f, dt * (activeFeel ? 1.8f : 1.1f));
    if (!activeFeel && masterFade_ < 0.004f) {
        Clear();
        return;
    }

    if (activeFeel) {
        kind_ = feel.kind;
        const Rgb p1 = feel.primary;
        const Rgb p2 = feel.secondary != kNoRgb ? feel.secondary : feel.primary;
        const float tr1 = (float)((p1 >> 16) & 255), tg1 = (float)((p1 >> 8) & 255), tb1 = (float)(p1 & 255);
        const float tr2 = (float)((p2 >> 16) & 255), tg2 = (float)((p2 >> 8) & 255), tb2 = (float)(p2 & 255);
        if (!colorInit_) {
            colorR1_ = tr1; colorG1_ = tg1; colorB1_ = tb1;
            colorR2_ = tr2; colorG2_ = tg2; colorB2_ = tb2;
            colorInit_ = true;
        } else {
            const float k = std::min(1.0f, dt * 2.6f);
            colorR1_ += (tr1 - colorR1_) * k; colorG1_ += (tg1 - colorG1_) * k; colorB1_ += (tb1 - colorB1_) * k;
            colorR2_ += (tr2 - colorR2_) * k; colorG2_ += (tg2 - colorG2_) * k; colorB2_ += (tb2 - colorB2_) * k;
        }
        auto pack = [](float r, float g, float b) -> Rgb {
            return (Rgb)(std::clamp((int)std::lround(r), 0, 255) << 16 |
                         std::clamp((int)std::lround(g), 0, 255) << 8 |
                         std::clamp((int)std::lround(b), 0, 255));
        };
        primary_ = pack(colorR1_, colorG1_, colorB1_);
        secondary_ = pack(colorR2_, colorG2_, colorB2_);
    }

    // Soft pairwise repulsion between orbs in similar depth bands so they glide around each other
    // gracefully instead of clumping, while orbs at different depths freely overlap in 2.5D.
    for (size_t i = 0; i < kMaxOrbs; ++i) {
        auto& a = orbs_[i];
        if (!a.active || a.age < 0.0f) continue;
        for (size_t j = i + 1; j < kMaxOrbs; ++j) {
            auto& b = orbs_[j];
            if (!b.active || b.age < 0.0f) continue;
            if (std::abs(a.z - b.z) > 0.34f) continue;
            const float dx = b.x - a.x, dy = b.y - a.y;
            const float distSq = dx * dx + dy * dy;
            const float minSep = (a.radius + b.radius) * 0.92f;
            if (distSq > 1e-6f && distSq < minSep * minSep) {
                const float dist = std::sqrt(distSq);
                const float overlap = (minSep - dist) / minSep;
                const float push = overlap * 0.048f * dt;
                const float nx = dx / dist, ny = dy / dist;
                const float wa = b.radius / (a.radius + b.radius);
                const float wb = 1.0f - wa;
                a.vx -= nx * push * wa;
                a.vy -= ny * push * wa;
                b.vx += nx * push * wb;
                b.vy += ny * push * wb;
            }
        }
    }

    // Small orbs gently swirl near the closest large anchor orb (subtle orbital physics).
    for (size_t i = 0; i < kMaxOrbs; ++i) {
        auto& o = orbs_[i];
        if (!o.active || o.age < 0.0f || o.tier != 2) continue;
        float bestD = 0.42f;
        const Orb* anchor = nullptr;
        for (const auto& other : orbs_) {
            if (!other.active || other.age < 0.0f || other.tier != 0) continue;
            const float dx = other.x - o.x, dy = other.y - o.y;
            const float d = std::sqrt(dx * dx + dy * dy);
            if (d > 0.06f && d < bestD) {
                bestD = d;
                anchor = &other;
            }
        }
        if (anchor) {
            const float dx = anchor->x - o.x, dy = anchor->y - o.y;
            const float inv = 1.0f / std::max(0.06f, bestD);
            const float dir = (o.serial & 1u) ? 1.0f : -1.0f;
            // Gentle tangential swirl + soft radial spring toward an orbit ring around the anchor.
            const float targetOrbit = anchor->radius * 1.45f;
            const float radialErr = bestD - targetOrbit;
            o.vx += ((-dy * inv) * dir * 0.012f + (dx * inv) * radialErr * 0.035f) * dt;
            o.vy += ((dx * inv) * dir * 0.012f + (dy * inv) * radialErr * 0.035f) * dt;
        }
    }

    ptrVx_ *= std::max(0.0f, 1.0f - dt * 5.0f);
    ptrVy_ *= std::max(0.0f, 1.0f - dt * 5.0f);

    size_t live = 0;
    for (auto& o : orbs_) {
        if (!o.active) continue;
        o.age += dt;
        if (o.age >= o.life) {
            o.active = false;
            continue;
        }
        ++live;
        if (o.age < 0.0f) continue;

        o.phase += dt * (0.60f + 0.45f * o.z);

        // Per-orb damped harmonic beat spring tuned by tier (bass -> large, mid -> medium, treble -> small).
        const float bandDrive = o.tier == 0 ? bBand : o.tier == 1 ? mBand : tBand;
        const float pulseTarget = heard ? std::clamp(beat * 0.68f + bandDrive * 0.42f, 0.0f, 1.0f) : 0.0f;
        const float stiffness = o.tier == 0 ? 48.0f : o.tier == 1 ? 72.0f : 105.0f;
        const float damping = o.tier == 0 ? 11.5f : o.tier == 1 ? 14.0f : 16.5f;
        o.pulseVel += ((pulseTarget - o.pulse) * stiffness - o.pulseVel * damping) * dt;
        o.pulse = std::clamp(o.pulse + o.pulseVel * dt, 0.0f, 1.35f);

        // Gentle radial breath nudge on strong beat rises.
        if (heard && beatRise > 0.08f) {
            const float dx = o.x - 0.56f, dy = o.y - 0.50f;
            const float d = std::sqrt(dx * dx + dy * dy);
            if (d > 0.02f) {
                const float kick = beatRise * (0.010f + 0.014f * o.z);
                o.vx += (dx / d) * kick;
                o.vy += (dy / d) * kick;
            }
        }

        // Gentle cursor wake QoL: moving the mouse smoothly parts nearby orbs like calm water.
        if (ptrInside_) {
            const float dx = o.x - ptrX_, dy = o.y - ptrY_;
            const float dSq = dx * dx + dy * dy;
            const float wakeR = 0.24f + o.radius * 0.6f;
            if (dSq > 1e-5f && dSq < wakeR * wakeR) {
                const float d = std::sqrt(dSq);
                const float falloff = (1.0f - d / wakeR);
                const float push = falloff * falloff * (0.032f + 0.045f * o.z) * dt;
                o.vx += (dx / d) * push + ptrVx_ * falloff * 0.025f * dt;
                o.vy += (dy / d) * push + ptrVy_ * falloff * 0.025f * dt;
            }
        }

        // Smoothly steer velocity back toward ambient drift (with gentle pause-braking when paused).
        const float swayX = std::sin(o.phase * 0.72f) * 0.0038f;
        const float swayY = std::cos(o.phase * 0.58f) * 0.0038f;
        const float targetVx = activeFeel ? (o.driftX + swayX) * (1.0f + 0.22f * swell_) : 0.0f;
        const float targetVy = activeFeel ? (o.driftY + swayY) * (1.0f + 0.22f * swell_) : 0.0f;
        const float drag = activeFeel ? 1.85f : 2.6f;
        o.vx += (targetVx - o.vx) * std::min(1.0f, dt * drag);
        o.vy += (targetVy - o.vy) * std::min(1.0f, dt * drag);

        // Soft containment springs keep orbs smoothly inside the safe right region (never clipped hard).
        const float leftWall = 0.19f + o.radius * 0.70f;
        const float rightWall = 0.92f - o.radius * 0.35f;
        const float topWall = 0.10f + o.radius * 0.45f;
        const float botWall = 0.90f - o.radius * 0.45f;
        if (o.x < leftWall) o.vx += (leftWall - o.x) * 0.16f * dt;
        if (o.x > rightWall) o.vx -= (o.x - rightWall) * 0.14f * dt;
        if (o.y < topWall) o.vy += (topWall - o.y) * 0.14f * dt;
        if (o.y > botWall) o.vy -= (o.y - botWall) * 0.14f * dt;

        o.x += o.vx * dt;
        o.y += o.vy * dt;

        // Gentle spinner physics: calm continuous turn + slight beat kick that coasts back smoothly.
        if (o.spinner) {
            if (heard && beatRise > 0.07f) {
                const float sign = o.baseSpin >= 0.0f ? 1.0f : -1.0f;
                o.spinVel += sign * beatRise * 0.95f;
            }
            const float targetSpin = activeFeel ? o.baseSpin * (0.90f + 0.35f * swell_) : 0.0f;
            o.spinVel += (targetSpin - o.spinVel) * std::min(1.0f, dt * 1.9f);
            o.angle += o.spinVel * dt;
            if (o.angle > 6.283185f) o.angle -= 6.283185f;
            if (o.angle < 0.0f) o.angle += 6.283185f;
        }
    }

    if (activeFeel) {
        constexpr size_t kTargetOrbs = 10;
        if (live == 0) {
            // Stagger bloom delays so initial orbs breathe in gracefully instead of popping at once.
            for (size_t i = 0; i < 8; ++i) SpawnOne(feel.kind, (float)i * 0.22f);
            live = 8;
        }
        spawnAccum_ += dt * 0.72f;
        while (spawnAccum_ >= 1.0f) {
            spawnAccum_ -= 1.0f;
            if (live < kTargetOrbs) {
                SpawnOne(feel.kind, 0.0f);
                ++live;
            }
        }
    }
    activeCount_ = live;
}

size_t OrbField::SortedOrder(size_t out[kMaxOrbs]) const {
    size_t n = 0;
    for (size_t i = 0; i < kMaxOrbs; ++i)
        if (orbs_[i].active) out[n++] = i;
    for (size_t i = 1; i < n; ++i) {
        const size_t key = out[i];
        size_t j = i;
        while (j > 0 && (orbs_[key].z < orbs_[out[j - 1]].z ||
                         (orbs_[key].z == orbs_[out[j - 1]].z && orbs_[key].serial < orbs_[out[j - 1]].serial))) {
            out[j] = out[j - 1];
            --j;
        }
        out[j] = key;
    }
    return n;
}

// ---------------------------------------------------------------------------
// Visual & acoustic analysis

ArtProfile AnalyzeArt(const uint8_t* pixels, size_t count, bool bgr) {
    ArtProfile out{};
    if (!pixels || !count) return out;
    out.valid = true;
    out.hue = CoverHue(pixels, count, bgr);

    size_t step = std::max<size_t>(1, count / 4096), samples = 0;
    double lumaSum = 0, lumaSqSum = 0, chromaSum = 0;
    double warmWeighted = 0, weightSum = 0;
    for (size_t i = 0; i < count; i += step, ++samples) {
        const uint8_t* px = pixels + i * 4;
        const double r = px[bgr ? 2 : 0] / 255.0;
        const double g = px[1] / 255.0;
        const double b = px[bgr ? 0 : 2] / 255.0;
        const double luma = 0.299 * r + 0.587 * g + 0.114 * b;
        const double hi = std::max({r, g, b}), lo = std::min({r, g, b});
        const double sat = hi > 1e-4 ? (hi - lo) / hi : 0.0;
        lumaSum += luma;
        lumaSqSum += luma * luma;
        chromaSum += sat * (0.35 + 0.65 * hi);
        if (sat > 0.12 && hi > 0.12) {
            double h = hi == r ? std::fmod((g - b) / (hi - lo) + 6.0, 6.0)
                     : hi == g ? (b - r) / (hi - lo) + 2.0
                               : (r - g) / (hi - lo) + 4.0;
            h *= 60.0;
            const double w = sat * sat * (0.3 + 0.7 * hi);
            warmWeighted += w * std::cos((h - 25.0) * kPi / 180.0);
            weightSum += w;
        }
    }
    if (!samples) return out;
    const double meanLuma = lumaSum / (double)samples;
    const double varLuma = std::max(0.0, lumaSqSum / (double)samples - meanLuma * meanLuma);
    out.luma = (float)std::clamp(meanLuma, 0.0, 1.0);
    out.contrast = (float)std::clamp(std::sqrt(varLuma) * 2.5, 0.0, 1.0);
    out.chroma = (float)std::clamp(chromaSum / (double)samples * 1.45, 0.0, 1.0);
    out.warmth = weightSum > 1e-4 ? (float)std::clamp(warmWeighted / weightSum, -1.0, 1.0) : 0.0f;
    return out;
}

AudioProfile AnalyzePeaks(const Peaks& peaks) {
    AudioProfile out{};
    double bass = 0, mid = 0, treble = 0, rmsSum = 0, rmsSq = 0, crestSum = 0;
    int active = 0;
    for (int i = 0; i < kPeakBuckets; ++i) {
        const float b = peaks.mood[kMoodBass][i] / 255.0f;
        const float m = peaks.mood[kMoodMid][i] / 255.0f;
        const float t = peaks.mood[kMoodTreble][i] / 255.0f;
        const float r = peaks.rms[i] / 255.0f;
        const float v = peaks.v[i] / 255.0f;
        if (b + m + t < 0.04f && r < 0.02f) continue;
        bass += b;
        mid += m;
        treble += t;
        rmsSum += r;
        rmsSq += (double)r * r;
        crestSum += std::max(0.0f, v - r);
        ++active;
    }
    if (active < 4) return out;
    const double totalBands = bass + mid + treble;
    if (totalBands < 1e-4) return out;
    out.valid = true;
    out.bass = (float)(bass / totalBands);
    out.mid = (float)(mid / totalBands);
    out.treble = (float)(treble / totalBands);
    const double meanRms = rmsSum / active;
    const double varRms = std::max(0.0, rmsSq / active - meanRms * meanRms);
    out.energy = (float)std::clamp(meanRms, 0.0, 1.0);
    out.crest = (float)std::clamp((crestSum / active) * 2.6, 0.0, 1.0);
    out.dynamics = (float)std::clamp(std::sqrt(varRms) * 3.2, 0.0, 1.0);
    return out;
}

AudioProfile AnalyzeLive(const float* bands, const uint8_t* peaks, int buckets) {
    AudioProfile out{};
    if (!bands || !peaks || buckets <= 0) return out;
    constexpr double kRange = 45.0, kSilent = -100.0;
    auto decibels = [](float e) { return e > 0 ? 10.0 * std::log10((double)e) : -1e9; };
    double ceiling = kSilent;
    for (int i = 0; i < buckets * kMoodBands; ++i) ceiling = std::max(ceiling, decibels(bands[i]));
    if (ceiling <= kSilent) return out;
    const double floor = ceiling - kRange;
    double bSum = 0, mSum = 0, tSum = 0, pSum = 0, pSq = 0;
    int active = 0;
    for (int i = 0; i < buckets; ++i) {
        auto toNorm = [&](float e) {
            double d = decibels(e);
            return d > kSilent ? std::clamp((d - floor) / kRange, 0.0, 1.0) : 0.0;
        };
        const double b = toNorm(bands[i * kMoodBands + kMoodBass]);
        const double m = toNorm(bands[i * kMoodBands + kMoodMid]);
        const double t = toNorm(bands[i * kMoodBands + kMoodTreble]);
        const double p = peaks[i] / 255.0;
        if (b + m + t < 0.05 && p < 0.02) continue;
        bSum += b;
        mSum += m;
        tSum += t;
        pSum += p;
        pSq += p * p;
        ++active;
    }
    if (active < 4) return out;
    const double total = bSum + mSum + tSum;
    if (total < 1e-4) return out;
    out.valid = true;
    out.bass = (float)(bSum / total);
    out.mid = (float)(mSum / total);
    out.treble = (float)(tSum / total);
    const double meanP = pSum / active;
    const double varP = std::max(0.0, pSq / active - meanP * meanP);
    out.energy = (float)std::clamp(meanP * 0.85, 0.0, 1.0);
    out.dynamics = (float)std::clamp(std::sqrt(varP) * 3.0, 0.0, 1.0);
    out.crest = std::clamp(out.dynamics * 0.75f, 0.0f, 1.0f);
    return out;
}

TrackFeel Evaluate(const AudioProfile& audio, const ArtProfile& art) {
    TrackFeel out{};
    if (!audio.valid && !art.valid) return out;

    const float aw = audio.valid ? (art.valid ? 0.64f : 1.0f) : 0.0f;
    const float vw = art.valid ? (audio.valid ? 0.36f : 1.0f) : 0.0f;
    float scores[(int)FeelKind::Count] = {};

    if (audio.valid) {
        const float b = audio.bass - 0.35f;
        const float m = audio.mid - 0.40f;
        const float t = audio.treble - 0.25f;
        const float calm = 1.0f - audio.energy;
        const float smooth = 1.0f - audio.crest;

        const float warmA = 0.44f + b * 0.90f + m * 1.15f - t * 1.35f + smooth * 0.26f -
                            std::abs(audio.energy - 0.48f) * 0.32f;
        const float coolA = 0.42f - b * 1.35f + m * 0.60f + t * 0.95f + calm * 0.18f + smooth * 0.16f;
        const float darkA = 0.39f + b * 2.05f - t * 1.45f - m * 0.20f + audio.dynamics * 0.34f;
        const float brightA = 0.38f + t * 1.90f + m * 0.25f - b * 0.95f + audio.energy * 0.28f;
        const float dreamyA = 0.38f + m * 1.65f - std::abs(b - t) * 0.50f + calm * 0.48f + smooth * 0.38f -
                              audio.energy * 0.28f;
        const float vShape = std::min(audio.bass / 0.35f, audio.treble / 0.25f);
        const float elecA = 0.22f + (vShape - 0.90f) * 0.45f + audio.energy * 0.46f + audio.crest * 0.52f - m * 0.55f;

        scores[(int)FeelKind::Warm] += aw * warmA;
        scores[(int)FeelKind::Cool] += aw * coolA;
        scores[(int)FeelKind::Dark] += aw * darkA;
        scores[(int)FeelKind::Bright] += aw * brightA;
        scores[(int)FeelKind::Dreamy] += aw * dreamyA;
        scores[(int)FeelKind::Electric] += aw * elecA;
    }

    if (art.valid) {
        const bool isDuskHue = art.hue >= 245.0 && art.hue <= 338.0 && !IsAchromaticCover(art.hue);
        const float warmV = 0.36f + std::max(0.0f, art.warmth) * 0.72f - std::max(0.0f, -art.warmth) * 0.25f +
                            (1.0f - std::abs(art.luma - 0.48f) * 1.4f) * 0.12f;
        const float coolV = 0.36f + std::max(0.0f, -art.warmth) * 0.74f - std::max(0.0f, art.warmth) * 0.25f +
                            (art.luma > 0.35f ? 0.10f : 0.0f);
        const float darkV = 0.33f + std::max(0.0f, 0.46f - art.luma) * 1.55f +
                            (IsBlackCover(art.hue) ? 0.45f : 0.0f) + art.contrast * 0.16f;
        const float brightV = 0.33f + std::max(0.0f, art.luma - 0.54f) * 1.55f +
                              (IsWhiteCover(art.hue) ? 0.45f : 0.0f) + art.chroma * 0.12f;
        const float dreamyV = 0.33f + (isDuskHue ? 0.42f : 0.0f) + (1.0f - art.contrast) * 0.28f +
                              (1.0f - std::abs(art.chroma - 0.38f) * 1.5f) * 0.18f;
        const float elecV = 0.24f + std::max(0.0f, art.chroma - 0.48f) * 0.90f + art.contrast * 0.32f;

        scores[(int)FeelKind::Warm] += vw * warmV;
        scores[(int)FeelKind::Cool] += vw * coolV;
        scores[(int)FeelKind::Dark] += vw * darkV;
        scores[(int)FeelKind::Bright] += vw * brightV;
        scores[(int)FeelKind::Dreamy] += vw * dreamyV;
        scores[(int)FeelKind::Electric] += vw * elecV;
    }

    FeelKind best = FeelKind::Warm;
    float bestScore = -1e9f, secondScore = -1e9f;
    for (int i = 1; i < (int)FeelKind::Count; ++i) {
        if (scores[i] > bestScore) {
            secondScore = bestScore;
            bestScore = scores[i];
            best = (FeelKind)i;
        } else if (scores[i] > secondScore) {
            secondScore = scores[i];
        }
    }

    out.kind = best;
    const float margin = std::max(0.0f, bestScore - secondScore);
    out.intensity = std::clamp(0.58f + margin * 2.2f, 0.55f, 1.0f);
    const float audioWarmth = audio.valid ? std::clamp(((audio.bass - 0.35f) + (audio.mid - 0.40f) - (audio.treble - 0.25f) * 2.0f) * 1.8f, -1.0f, 1.0f) : 0.0f;
    const float audioLuma = audio.valid ? std::clamp(((audio.treble - 0.25f) - (audio.bass - 0.35f)) * 2.2f, -1.0f, 1.0f) : 0.0f;
    out.warmth = std::clamp(aw * audioWarmth + vw * (art.valid ? art.warmth : 0.0f), -1.0f, 1.0f);
    out.luma = std::clamp(aw * audioLuma + vw * (art.valid ? (art.luma * 2.0f - 1.0f) : 0.0f), -1.0f, 1.0f);
    out.energy = audio.valid ? std::clamp(audio.energy * 0.7f + audio.crest * 0.3f, 0.0f, 1.0f)
                             : (art.valid ? std::clamp(art.chroma * 0.6f + art.contrast * 0.4f, 0.0f, 1.0f) : 0.4f);
    SignatureLights(out.kind, art, out.primary, out.secondary);
    return out;
}

// ---------------------------------------------------------------------------
// Palette, surface, playing-row, waveform glow, and refined cover halation

bool FeelPalette(const Palette& base, const TrackFeel& feel, int strength, Palette& out) {
    if (strength <= 0 || !feel.Active() || !IsTintable(base)) return false;
    const bool dark = base.dark;
    const double baseK = (double)StrengthScale(strength) * (0.68 + 0.32 * (double)feel.intensity);

    Rgb bgTarget = base.bg, surfTarget = base.surface, accentTarget = feel.primary;
    double bgWeight = 0.16, surfWeight = 0.22, borderWeight = 0.26, accentWeight = 0.20;
    switch (feel.kind) {
        case FeelKind::Warm:
            bgTarget = dark ? 0x291D14 : 0xFAF2E4;
            surfTarget = dark ? 0x362619 : 0xF5E9D4;
            bgWeight = dark ? 0.34 : 0.42; surfWeight = dark ? 0.40 : 0.48; borderWeight = 0.34; accentWeight = 0.28;
            break;
        case FeelKind::Cool:
            bgTarget = dark ? 0x111E2B : 0xE8F3FA;
            surfTarget = dark ? 0x192B3D : 0xDCEEF8;
            bgWeight = dark ? 0.36 : 0.44; surfWeight = dark ? 0.42 : 0.50; borderWeight = 0.34; accentWeight = 0.28;
            break;
        case FeelKind::Dark:
            bgTarget = dark ? 0x06060B : 0xDFE0EA;
            surfTarget = dark ? 0x0C0C15 : 0xD3D5E2;
            bgWeight = dark ? 0.62 : 0.44; surfWeight = dark ? 0.58 : 0.50; borderWeight = 0.36; accentWeight = 0.24;
            break;
        case FeelKind::Bright:
            bgTarget = dark ? 0x282A35 : 0xFDFBF4;
            surfTarget = dark ? 0x343745 : 0xFAF6E8;
            bgWeight = dark ? 0.36 : 0.54; surfWeight = dark ? 0.40 : 0.54; borderWeight = 0.32; accentWeight = 0.24;
            break;
        case FeelKind::Dreamy:
            bgTarget = dark ? 0x20192F : 0xF4EEFA;
            surfTarget = dark ? 0x2C2240 : 0xECE2F7;
            bgWeight = dark ? 0.38 : 0.46; surfWeight = dark ? 0.44 : 0.52; borderWeight = 0.34; accentWeight = 0.28;
            break;
        case FeelKind::Electric:
            bgTarget = dark ? 0x111321 : 0xF0F4FD;
            surfTarget = dark ? 0x191D31 : 0xE6EEFA;
            bgWeight = dark ? 0.38 : 0.40; surfWeight = dark ? 0.42 : 0.46; borderWeight = 0.38; accentWeight = 0.32;
            break;
        default:
            return false;
    }

    const Palette* root = base.from ? base.from : &base;
    for (double k = baseK; k > 0.10; k *= 0.75) {
        Palette p = base;
        p.from = root;
        p.bg = BlendRgb(base.bg, bgTarget, std::min(0.85, bgWeight * k));
        p.surface = BlendRgb(base.surface, surfTarget, std::min(0.85, surfWeight * k));
        p.surface2 = BlendRgb(base.surface2, surfTarget, std::min(0.80, surfWeight * 0.85 * k));
        p.hover = BlendRgb(base.hover, surfTarget, std::min(0.85, (surfWeight + 0.06) * k));
        p.border = BlendRgb(base.border, accentTarget, std::min(0.45, borderWeight * 0.48 * k));
        p.select = BlendRgb(base.select, BlendRgb(surfTarget, accentTarget, dark ? 0.32 : 0.16),
                            std::min(0.70, 0.40 * k));
        if (accentTarget != kNoRgb) {
            Rgb acc = BlendRgb(base.accent, accentTarget, std::min(0.48, accentWeight * k));
            p.accent = ReadableOn(acc, p.bg, p.select, 3.2, dark);
            p.accent2 = BlendRgb(p.accent, 0xFFFFFF, dark ? 0.24 : 0.18);
            Rgb play = BlendRgb(base.playing, accentTarget, std::min(0.42, accentWeight * 0.9 * k));
            p.playing = ReadableOn(dark ? BlendRgb(play, 0xFFFFFF, 0.12) : play, p.bg, p.select, 3.2, dark);
        }
        if (PaletteLegibility(p).empty()) {
            out = p;
            return true;
        }
    }
    return false;
}

Rgb FeelPlayerSurface(const Palette& p, Rgb baseSurface, const TrackFeel& feel, int strength) {
    if (strength <= 0 || !feel.Active() || !IsTintable(p)) return baseSurface;
    const bool dark = p.dark;
    const double k = (double)StrengthScale(strength) * (0.68 + 0.32 * (double)feel.intensity);
    Rgb target = baseSurface;
    double amount = 0.26;
    switch (feel.kind) {
        case FeelKind::Warm:     target = dark ? 0x3D291A : 0xF7E6CC; amount = dark ? 0.40 : 0.45; break;
        case FeelKind::Cool:     target = dark ? 0x182E42 : 0xD9EEF9; amount = dark ? 0.42 : 0.46; break;
        case FeelKind::Dark:     target = dark ? 0x08080F : 0xCFD1DF; amount = dark ? 0.62 : 0.42; break;
        case FeelKind::Bright:   target = dark ? 0x373948 : 0xFDF9EA; amount = dark ? 0.36 : 0.52; break;
        case FeelKind::Dreamy:   target = dark ? 0x2E2344 : 0xEADFF8; amount = dark ? 0.44 : 0.48; break;
        case FeelKind::Electric: target = dark ? 0x1C1F38 : 0xE3EBFB; amount = dark ? 0.42 : 0.44; break;
        default: return baseSurface;
    }
    return LegibleSurfaceWash(p, baseSurface, target, amount * k);
}

Rgb FeelWaveGlow(Rgb waveColor, const TrackFeel& feel, int strength, float pos01, float beat) {
    if (strength <= 0 || !feel.Active() || feel.primary == kNoRgb) return waveColor;
    const float k = StrengthScale(strength) * (0.68f + 0.32f * feel.intensity);
    pos01 = std::clamp(pos01, 0.0f, 1.0f);
    beat = std::clamp(beat, 0.0f, 1.0f);

    Rgb target = feel.primary;
    double mix = 0.42 * k;
    switch (feel.kind) {
        case FeelKind::Warm:     target = BlendRgb(feel.primary, feel.secondary, 0.20 + 0.40 * pos01); mix = 0.48 * k; break;
        case FeelKind::Cool:     target = BlendRgb(feel.primary, feel.secondary, pos01 * 0.50); mix = 0.48 * k; break;
        case FeelKind::Dark:     target = BlendRgb(feel.primary, feel.secondary, 0.40 * (1.0 - beat * 0.5)); mix = 0.42 * k; break;
        case FeelKind::Bright:   target = BlendRgb(feel.primary, 0xFFF8E0, 0.35 + 0.25 * (1.0 - pos01)); mix = 0.48 * k; break;
        case FeelKind::Dreamy:   target = BlendRgb(feel.primary, feel.secondary, pos01); mix = 0.50 * k; break;
        case FeelKind::Electric: target = BlendRgb(feel.primary, feel.secondary, std::clamp(pos01 * 0.70 + beat * 0.35, 0.0, 1.0)); mix = (0.44 + 0.24 * beat) * k; break;
        default: return waveColor;
    }
    return BlendRgb(waveColor, target, std::clamp(mix, 0.0, 0.78));
}

Rgb FeelPlayingRowBg(Rgb rowBg, const TrackFeel& feel, int strength, bool dark, float pos01, float beat) {
    if (strength <= 0 || !feel.Active() || feel.primary == kNoRgb) return rowBg;
    const float k = StrengthScale(strength) * (0.68f + 0.32f * feel.intensity);
    pos01 = std::clamp(pos01, 0.0f, 1.0f);
    beat = std::clamp(beat, 0.0f, 1.0f);
    const float profile = 0.55f + 0.45f * std::max(1.0f - pos01 * 2.5f, pos01 * 1.25f - 0.25f);
    Rgb light = feel.secondary != kNoRgb ? BlendRgb(feel.primary, feel.secondary, pos01 * 0.65) : feel.primary;
    float amount = (dark ? 0.13f : 0.10f) * k * profile;
    if (feel.kind == FeelKind::Electric) amount *= 1.0f + 0.35f * beat;
    else if (feel.kind == FeelKind::Dark) amount *= 0.85f;
    return BlendRgb(rowBg, light, std::clamp((double)amount, 0.0, dark ? 0.22 : 0.16));
}

Rgb FeelCoverRim(const Palette& p, const TrackFeel& feel, int strength, float breath) {
    const Rgb fallback = BlendRgb(p.bg, p.text, 0.14);
    if (strength <= 0 || !feel.Active() || feel.primary == kNoRgb) return fallback;
    const float k = StrengthScale(strength) * (0.65f + 0.35f * feel.intensity);
    const float pulse = 0.84f + 0.16f * std::clamp(breath, 0.0f, 1.0f);
    Rgb rimColor = feel.primary;
    if (feel.kind == FeelKind::Bright) rimColor = BlendRgb(feel.primary, 0xFFFFFF, p.dark ? 0.32 : 0.14);
    else if (feel.kind == FeelKind::Dark) rimColor = BlendRgb(feel.primary, p.text, p.dark ? 0.18 : 0.10);
    return BlendRgb(fallback, rimColor, std::clamp((p.dark ? 0.44 : 0.38) * k * pulse, 0.0, 0.72));
}

void RenderCoverAura(uint32_t* pixels, int w, int h, int coverX, int coverY, int coverW, int coverH, Rgb bg, bool dark,
                     const TrackFeel& feel, int strength, float phase, float beat, bool bgr) {
    if (!pixels || w <= 0 || h <= 0) return;
    const int bgR = (bg >> 16) & 255, bgG = (bg >> 8) & 255, bgB = bg & 255;
    const uint32_t bgPx = bgr ? ((uint32_t)bgR << 16 | (uint32_t)bgG << 8 | (uint32_t)bgB)
                              : ((uint32_t)bgB << 16 | (uint32_t)bgG << 8 | (uint32_t)bgR | 0xFF000000u);
    for (int i = 0; i < w * h; ++i) pixels[i] = bgPx;
    if (strength <= 0 || !feel.Active() || feel.primary == kNoRgb || coverW <= 0 || coverH <= 0) return;

    const float k = StrengthScale(strength) * (0.60f + 0.40f * feel.intensity);
    beat = std::clamp(beat, 0.0f, 1.0f);
    const float breath = 0.5f + 0.5f * std::sin(phase * 1.05f);

    const float padL = (float)std::max(1, coverX), padT = (float)std::max(1, coverY);
    const float padR = (float)std::max(1, w - (coverX + coverW)), padB = (float)std::max(1, h - (coverY + coverH));
    const float cy = coverY + coverH * 0.5f, halfH = std::max(1.0f, coverH * 0.5f);

    Rgb tone = feel.primary;
    if (feel.kind == FeelKind::Dark) tone = dark ? 0x04040A : 0x56596A;
    else if (feel.kind == FeelKind::Bright && dark) tone = BlendRgb(feel.primary, 0xFFFBF0, 0.22);
    const int tr = (tone >> 16) & 255, tg = (tone >> 8) & 255, tb = tone & 255;
    const float baseGain = (feel.kind == FeelKind::Dark ? (dark ? 0.36f : 0.22f) : (dark ? 0.20f : 0.16f)) * k;

    for (int y = 0; y < h; ++y) {
        float ny = y < coverY ? (coverY - y) / padT : y >= coverY + coverH ? (y - (coverY + coverH - 1)) / padB : 0.0f;
        const float relY = (y - cy) / (halfH + std::max(padT, padB));
        uint32_t* row = pixels + y * w;
        for (int x = 0; x < w; ++x) {
            if (x >= coverX && x < coverX + coverW && y >= coverY && y < coverY + coverH) continue;
            float nx = x < coverX ? (coverX - x) / padL : x >= coverX + coverW ? (x - (coverX + coverW - 1)) / padR : 0.0f;
            const float dist = std::sqrt(nx * nx + ny * ny);
            if (dist >= 1.0f) continue;
            const float inv = 1.0f - dist;
            const float radial = inv * inv * inv;
            float bias = 1.0f;
            if (feel.kind == FeelKind::Warm) bias = 0.85f + 0.25f * std::clamp(relY * 0.5f + 0.5f, 0.0f, 1.0f);
            else if (feel.kind == FeelKind::Bright || feel.kind == FeelKind::Cool)
                bias = 0.85f + 0.25f * std::clamp(0.5f - relY * 0.5f, 0.0f, 1.0f);
            const float pulse = feel.kind == FeelKind::Electric ? (0.85f + 0.25f * beat) : (0.88f + 0.12f * breath);
            const float alpha = std::clamp(radial * baseGain * bias * pulse, 0.0f, 0.45f);
            const int or_ = std::clamp((int)std::lround(bgR + (tr - bgR) * alpha), 0, 255);
            const int og = std::clamp((int)std::lround(bgG + (tg - bgG) * alpha), 0, 255);
            const int ob = std::clamp((int)std::lround(bgB + (tb - bgB) * alpha), 0, 255);
            row[x] = bgr ? ((uint32_t)or_ << 16 | (uint32_t)og << 8 | (uint32_t)ob)
                         : ((uint32_t)ob << 16 | (uint32_t)og << 8 | (uint32_t)or_ | 0xFF000000u);
        }
    }
}

const wchar_t* FeelName(FeelKind kind) {
    switch (kind) {
        case FeelKind::Warm:     return L"Warm";
        case FeelKind::Cool:     return L"Cool";
        case FeelKind::Dark:     return L"Dark";
        case FeelKind::Bright:   return L"Bright";
        case FeelKind::Dreamy:   return L"Dreamy";
        case FeelKind::Electric: return L"Electric";
        default:                 return L"";
    }
}

const wchar_t* FeelGlyph(FeelKind kind) {
    switch (kind) {
        case FeelKind::Warm:     return L"\x25C9";  // ◉
        case FeelKind::Cool:     return L"\x25C7";  // ◇
        case FeelKind::Dark:     return L"\x25D0";  // ◐
        case FeelKind::Bright:   return L"\x2726";  // ✦
        case FeelKind::Dreamy:   return L"\x2727";  // ✧
        case FeelKind::Electric: return L"\x25C8";  // ◈
        default:                 return L"";
    }
}

}  // namespace atmosphere
