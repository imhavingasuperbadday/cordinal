// Hidden W.D. Gaster easter egg ("The Grey Door" / room_mysteryman).
// Portable state, pixel sprites (Grey Door from spr_shortcut_door + Mystery Man), 5x7 font,
// cryptic Wingdings-style glyphs, and real-time synthesized Gaster audio clips.
#include "mystery_door.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace mystery {

namespace {

int s_fun = 1;
bool s_doorVisible = false;
bool s_encountered = false;

constexpr double kPi = 3.14159265358979323846;

// SplitMix32 / MurmurHash3 finalizer: full bit avalanche so sequential or low-entropy seeds spread
// evenly across 1..100 without clustering.
uint32_t Mix32(uint32_t x) {
    x += 0x9E3779B9u;
    x = (x ^ (x >> 16)) * 0x85EBCA6Bu;
    x = (x ^ (x >> 13)) * 0xC2B2AE35u;
    return x ^ (x >> 16);
}

// Lemire's multiply-high range reduction: uniform in [0, range) without modulo bias.
uint32_t UniformRange(uint32_t h, uint32_t range) {
    return (uint32_t)(((uint64_t)h * (uint64_t)range) >> 32);
}

uint32_t NextHash(uint32_t x) { return Mix32(x); }

// Exact 36x49 pixel geometry of spr_shortcut_door_0.png (from DELTARUNE / Undertale's grey door):
//   '.' transparent, '1' outer outline, '2' inner border, '3' frame & knob, '4' door leaf, '5' inset panels.
constexpr const char* kDoorRows[kDoorH] = {
    "..11111111111111111111111111111111..",
    ".1333333333333333333333333333333331.",
    "133333333333333333333333333333333331",
    "133333333333333333333333333333333331",
    "133222222222222222222222222222222331",
    "133244444444444444444444444444442331",
    "133244444444444444444444444444442331",
    "133244444444444444444444444444442331",
    "133244445555555555555555555544442331",
    "133244454444444444444444444454442331",
    "133244454445555444445555444454442331",
    "133244454455555544455555544454442331",
    "133244454455555544455555544454442331",
    "133244454455555544455555544454442331",
    "133244454455555544455555544454442331",
    "133244454455555544455555544454442331",
    "133244454455555544455555544454442331",
    "133244454455555544455555544454442331",
    "133244454455555544455555544454442331",
    "133244454455555544455555544454442331",
    "133244454455555544455555544454442331",
    "133244454455555544455555544454442331",
    "133244454455555544455555544454442331",
    "133244454455555544455555544454442331",
    "133244454455555544455555544454442331",
    "133244454455555544455555552222442331",
    "133244454455555544455555522332242331",
    "133244454455555544455555523333242331",
    "133244454455555544455555523333242331",
    "133244454455555544455555522332242331",
    "133244454455555544455555523223242331",
    "133244454455555544455555523333242331",
    "133244454455555544455555523223242331",
    "133244454455555544455555523333242331",
    "133244454455555544455555522222242331",
    "133244454455555544455555544454442331",
    "133244454455555544455555544454442331",
    "133244454455555544455555544454442331",
    "133244454455555544455555544454442331",
    "133244454455555544455555544454442331",
    "133244454455555544455555544454442331",
    "133244454455555544455555544454442331",
    "133244454455555544455555544454442331",
    "133244454445555444445555444454442331",
    "133244454444444444444444444454442331",
    "133244445555555555555555555544442331",
    "133244444444444444444444444444442331",
    "133211111111111111111111111111112331",
    "111..............................111",
};

// 24x50 Mystery Man sprite:
//   '.' transparent, 'W' stark white skull/hands, 'K' pitch black features/cloak,
//   'G' subtle dark-grey robe edge, 'S' soft silver highlight.
constexpr const char* kManCalm[kManH] = {
    "........WWWWWWWW........",
    "......WWWWWWWWWWWW......",
    ".....WWWWWWWWWWWWWW.....",
    "....WWWWWWWWWKKWWWWW....",
    "....WWWWWWWWKWWKWWWW....",
    "...WWWWWWWWKWWWWWWWWW...",
    "...WWWWWWWKKWWWWWWWWW...",
    "...WWWWWWKKKWWWWWWWWW...",
    "...WWWWWWKKKWWWKKKWWW...",
    "...WWWWWWKKKWWKKKKWWW...",
    "...WWWWWWWKKWWKKKKWWW...",
    "...WWWWWWWWWWWWKKWWWW...",
    "....WWWWWWWWWWWWKWWWW...",
    "....WWWKWWWWWWWWKWWWW...",
    "....WWWWKKKKKKKKKWWWW...",
    ".....WWWWKKKKKKKWWWK....",
    "......WWWWWWWWWWWW......",
    ".......WWWWWWWWWW.......",
    "........KKKKKKKK........",
    "......GKKKKKKKKKKG......",
    ".....GKKKKKKKKKKKKG.....",
    "....GKKKKKKKKKKKKKKG....",
    "...GKKKKKKKKKKKKKKKKG...",
    "...GKKKKGKKKKKKGKKKKG...",
    "..GKKKKKGKKKKKKGKKKKKG..",
    "..GWWKKKGKKKKKKGKKKWWG..",
    ".GWWKWKKGKKKKKKGKKWKWWG.",
    ".GWWWWKKGKKKKKKGKKWWWWG.",
    "..GWWWKKGKKKKKKGKKWWWG..",
    "..GKKKKKGKKKKKKGKKKKKG..",
    "..GKKKKKGKKKKKKGKKKKKG..",
    "..GKKKKKGKKKKKKGKKKKKG..",
    "..GKKKKKGKKKKKKGKKKKKG..",
    "..GKKKKKKGKKKKGKKKKKKG..",
    "..GKKKKKKGKKKKGKKKKKKG..",
    "..GKKKKKKGKKKKGKKKKKKG..",
    "..GKKKKKKGKKKKGKKKKKKG..",
    "..GKKKKKKGKKKKGKKKKKKG..",
    ".GKKKKKKKGKKKKGKKKKKKKG.",
    ".GKKKKKKKGKKKKGKKKKKKKG.",
    ".GKKKKKKKGKKKKGKKKKKKKG.",
    ".GKKKKKKKGKKKKGKKKKKKKG.",
    ".GKKKKKKKKGKKGKKKKKKKKG.",
    ".GKKKKKKKKGKKGKKKKKKKKG.",
    ".GKKKKKKKKGKKGKKKKKKKKG.",
    "..GKKKKKKKKKKKKKKKKKKG..",
    "..GKKKKKKKKKKKKKKKKKKG..",
    "...GKKKKKKK..KKKKKKKG...",
    "....GKKKKK....KKKKKG....",
    ".....GGGG......GGGG.....",
};

// Frame 1: iconic startled wide-eyed shock expression right before vanishing.
constexpr const char* kManStartledHead[18] = {
    "........WWWWWWWW........",
    "......WWWWWWWWWWWW......",
    ".....WWWWWWWWWWWWWW.....",
    "....WWWWWWWWWKKWWWWW....",
    "....WWWWWWWWKWWKWWWW....",
    "...WWWWWWWWKWWWWWWWWW...",
    "...WWWWWKKKKWKKKKWWWW...",
    "...WWWWKWWWWKWWWWKWWW...",
    "...WWWWKWKKWKWKKWKWWW...",
    "...WWWWKWWWWKWWWWKWWW...",
    "...WWWWWKKKKWKKKKWWWW...",
    "...WWWWWWWWWWWWKWWWWW...",
    "....WWWWWWWWWWWWKWWWW...",
    "....WWWWWWKKKKWWWWWWW...",
    "....WWWWWKKKKKKWWWWWW...",
    ".....WWWWKKKKKKWWWK.....",
    "......WWWWWWWWWWWW......",
    ".......WWWWWWWWWW.......",
};

// Minimal 5x7 uppercase bitmap font (row-major 5-bit rows, bit 4 = leftmost pixel).
struct FontGlyph {
    char ch;
    uint8_t rows[7];
};

constexpr FontGlyph kFont[] = {
    {'A', {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}},
    {'B', {0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E}},
    {'C', {0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E}},
    {'D', {0x1C, 0x12, 0x11, 0x11, 0x11, 0x12, 0x1C}},
    {'E', {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F}},
    {'F', {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10}},
    {'G', {0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F}},
    {'H', {0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}},
    {'I', {0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E}},
    {'J', {0x07, 0x02, 0x02, 0x02, 0x12, 0x12, 0x0C}},
    {'K', {0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11}},
    {'L', {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F}},
    {'M', {0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11}},
    {'N', {0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11}},
    {'O', {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}},
    {'P', {0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10}},
    {'Q', {0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D}},
    {'R', {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11}},
    {'S', {0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E}},
    {'T', {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04}},
    {'U', {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}},
    {'V', {0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04}},
    {'W', {0x11, 0x11, 0x11, 0x15, 0x15, 0x1B, 0x11}},
    {'X', {0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11}},
    {'Y', {0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04}},
    {'Z', {0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F}},
    {'0', {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E}},
    {'1', {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E}},
    {'2', {0x0E, 0x11, 0x01, 0x06, 0x08, 0x10, 0x1F}},
    {'3', {0x1E, 0x01, 0x01, 0x0E, 0x01, 0x01, 0x1E}},
    {'4', {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02}},
    {'5', {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E}},
    {'6', {0x0E, 0x10, 0x1E, 0x11, 0x11, 0x11, 0x0E}},
    {'7', {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08}},
    {'8', {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E}},
    {'9', {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C}},
    {'.', {0x00, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x0C}},
    {',', {0x00, 0x00, 0x00, 0x00, 0x04, 0x04, 0x08}},
    {'?', {0x0E, 0x11, 0x01, 0x06, 0x04, 0x00, 0x04}},
    {'!', {0x04, 0x04, 0x04, 0x04, 0x04, 0x00, 0x04}},
    {'*', {0x00, 0x15, 0x0E, 0x1F, 0x0E, 0x15, 0x00}},
    {'-', {0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00}},
    {':', {0x00, 0x04, 0x04, 0x00, 0x04, 0x04, 0x00}},
    {'\'', {0x04, 0x04, 0x08, 0x00, 0x00, 0x00, 0x00}},
    {'"', {0x0A, 0x0A, 0x00, 0x00, 0x00, 0x00, 0x00}},
    {'(', {0x02, 0x04, 0x08, 0x08, 0x08, 0x04, 0x02}},
    {')', {0x08, 0x04, 0x02, 0x02, 0x02, 0x04, 0x08}},
    {'/', {0x01, 0x02, 0x02, 0x04, 0x08, 0x08, 0x10}},
};

// Eight 5x7 Wingdings-style cryptic symbols: hand, eye, skull, star, hourglass, diamond, crescent, cross.
constexpr uint8_t kCryptic[8][7] = {
    {0x04, 0x15, 0x15, 0x1F, 0x1B, 0x1F, 0x0E},  // pierced hand
    {0x00, 0x0E, 0x11, 0x15, 0x11, 0x0E, 0x00},  // eye
    {0x0E, 0x1F, 0x15, 0x1F, 0x0E, 0x0A, 0x0E},  // skull
    {0x04, 0x04, 0x1F, 0x0E, 0x1F, 0x04, 0x04},  // star
    {0x1F, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x1F},  // hourglass
    {0x04, 0x0A, 0x11, 0x15, 0x11, 0x0A, 0x04},  // diamond eye
    {0x06, 0x0C, 0x18, 0x18, 0x18, 0x0C, 0x06},  // crescent
    {0x04, 0x1F, 0x04, 0x04, 0x0E, 0x04, 0x04},  // cross
};

}  // namespace

