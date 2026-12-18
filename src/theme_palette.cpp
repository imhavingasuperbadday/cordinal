// The built-in palettes, their contrast, and Windows' light/dark preference. Palettes are positional aggregates:
// the field order must match Palette in theme_palette.h.
#include "theme_palette.h"

#include "resource.h"

#include <algorithm>
#include <cmath>
#include <cwchar>
#include <iterator>

// Field order (must match Palette): dark, bg, surface, surface2, border, text, sub, faint, accent,
// accent2, hover, select, selectText, playing, error, amber, ok.
// Cordinal's own look: neutrals with a faint warm plum cast, and the cardinal's red as the one
// accent (what's playing, what has played, what's special). Selection is a quiet rose, so the red
// stays reserved for playback.
const Palette& LightPalette() {
    static const Palette p{false,    0xFDFCFD, 0xF3F1F4, 0xFFFFFF, 0xDDD8DF, 0x1D1A20, 0x5E5764, 0x9C95A1,
                           0xC8303A, 0xE0525B, 0xEFEBF1, 0xF6DFE3, 0x1D1A20, 0xC02A34, 0xD93A3A, 0xB07C00, 0x2E7D32};
    return p;
}

// Same field order and intent as the light palette: a warm near-black list, the chrome a step
// lighter, a wine-tinted selection and a lighter cardinal for text on the dark ground.
const Palette& DarkPalette() {
    static const Palette p{true,     0x17151A, 0x1F1C22, 0x29252D, 0x38333D, 0xECE7EE, 0xA69FAB, 0x6F6875,
                           0xE5484D, 0xFF6B70, 0x27232B, 0x3A2832, 0xFFFFFF, 0xFF7A7F, 0xFF6B6B, 0xE6C34C, 0x4CC27A};
    return p;
}

// foobar2000's own dark look: #202020 chrome, black panels, #00DD00 text, Windows-blue sliders.
const Palette& FoobarPalette() {
    static const Palette p{true,     0x000000, 0x202020, 0x000000, 0x383838, 0x00DD00, 0x009E00, 0x005800,
                           0x007AD9, 0x00DD00, 0x171717, 0x003200, 0x00FF00, 0x00DD00, 0xFF4040, 0xDDDD00, 0x00FF00};
    return p;
}

// DELTARUNE's Dark World menus: white text on black, the selected option in yellow, the SOUL's red
// for what's playing, a dark purple Dark World chrome, TP orange for warnings and Kris' cyan, and the
// green of a won battle.
const Palette& DeltarunePalette() {
    static const Palette p{true,     0x000000, 0x0D0716, 0x170D26, 0x4B3A66, 0xFFFFFF, 0xC0C0C0, 0x808080,
                           0xFFFF00, 0x00FFFF, 0x1B1030, 0x2A1846, 0xFFFF00, 0xFF2020, 0xFF4040, 0xFFA040, 0x00FF00};
    return p;
}

// A printed page: cream paper, brown-black ink, ink blue for the accent and a highlighter-yellow
// selection, set in Georgia so the list reads like a liner-notes booklet.
const Palette& PaperPalette() {
    static const Palette p{false,    0xF6F0E1, 0xECE3CD, 0xFBF8F0, 0xD5C8AC, 0x2A2318, 0x66573F, 0xA29478,
                           0x2C5A87, 0x3F74A8, 0xEEE6D2, 0xF0DFA0, 0x2A2318, 0x2C5A87, 0xB0281E, 0x8F5F00, 0x2E6B34};
    return p;
}

// Late-night blues: a deep navy list, slate chrome and one ice-blue accent, in Bahnschrift's
// narrow, even letters. Cool where Dark is warm.
const Palette& MidnightPalette() {
    static const Palette p{true,     0x0E1522, 0x141D2E, 0x1A263B, 0x283750, 0xDBE5F4, 0x8FA2BF, 0x56677F,
                           0x58C4F5, 0x8AD8FA, 0x16213A, 0x1E3454, 0xFFFFFF, 0x7FD3FA, 0xFF6B7A, 0xF2C14E, 0x5ED6A2};
    return p;
}