void LoadFun(int savedFun, uint32_t seed) {
    s_doorVisible = false;
    s_encountered = false;
    if (savedFun == kTargetFun) {
        s_fun = kTargetFun;
        return;
    }
    uint32_t h = Mix32((seed ? seed : 0x6617u) ^ (uint32_t)savedFun * 0x27D4EB2Du);
    int rolled = (int)UniformRange(h, 100u) + 1;
    // Avoid rolling the exact same non-66 Fun value back-to-back across launches.
    if (savedFun >= 1 && savedFun <= 100 && rolled == savedFun) {
        rolled = (int)UniformRange(Mix32(h ^ 0xA511E9B3u), 99u) + 1;
        if (rolled >= savedFun) ++rolled;
    }
    s_fun = rolled;
}

void RerollFun(uint32_t seed) { LoadFun(s_fun == kTargetFun ? 0 : s_fun, seed); }

int FunValue() { return s_fun; }
int FunToSave() { return s_fun; }

void SetFunForTest(int fun) {
    s_fun = std::clamp(fun, 1, 100);
    if (s_fun != kTargetFun) s_doorVisible = false;
}

uint32_t FunMix(uint32_t salt) {
    uint32_t h = Mix32((uint32_t)s_fun * 0x9E3779B1u ^ 0x517CC1B7u);
    return Mix32(h ^ (salt * 0x85EBCA77u + 0xC2B2AE3Du));
}

float FunUnit(uint32_t salt) {
    return (float)(FunMix(salt) >> 8) * (1.0f / 16777216.0f);
}

float FunDifficulty(uint32_t matchSalt) {
    // Fun == 66 gets an uncanny, razor-sharp ace band (0.90..1.00).
    if (s_fun == kTargetFun) return 0.90f + 0.10f * FunUnit(0x66170000u ^ matchSalt);
    // Anchor 70% to a scrambled + continuous blend of FunValue() so every Fun value has a distinct
    // feel (not just a trivial linear ramp), plus 30% fresh match-to-match variation from FunMix.
    const float scrambled = FunUnit(0x46554E31u);
    const float continuous = (float)(s_fun - 1) / 99.0f;
    const float anchor = 0.65f * scrambled + 0.35f * continuous;
    const float jitter = FunUnit(0x504F4E47u ^ matchSalt);
    return std::clamp(0.70f * anchor + 0.30f * jitter, 0.0f, 1.0f);
}

bool DoorVisible() { return s_doorVisible; }
void HideDoor() { s_doorVisible = false; }

bool OnHallwayStep(uint32_t roll) {
    const bool before = s_doorVisible;
    if (s_fun != kTargetFun) {
        s_doorVisible = false;
    } else {
        // Undertale's fake hallway door roll: 1 in 10 when fun == 66.
        s_doorVisible = (roll % 10u) == 0;
    }
    return s_doorVisible != before;
}