// An amber phosphor terminal: one hue in three brightnesses on near-black, Consolas, a prompt for
// the playing row and for messages. Only errors and success leave the amber.
const Palette& TerminalPalette() {
    static const Palette p{true,     0x0B0802, 0x151005, 0x0B0802, 0x3A2A0A, 0xFFB000, 0xC28600, 0x6E4C00,
                           0xFFCC4D, 0xFFDB80, 0x1C1506, 0x3D2C00, 0xFFE08A, 0xFFE08A, 0xFF5A3C, 0xFFE08A, 0x9BD14B};
    return p;
}

// Apollo 37zz on Windows 2000: the classic 3D face (#D4D0C8) with its white highlight and gray
// shadow, a white playlist in black, the navy of a classic caption for the selection, and the
// Windows 2000 desktop's blue for what's playing outside the playlist (which marks it in bold).
const Palette& ApolloPalette() {
    static const Palette p{false,    0xFFFFFF, 0xD4D0C8, 0xFFFFFF, 0x808080, 0x000000, 0x404040, 0x808080,
                           0x0A246A, 0xA6CAF0, 0xEAE8E3, 0x0A246A, 0xFFFFFF, 0x4F7FC9, 0xC00000, 0x806000, 0x008000};
    return p;
}

// Spotify-inspired dark shell: pure black outer chrome (#000000), charcoal cards (#121212),
// raised dark pills (#1E1E1E), crisp white/neutral-gray text, and the signature green (#1DB954)
// reserved for primary actions, active playback, and saved checkmarks.
const Palette& SpotifyPalette() {
    static const Palette p{true,     0x121212, 0x000000, 0x1E1E1E, 0x2A2A2A, 0xFFFFFF, 0xB3B3B3, 0x727272,
                           0x1DB954, 0x1ED760, 0x242424, 0x282828, 0xFFFFFF, 0x1DB954, 0xF15E6C, 0xF5B749, 0x1DB954};
    return p;
}

namespace {
std::vector<Theme>& PackThemes() {
    static std::vector<Theme> themes;
    return themes;
}
}  // namespace

void SetPackThemes(std::vector<Theme> themes) { PackThemes() = std::move(themes); }
int ThemeTotal() { return (int)ThemeMode::Count + (int)PackThemes().size(); }

// Indexed by ThemeMode.
const Theme& ThemeInfo(ThemeMode mode) {
    static const Theme themes[] = {
        {L"&Follow Windows", nullptr},
        {L"&Light", &LightPalette()},
        {L"&Dark", &DarkPalette()},
        // The game's dialogue font (8bitoperator JVE, fnt_main) is 16 pixels to the em; the SOUL
        // marks what's playing, and messages read like the game's text boxes.
        {L"D&ELTARUNE", &DeltarunePalette(), L"DELTARUNE Pixel", IDR_FONT_DELTARUNE, 16, L"\x2665", L"* ", true},
        {L"f&oobar2000", &FoobarPalette()},
        {L"&Paper", &PaperPalette(), L"Georgia", 0, 0, L"\x00BB"},
        {L"&Midnight", &MidnightPalette(), L"Bahnschrift"},
        {L"&Terminal", &TerminalPalette(), L"Consolas", 0, 13, L">", L"> "},
        // Apollo's playlist and status bar are Tahoma 8 pt (11 px); its window is app_apollo.cpp.
        {L"&Apollo", &ApolloPalette(), L"Tahoma", 0, 11},
        // Spotify-style stream-and-download shell: left rail, Home shelves, in-place pages (app_spotify.cpp).
        {L"&Spotify", &SpotifyPalette()},
    };
    static_assert(std::size(themes) == (size_t)ThemeMode::Count);
    int i = (int)mode;
    if (i >= (int)ThemeMode::Count && i < ThemeTotal()) return PackThemes()[i - (int)ThemeMode::Count];
    return themes[i >= 0 && i < (int)ThemeMode::Count ? i : (int)ThemeMode::Light];
}

namespace {
Rgb BlendRgb(Rgb a, Rgb b, double t) {
    auto ch = [t](int x, int y) { return std::clamp((int)std::lround(x + (y - x) * t), 0, 255); };
    return (Rgb)(ch((a >> 16) & 0xFF, (b >> 16) & 0xFF) << 16 |
                 ch((a >> 8) & 0xFF, (b >> 8) & 0xFF) << 8 |
                 ch(a & 0xFF, b & 0xFF));
}
}  // namespace