bool OnSearchWhisper(std::string_view loweredUtf8) {
    if (s_fun != kTargetFun) return false;
    if (loweredUtf8 != "entry 17" && loweredUtf8 != "w.d. gaster" && loweredUtf8 != "wd gaster") return false;
    const bool changed = !s_doorVisible;
    s_doorVisible = true;
    return changed;
}

bool OnSearchWhisper(std::u16string_view loweredUtf16) {
    if (s_fun != kTargetFun || loweredUtf16.size() > 16) return false;
    char buf[20]{};
    for (size_t i = 0; i < loweredUtf16.size(); ++i) {
        if (loweredUtf16[i] > 127) return false;
        buf[i] = (char)loweredUtf16[i];
    }
    return OnSearchWhisper(std::string_view(buf, loweredUtf16.size()));
}

void ConsumeEncounter(uint32_t seed) {
    s_doorVisible = false;
    s_encountered = true;
    int next = (int)UniformRange(Mix32(seed ? seed : 0x1766u), 99u) + 1;
    if (next >= kTargetFun) ++next;  // guarantee consumed fun leaves 66
    s_fun = next;
}

bool Encountered() { return s_encountered; }

uint32_t DoorPixel(int x, int y, bool open) {
    if (x < 0 || x >= kDoorW || y < 0 || y >= kDoorH) return 0xFFFFFFFF;
    if (open && x >= 4 && x <= 31 && y >= 5 && y <= 46) return 0xFFFFFF;
    const char c = kDoorRows[y][x];
    switch (c) {
        case '1': return 0x18181C;
        case '2': return 0x26262C;
        case '3': return open ? 0xC8C8D0 : 0xA8A8B2;
        case '4': return 0x72727C;
        case '5': return 0x565660;
        default: return 0xFFFFFFFF;
    }
}

uint32_t ManPixel(int x, int y, bool startled) {
    if (x < 0 || x >= kManW || y < 0 || y >= kManH) return 0xFFFFFFFF;
    const char c = (startled && y < 18) ? kManStartledHead[y][x] : kManCalm[y][x];
    switch (c) {
        case 'W': return 0xFFFFFF;
        case 'K': return 0x000000;
        case 'G': return 0x2E2E36;
        default: return 0xFFFFFFFF;
    }
}

bool GlyphPixel(char ch, int x, int y) {
    if (x < 0 || x >= 5 || y < 0 || y >= 7) return false;
    if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 'a' + 'A');
    for (const auto& g : kFont)
        if (g.ch == ch) return ((g.rows[y] >> (4 - x)) & 1) != 0;
    return false;
}

bool CrypticPixel(int symbol, int x, int y) {
    if (x < 0 || x >= 5 || y < 0 || y >= 7) return false;
    return ((kCryptic[(unsigned)symbol & 7u][y] >> (4 - x)) & 1) != 0;
}

// Subterranean Shelter / dark hallway void drone (~12 s): deep detuned sub-harmonics and slow
// muffled resonance that hangs in the darkness while the Grey Door stands alone.
std::vector<float> RenderHallwayDroneClip(unsigned rate) {
    constexpr double kDur = 12.0;
    const size_t frames = (size_t)(rate * kDur);
    std::vector<float> out(frames * 2, 0.0f);
    for (size_t i = 0; i < frames; ++i) {
        const double t = (double)i / rate;
        const double env = std::min(1.0, t / 0.8) * std::min(1.0, (kDur - t) / 0.8);
        const double sway = 0.5 + 0.5 * std::sin(2 * kPi * 0.17 * t);
        // Deep subterranean hum (C2 / F#2 tritone undertone, like DELTARUNE's shelter drone)
        const double sub = std::sin(2 * kPi * 65.41 * t) * 0.34 + std::sin(2 * kPi * 65.85 * t) * 0.24;
        const double tritone = std::sin(2 * kPi * 92.50 * t + 0.4 * std::sin(2 * kPi * 0.31 * t)) * (0.12 + 0.10 * sway);
        const double ghost = std::sin(2 * kPi * 196.00 * t) * 0.06 * (0.3 + 0.7 * std::sin(2 * kPi * 0.11 * t));
        const float l = (float)std::clamp((sub + tritone + ghost) * env * 0.48, -0.8, 0.8);
        const float r = (float)std::clamp((sub + tritone * 0.94 - ghost) * env * 0.48, -0.8, 0.8);
        out[i * 2] = l;
        out[i * 2 + 1] = r;
    }
    return out;
}

// Hollow door click + stark rising white-void shimmer (~0.55 s).
std::vector<float> RenderDoorOpenClip(unsigned rate) {
    const size_t frames = (size_t)(rate * 0.55);
    std::vector<float> out(frames * 2, 0.0f);
    for (size_t i = 0; i < frames; ++i) {
        const double t = (double)i / rate;
        // Soft low click at t = 0
        double click = std::exp(-t * 45.0) * std::sin(2 * kPi * 110.0 * t) * 0.45;
        // Ethereal hollow chord rising into white void
        double env = std::min(1.0, t / 0.08) * std::exp(-std::max(0.0, t - 0.12) * 5.5);
        double f1 = 261.63 + 12.0 * t;
        double f2 = 392.00 + 18.0 * t;
        double shimmer = (std::sin(2 * kPi * f1 * t) * 0.35 + std::sin(2 * kPi * f2 * t) * 0.25 +
                          std::sin(2 * kPi * (f2 * 2.003) * t) * 0.12) * env;
        float l = (float)std::clamp(click + shimmer, -0.9, 0.9);
        float r = (float)std::clamp(click + shimmer * 0.96, -0.9, 0.9);
        out[i * 2] = l;
        out[i * 2 + 1] = r;
    }
    return out;
}

// Ghostly multi-voice synthesized Gaster's Theme / ANOTHER HIM arrangement (~18.4 s):
// iconic 4-note arpeggio (C-D-G-D / B-C-G-C, then an octave shimmer on the second half) over a
// dark breathing organ/choir pad and stereo cathedral echo.
std::vector<float> RenderGasterThemeClip(unsigned rate) {
    constexpr double kNotes[] = {
        261.63, 293.66, 392.00, 293.66, 261.63, 293.66, 392.00, 293.66,
        246.94, 261.63, 392.00, 261.63, 246.94, 261.63, 392.00, 261.63,
    };
    constexpr double kPadBass[] = {130.81, 130.81, 123.47, 123.47};  // C3, B2
    constexpr double kStepSec = 0.285;
    constexpr int kTotalSteps = 64;  // ~18.24 s
    const size_t frames = (size_t)(rate * kStepSec * kTotalSteps);
    std::vector<float> mono(frames, 0.0f);
    double phaseLead = 0, phaseBell = 0, phasePad = 0, phasePad5 = 0;
    for (size_t i = 0; i < frames; ++i) {
        const double t = (double)i / rate;
        const int step = std::min(kTotalSteps - 1, (int)(t / kStepSec));
        const double local = t - step * kStepSec;
        const bool highHalf = step >= 32;
        const double freq = kNotes[step % 16];
        const double padFreq = kPadBass[(step / 4) % 4];
        const double detune = 1.0 + 0.0022 * std::sin(2 * kPi * 0.21 * t);
        phaseLead += freq * detune / rate;
        phaseBell += (freq * (highHalf ? 2.002 : 1.001)) / rate;
        phasePad += padFreq / rate;
        phasePad5 += (padFreq * 1.498) / rate;
        // Lead: hollow music-box triangle + faint retro square edge
        const double tri = 4.0 * std::fabs(phaseLead - std::floor(phaseLead + 0.5)) - 1.0;
        const double sq = std::sin(2 * kPi * phaseLead) >= 0 ? 1.0 : -1.0;
        const double bell = std::sin(2 * kPi * phaseBell) * (highHalf ? 0.24 : 0.10);
        const double env = std::min(1.0, local / 0.014) * std::exp(-local * 5.0);
        // Dark choir/organ pad breathing underneath (ANOTHER HIM vibe)
        const double padSwell = 0.65 + 0.35 * std::sin(2 * kPi * 0.14 * t);
        const double pad = (std::sin(2 * kPi * phasePad) * 0.28 + std::sin(2 * kPi * phasePad5) * 0.16) * padSwell;
        const double loopEnv = std::min(1.0, t / 0.6) * std::min(1.0, (frames - 1 - i) / (double)(rate * 0.6));
        mono[i] = (float)(((tri * 0.52 + sq * 0.12 + bell) * env + pad) * loopEnv * 0.40);
    }
    // Wide dark stereo echo so the notes hang in the void.
    const size_t delayL = (size_t)(rate * 0.21), delayR = (size_t)(rate * 0.31);
    std::vector<float> stereo(frames * 2, 0.0f);
    for (size_t i = 0; i < frames; ++i) {
        float l = mono[i] + (i >= delayL ? stereo[(i - delayL) * 2 + 1] * 0.38f : 0.0f);
        float r = mono[i] + (i >= delayR ? stereo[(i - delayR) * 2] * 0.38f : 0.0f);
        stereo[i * 2] = std::clamp(l, -0.85f, 0.85f);
        stereo[i * 2 + 1] = std::clamp(r, -0.85f, 0.85f);
    }
    return stereo;
}