ThemeCustomColors& CustomThemeColors(bool dark) {
    static ThemeCustomColors light, darkC;
    return dark ? darkC : light;
}

bool HasCustomThemeColors(bool dark) { return CustomThemeColors(dark) != ThemeCustomColors{}; }

void ResetCustomThemeColors(bool dark) { CustomThemeColors(dark) = ThemeCustomColors{}; }

const Palette& CustomPalette(bool dark) {
    if (!HasCustomThemeColors(dark)) return dark ? DarkPalette() : LightPalette();
    static Palette s_light, s_dark;
    Palette& out = dark ? s_dark : s_light;
    out = dark ? DarkPalette() : LightPalette();
    const ThemeCustomColors& c = CustomThemeColors(dark);
    if (c.bg != kNoRgb) out.bg = c.bg;
    if (c.surface != kNoRgb) out.surface = c.surface;
    if (c.surface2 != kNoRgb) out.surface2 = c.surface2;
    if (c.border != kNoRgb) out.border = c.border;
    if (c.text != kNoRgb) out.text = c.text;
    if (c.sub != kNoRgb) out.sub = c.sub;
    if (c.accent != kNoRgb) {
        out.accent = c.accent;
        out.accent2 = BlendRgb(c.accent, dark ? 0xFFFFFF : 0x000000, dark ? 0.25 : 0.18);
        if (c.playing == kNoRgb) out.playing = c.accent;
        if (c.select == kNoRgb) out.select = BlendRgb(out.bg, c.accent, dark ? 0.28 : 0.16);
    }
    if (c.select != kNoRgb) out.select = c.select;
    if (c.playing != kNoRgb) out.playing = c.playing;
    if (c.bg != kNoRgb || c.surface != kNoRgb) out.hover = BlendRgb(out.surface, out.text, dark ? 0.06 : 0.04);
    if (c.text != kNoRgb || c.bg != kNoRgb) out.faint = BlendRgb(out.bg, out.text, 0.42);
    out.selectText = Contrast(out.select, out.text) >= 4.5 ? out.text : TextOn(out.select);
    return out;
}

const Palette& ThemePalette(ThemeMode mode) {
    const Theme& t = ThemeInfo(mode);
    if (mode == ThemeMode::Light) return CustomPalette(false);
    if (mode == ThemeMode::Dark) return CustomPalette(true);
    if (t.palette) return *t.palette;
    return CustomPalette(SystemUsesDarkTheme());
}