// Entry 17 Gaster voice blip: low warbling FM/chordal pulse (~70 ms).
std::vector<float> RenderGasterBlipClip(unsigned rate, uint32_t seed) {
    const size_t frames = (size_t)(rate * 0.070);
    std::vector<float> out(frames * 2, 0.0f);
    const uint32_t h = NextHash(seed ? seed : 66u);
    const double baseFreq = 115.0 + (h % 95u);
    const double modFreq = 19.0 + ((h >> 8) % 27u);
    for (size_t i = 0; i < frames; ++i) {
        const double t = (double)i / rate;
        const double env = std::min(1.0, t / 0.004) * std::exp(-t * 28.0);
        const double fm = std::sin(2 * kPi * modFreq * t) * 2.4;
        const double w = std::sin(2 * kPi * baseFreq * t + fm) * 0.55 +
                         std::sin(2 * kPi * (baseFreq * 1.498) * t - fm * 0.5) * 0.35;
        // Quantize slightly for that unmistakable Entry 17 robotic speech crunch.
        const float s = (float)(std::round(w * env * 6.0) / 6.0 * 0.45);
        out[i * 2] = s;
        out[i * 2 + 1] = s;
    }
    return out;
}

// Iconic snd_mysterygo vanish warble (~0.85 s): fast dual-tone shimmering sweep fading into silence.
std::vector<float> RenderVanishClip(unsigned rate) {
    const size_t frames = (size_t)(rate * 0.85);
    std::vector<float> out(frames * 2, 0.0f);
    double p1 = 0, p2 = 0;
    for (size_t i = 0; i < frames; ++i) {
        const double t = (double)i / rate;
        const double u = t / 0.85;
        // Rapid alternating harmonic sweep with vibrato, dropping off smoothly
        const double vib = std::sin(2 * kPi * 26.0 * t);
        const double f1 = 520.0 + 680.0 * std::sin(kPi * u) + 90.0 * vib;
        const double f2 = 260.0 + 340.0 * (1.0 - u) - 45.0 * vib;
        p1 += f1 / rate;
        p2 += f2 / rate;
        const double env = std::min(1.0, t / 0.015) * std::pow(1.0 - u, 1.35);
        const double s1 = (std::sin(2 * kPi * p1) >= 0 ? 0.5 : -0.5) + std::sin(2 * kPi * p1) * 0.5;
        const double s2 = std::sin(2 * kPi * p2);
        const float l = (float)std::clamp((s1 * 0.42 + s2 * 0.32) * env * 0.52, -0.9, 0.9);
        const float r = (float)std::clamp((s1 * 0.38 + s2 * 0.36) * env * 0.52, -0.9, 0.9);
        out[i * 2] = l;
        out[i * 2 + 1] = r;
    }
    return out;
}

}  // namespace mystery