namespace {
double Luminance(Rgb c) {
    auto channel = [](Rgb v) {
        double u = v / 255.0;
        return u <= 0.04045 ? u / 12.92 : std::pow((u + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * channel(c >> 16 & 0xFF) + 0.7152 * channel(c >> 8 & 0xFF) + 0.0722 * channel(c & 0xFF);
}
}  // namespace

double Contrast(Rgb a, Rgb b) {
    double x = Luminance(a), y = Luminance(b);
    return (std::max(x, y) + 0.05) / (std::min(x, y) + 0.05);
}

Rgb TextOn(Rgb fill) { return Contrast(fill, 0xFFFFFF) >= Contrast(fill, 0x000000) ? 0xFFFFFF : 0x000000; }

Rgb PausedWaveColor(const Palette& p, Rgb playing) {
    auto apart = [playing](Rgb c) {
        int dr = (int)((playing >> 16) & 255) - (int)((c >> 16) & 255);
        int dg = (int)((playing >> 8) & 255) - (int)((c >> 8) & 255);
        int db = (int)(playing & 255) - (int)(c & 255);
        // 70 of 441: the light theme's red accent sits 99 from its dark amber and must keep that amber.
        return dr * dr + dg * dg + db * db >= 70 * 70;
    };
    if (apart(p.amber)) return p.amber;
    if (apart(p.text)) return p.text;
    // Both neighbours are taken (an amber waveform on an amber-ish theme): dim it halfway into the background.
    auto half = [](int a, int b) { return (a + b) / 2; };
    return half((playing >> 16) & 255, (p.bg >> 16) & 255) << 16 | half((playing >> 8) & 255, (p.bg >> 8) & 255) << 8 |
           half(playing & 255, p.bg & 255);
}

Rgb HsvColor(double h, double s, double v) {
    h = std::fmod(std::fmod(h, 360) + 360, 360);
    double c = v * s, x = c * (1 - std::fabs(std::fmod(h / 60, 2) - 1)), m = v - c;
    double red = 0, green = 0, blue = 0;
    if (h < 60) red = c, green = x;
    else if (h < 120) red = x, green = c;
    else if (h < 180) green = c, blue = x;
    else if (h < 240) green = x, blue = c;
    else if (h < 300) red = x, blue = c;
    else red = c, blue = x;
    auto byte = [&](double u) { return (Rgb)std::lround((u + m) * 255); };
    return byte(red) << 16 | byte(green) << 8 | byte(blue);
}

namespace {
// `t` of the way from `a` to `b`, channel by channel.
Rgb Blend(Rgb a, Rgb b, double t) {
    Rgb out = 0;
    for (int shift : {16, 8, 0}) {
        double x = a >> shift & 0xFF, y = b >> shift & 0xFF;
        out |= (Rgb)std::lround(x + (y - x) * t) << shift;
    }
    return out;
}

// Light and Dark, or a palette AlbumPalette turned from one of them.
bool Tinted(const Palette& p) {
    const Palette& root = p.from ? *p.from : p;
    return &root == &LightPalette() || &root == &DarkPalette();
}

constexpr double kStrengthFactor[kAlbumStrengths] = {0.5, 1, 1.5, 2};
double StrengthFactor() { return kStrengthFactor[std::clamp(AlbumColourConfig().strength, 0, kAlbumStrengths - 1)]; }

// `base` washed `t` of the way toward `colour`, less when that much would cost body text, secondary
// text, the accent or the playing colour their contrast on it; `base` itself when no wash keeps them.
Rgb LegibleWash(const Palette& p, Rgb base, Rgb colour, double t) {
    for (; t > 0.004; t *= 0.8) {
        Rgb s = Blend(base, colour, std::min(t, 0.9));
        if (Contrast(p.text, s) >= 7 && Contrast(p.sub, s) >= 4.5 && Contrast(p.accent, s) >= 3 &&
            Contrast(p.playing, s) >= 3)
            return s;
    }
    return base;
}

// `c` stepped toward white on a dark palette (black on a light one) until it reaches `need`:1 on both
// grounds; marks and the playing colour must stand out on the list and on the selection.
Rgb Readable(Rgb c, Rgb ground, Rgb selection, double need, bool dark) {
    for (int i = 0; i < 24 && (Contrast(c, ground) < need || Contrast(c, selection) < 3); ++i)
        c = Blend(c, dark ? 0xFFFFFF : 0x000000, 0.1);
    return c;
}
}  // namespace

AlbumColourSettings& AlbumColourConfig() {
    static AlbumColourSettings settings;
    return settings;
}

bool AlbumPalette(const Palette& base, double hue, Palette& out) {
    if (hue < 0 || base.from || !Tinted(base)) return false;
    const bool dark = base.dark;
    if (IsAchromaticCover(hue)) {
        const bool white = IsWhiteCover(hue);
        for (double k = StrengthFactor(); k > 0.1; k *= 0.75) {
            Palette p = base;
            p.from = &base;
            if (dark && !white) {
                // Obsidian noir: sink surfaces into true pitch black with stealth achromatic accents.
                const double tBg = std::min(1.0, 0.85 * k), tSurf = std::min(1.0, 0.78 * k);
                const double tInk = std::min(1.0, 0.8 * k);
                p.bg = Blend(base.bg, 0x000000, tBg);
                p.surface = Blend(base.surface, 0x060608, tSurf);
                p.surface2 = Blend(base.surface2, 0x111114, tSurf);
                p.border = Blend(base.border, 0x24242A, tSurf);
                p.hover = Blend(base.hover, 0x121216, tSurf);
                p.select = Blend(base.select, 0x202026, std::min(1.0, 0.75 * k));
                p.text = Blend(base.text, 0xECECF0, tInk);
                p.sub = Blend(base.sub, 0x9696A0, tInk);
                p.faint = Blend(base.faint, 0x5A5A64, tInk);
                const int g = std::clamp((int)std::lround(176 - 26 * k), 126, 176);
                p.accent = Readable((Rgb)(g << 16 | g << 8 | g), p.bg, p.select, 3.2, true);
                p.accent2 = Blend(p.accent, 0xFFFFFF, 0.28);
                p.playing = Readable(0xE0E0E0, p.bg, p.select, 3.2, true);
            } else if (!dark && !white) {
                // Sumi ink: cool smoked slate chrome with stark jet-black accents.
                const double tBg = std::min(1.0, 0.55 * k), tSurf = std::min(1.0, 0.65 * k);
                p.bg = Blend(base.bg, 0xEAEAEF, tBg);
                p.surface = Blend(base.surface, 0xD2D2DA, tSurf);
                p.surface2 = Blend(base.surface2, 0xF2F2F6, tSurf);
                p.border = Blend(base.border, 0x9C9CA6, tSurf);
                p.hover = Blend(base.hover, 0xC8C8D2, tSurf);
                p.select = Blend(base.select, 0xBCBCC8, std::min(1.0, 0.7 * k));
                p.text = 0x101014;
                p.sub = 0x464650;
                p.faint = 0x787882;
                p.selectText = 0x101014;
                const int g = std::clamp((int)std::lround(44 - 18 * k), 10, 44);
                p.accent = Readable((Rgb)(g << 16 | g << 8 | g), p.bg, p.select, 3.2, false);
                p.accent2 = Blend(p.accent, 0xFFFFFF, 0.22);
                p.playing = p.accent;
            } else if (dark && white) {
                // Moonlit frost: lift dark chrome into cool frosted platinum with radiant white accents.
                const double t = std::min(1.0, 0.65 * k), tInk = std::min(1.0, 0.85 * k);
                p.bg = Blend(base.bg, 0x343740, t);
                p.surface = Blend(base.surface, 0x424652, t);
                p.surface2 = Blend(base.surface2, 0x4D5260, t);
                p.border = Blend(base.border, 0x6E7384, t);
                p.hover = Blend(base.hover, 0x454956, t);
                p.select = Blend(base.select, 0x555A6A, std::min(1.0, 0.7 * k));
                p.text = Blend(base.text, 0xFFFFFF, tInk);
                p.sub = Blend(base.sub, 0xD4D7E0, tInk);
                p.faint = Blend(base.faint, 0x9CA1B0, tInk);
                const int g = std::clamp((int)std::lround(230 + 14 * k), 230, 255);
                p.accent = (Rgb)(g << 16 | g << 8 | g);
                p.accent2 = 0xFFFFFF;
                p.playing = 0xFFFFFF;
            } else {
                // Pure snow porcelain: crisp alabaster surfaces with airy frosted-platinum accents.
                const double t = std::min(1.0, 0.65 * k);
                p.bg = Blend(base.bg, 0xFFFFFF, std::min(1.0, 0.85 * k));
                p.surface = Blend(base.surface, 0xFAFAFC, t);
                p.surface2 = 0xFFFFFF;
                p.border = Blend(base.border, 0xDCDCE4, t);
                p.hover = Blend(base.hover, 0xF0F0F6, t);
                p.select = Blend(base.select, 0xE4E4EE, std::min(1.0, 0.75 * k));
                p.text = 0x16161C;
                p.sub = 0x585864;
                p.faint = 0x9494A0;
                p.selectText = 0x16161C;
                const int g = std::clamp((int)std::lround(88 + 13 * k), 88, 114);
                p.accent = Readable((Rgb)(g << 16 | g << 8 | g), p.bg, p.select, 3.2, false);
                p.accent2 = Blend(p.accent, 0xFFFFFF, 0.16);
                p.playing = Readable(0x525252, p.bg, p.select, 3.2, false);
            }
            if (PaletteLegibility(p).empty()) {
                out = p;
                return true;
            }
        }
        return false;
    }
    // The ground colours wash toward a deep (dark) or pale (light) shade of the hue; the selection
    // takes more of it, and the accent is the hue itself at full colour.
    const Rgb wash = dark ? HsvColor(hue, 0.55, 0.42) : HsvColor(hue, 0.45, 0.92);
    const Rgb selection = dark ? HsvColor(hue, 0.6, 0.4) : HsvColor(hue, 0.32, 0.95);
    const Rgb accent = dark ? HsvColor(hue, 0.62, 0.98) : HsvColor(hue, 0.8, 0.7);
    for (double k = StrengthFactor(); k > 0.1; k *= 0.75) {
        auto tint = [&](Rgb c, double t) { return Blend(c, wash, std::min(0.9, t * k)); };
        Palette p = base;
        p.from = &base;
        p.bg = tint(base.bg, 0.1);
        p.surface = tint(base.surface, dark ? 0.12 : 0.14);
        p.surface2 = tint(base.surface2, dark ? 0.12 : 0.1);
        p.hover = tint(base.hover, dark ? 0.16 : 0.18);
        p.border = tint(base.border, dark ? 0.2 : 0.22);
        p.select = Blend(base.select, selection, std::min(0.9, 0.5 * k));
        p.accent = Readable(accent, p.bg, p.select, 3.2, dark);
        p.accent2 = Blend(p.accent, 0xFFFFFF, dark ? 0.25 : 0.2);
        p.playing = Readable(dark ? Blend(accent, 0xFFFFFF, 0.15) : accent, p.bg, p.select, 3.2, dark);
        if (PaletteLegibility(p).empty()) {
            out = p;
            return true;
        }
    }
    return false;
}

// Twelve 30-degree hue bins, each pixel weighted by how vivid it is; the winning bin's mean hue,
// when that bin holds enough color to read (a few percent of a fully vivid picture). Without a
// winning colour, predominantly pitch-black or crisp-white covers return kCoverBlack / kCoverWhite.
double CoverHue(const uint8_t* pixels, size_t count, bool bgr) {
    if (!pixels || !count) return -1;
    double weight[12] = {}, sx[12] = {}, sy[12] = {};
    size_t step = std::max<size_t>(1, count / 4096), samples = 0, darkPixels = 0, lightPixels = 0;
    double lumaSum = 0;
    for (size_t i = 0; i < count; i += step, ++samples) {
        const uint8_t* px = pixels + i * 4;
        double r = px[bgr ? 2 : 0], g = px[1], b = px[bgr ? 0 : 2];
        double hi = std::max({r, g, b}), lo = std::min({r, g, b});
        lumaSum += (0.299 * r + 0.587 * g + 0.114 * b) / 255.0;
        if (hi < 48) ++darkPixels;
        else if (lo >= 208 && hi - lo < 36) ++lightPixels;
        if (hi < 40) continue;
        double s = (hi - lo) / hi, v = hi / 255;
        if (s < 0.2) continue;
        double h = hi == r ? std::fmod((g - b) / (hi - lo) + 6, 6) : hi == g ? (b - r) / (hi - lo) + 2 : (r - g) / (hi - lo) + 4;
        h *= 60;
        int bin = std::min(11, (int)(h / 30));
        double w = s * s * v;
        weight[bin] += w;
        sx[bin] += w * std::cos(h * 3.14159265358979 / 180);
        sy[bin] += w * std::sin(h * 3.14159265358979 / 180);
    }
    int best = (int)(std::max_element(std::begin(weight), std::end(weight)) - std::begin(weight));
    if (weight[best] >= 0.03 * (double)samples) {
        double h = std::fmod(std::atan2(sy[best], sx[best]) * 180 / 3.14159265358979 + 360, 360);
        return h >= 360.0 ? 0.0 : h;
    }
    if (!samples) return -1;
    const double meanLuma = lumaSum / (double)samples;
    if (darkPixels >= 0.60 * (double)samples && meanLuma < 0.42) return kCoverBlack;
    if (lightPixels >= 0.60 * (double)samples && meanLuma > 0.60) return kCoverWhite;
    return -1;
}

// An AlbumPalette is already washed with the album's hue, so its player only keeps the step from the chrome.
Rgb PlayerSurface(const Palette& p, double hue) {
    if (!Tinted(p)) return p.surface;
    Rgb base = p.dark ? Blend(p.surface, p.text, 0.025) : p.surface;
    if (hue < 0 || p.from || AlbumColourConfig().mode == AlbumColours::Off) return base;
    const double k = StrengthFactor();
    if (IsBlackCover(hue)) return p.dark ? LegibleWash(p, base, 0x000000, 0.45 * k) : LegibleWash(p, base, 0x404048, 0.07 * k);
    if (IsWhiteCover(hue)) return p.dark ? LegibleWash(p, base, 0x9094A0, 0.11 * k) : LegibleWash(p, base, 0xFFFFFF, 0.45 * k);
    return p.dark ? LegibleWash(p, base, HsvColor(hue, 0.5, 0.45), 0.09 * k)
                  : LegibleWash(p, base, HsvColor(hue, 0.4, 0.9), 0.12 * k);
}

// Stronger than the player's wash, since the panel is the open album's own ground, but kept low enough
// that body text, secondary text and the accent stay legible on every hue (a self-test checks).
Rgb AlbumPanelSurface(const Palette& p, double hue) {
    if (!Tinted(p)) return Blend(p.surface2, p.accent, p.dark ? 0.16 : 0.10);
    Rgb base = p.dark ? p.surface2 : p.surface;
    if (hue < 0 || AlbumColourConfig().mode == AlbumColours::Off) return base;
    const double k = StrengthFactor();
    if (IsBlackCover(hue)) return p.dark ? LegibleWash(p, base, 0x000000, 0.45 * k) : LegibleWash(p, base, 0x404048, 0.10 * k);
    if (IsWhiteCover(hue)) return p.dark ? LegibleWash(p, base, 0x9094A0, 0.14 * k) : LegibleWash(p, base, 0xFFFFFF, 0.45 * k);
    return p.dark ? LegibleWash(p, base, HsvColor(hue, 0.6, 0.5), 0.16 * k)
                  : LegibleWash(p, base, HsvColor(hue, 0.4, 0.92), 0.22 * k);
}

Rgb RowStripe(const Palette& p) { return Tinted(p) ? Blend(p.bg, p.text, p.dark ? 0.022 : 0.02) : p.bg; }

// Body text at WCAG AAA, secondary and selected text at AA, and the accent and status colors at the
// 3:1 that UI marks need, on the surfaces they sit on.
std::wstring PaletteLegibility(const Palette& p) {
    const struct { const wchar_t *fg, *bg; Rgb a, b; double need; } rules[] = {
        {L"text", L"bg", p.text, p.bg, 7},           {L"text", L"surface", p.text, p.surface, 7},
        {L"sub", L"bg", p.sub, p.bg, 4.5},           {L"sub", L"surface", p.sub, p.surface, 4.5},
        {L"selectText", L"select", p.selectText, p.select, 4.5}, {L"text", L"hover", p.text, p.hover, 7},
        {L"accent", L"bg", p.accent, p.bg, 3},       {L"playing", L"bg", p.playing, p.bg, 3},
        {L"error", L"bg", p.error, p.bg, 3},         {L"amber", L"bg", p.amber, p.bg, 3},
        {L"ok", L"bg", p.ok, p.bg, 3},               {L"playing", L"select", p.playing, p.select, 3},
        {L"text on accent", L"accent", TextOn(p.accent), p.accent, 4.5},
    };
    for (const auto& r : rules) {
        double c = Contrast(r.a, r.b);
        if (c >= r.need) continue;
        wchar_t text[96];
        swprintf(text, std::size(text), L"%ls on %ls is %.1f:1, needs %g:1", r.fg, r.bg, std::floor(c * 10) / 10, r.need);
        return text;
    }
    return L"";
}

// AppsUseLightTheme is 0 when Windows apps are set to dark; the read is best-effort, and the default
// of 1 means a missing value is treated as light.
bool SystemUsesDarkTheme() {
#ifdef _WIN32
    DWORD value = 1, size = sizeof(value);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &value, &size);
    return value == 0;
#else
    // Linux resolves its system preference on the SDL thread, then publishes that palette.
    return false;
#endif
}
