// Light and dark palettes, and the system theme-mode detection behind them.
#pragma once
#ifdef _WIN32
#include <windows.h>
#endif

#include <cstdint>
#include <string>
#include <vector>

using Rgb = uint32_t;  // 0xRRGGBB
constexpr Rgb kNoRgb = 0xFFFFFFFF;  // no colour given: use the palette's
// Rgb is packed 0xRRGGBB; COLORREF is the Win32 0x00BBGGRR, hence the byte swap.
#ifdef _WIN32
inline COLORREF Ref(Rgb c) { return RGB((c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF); }
#endif

// The themes, in the order settings.ini stores them (so entries are only ever appended). System
// follows the current Windows preference between Light and Dark; the others pin their palette.
enum class ThemeMode { System, Light, Dark, Deltarune, Foobar, Paper, Midnight, Terminal, Apollo, Spotify, Count };

// One palette per theme, laid out as surfaces (bg..border), text (text/sub/faint), the accent pair,
// interaction states (hover/select/selectText) and semantic colors (playing/error/amber/ok). Every
// palette keeps text, sub and selectText legible and the accent and semantic colors visible on its
// background; a self-test measures each pair (PRINCIPLES.md, "Legible in every theme").
struct Palette {
    bool dark;
    Rgb bg, surface, surface2, border, text, sub, faint, accent, accent2, hover, select, selectText, playing, error, amber, ok;
    const Palette* from = nullptr;  // AlbumPalette: the built-in palette this one was turned from
};

const Palette& LightPalette();
const Palette& DarkPalette();
bool SystemUsesDarkTheme();

// User-customized overrides for Light and Dark palettes (kNoRgb = use the built-in default).
// Light and Dark keep independent overrides so switching modes preserves both looks.
struct ThemeCustomColors {
    Rgb bg = kNoRgb, surface = kNoRgb, surface2 = kNoRgb, border = kNoRgb;
    Rgb text = kNoRgb, sub = kNoRgb, accent = kNoRgb, select = kNoRgb, playing = kNoRgb;
    bool operator==(const ThemeCustomColors&) const = default;
};
ThemeCustomColors& CustomThemeColors(bool dark);
bool HasCustomThemeColors(bool dark);
void ResetCustomThemeColors(bool dark);
const Palette& CustomPalette(bool dark);

struct AccentPreset {
    const wchar_t* name;
    Rgb lightAccent, darkAccent;
};
inline constexpr AccentPreset kAccentPresets[] = {
    {L"Cardinal (default)", kNoRgb, kNoRgb},
    {L"Ocean blue", 0x1E64B4, 0x4DA3FF},
    {L"Forest green", 0x247A48, 0x4CC27A},
    {L"Violet", 0x6E44B8, 0xA47EFF},
    {L"Amber", 0xB06A00, 0xF0A830},
    {L"Rose", 0xB8326A, 0xF0669E},
    {L"Teal", 0x14757A, 0x3CC2C8},
    {L"Slate", 0x4A5568, 0x94A3B8},
};
// WCAG 2 contrast ratio between two colors, 1 (none) to 21 (black on white).
double Contrast(Rgb a, Rgb b);
// Black or white, whichever reads better on `fill` (text and glyphs drawn on the accent).
Rgb TextOn(Rgb fill);
// The colour a waveform turns to while paused: the palette's amber, or, when the waveform is itself
// amber or yellow (a chosen colour, a pack theme) and the two would look alike, the text colour, so
// pausing always shows.
Rgb PausedWaveColor(const Palette& p, Rgb playing);
// `h` 0..360, `s` and `v` 0..1.
Rgb HsvColor(double h, double s, double v);
// The hue (0..360) a cover reads as: the one its vivid pixels gather around most, kCoverBlack /
// kCoverWhite for a predominantly black or white monochrome cover, or -1 for a gray or washed-out
// picture. `pixels` holds `count` four-byte pixels, red first, or blue first when `bgr`
// (Windows' 0x00RRGGBB).
constexpr double kCoverBlack = 400.0;
constexpr double kCoverWhite = 401.0;
inline bool IsBlackCover(double hue) { return hue == kCoverBlack; }
inline bool IsWhiteCover(double hue) { return hue == kCoverWhite; }
inline bool IsAchromaticCover(double hue) { return hue >= kCoverBlack; }
double CoverHue(const uint8_t* pixels, size_t count, bool bgr);
// The docked player's background: in Light and Dark, the surface faintly washed with `hue` (-1:
// none) and, in Dark, a step lighter than the chrome around it; any other palette's own surface.
Rgb PlayerSurface(const Palette& p, double hue);
// An open album's panel in the album grid: in Light and Dark, the surface washed with its cover's
// `hue` (-1: a neutral surface); any other palette's surface2 with a touch of its accent.
Rgb AlbumPanelSurface(const Palette& p, double hue);
// Every other playlist row is drawn this much off the list's background, Light and Dark only.
Rgb RowStripe(const Palette& p);

// Album colours (Preferences > View): how much of the window takes the playing album's
// colour, the hue CoverHue reads from its cover. Off leaves every surface neutral. Player (the default)
// washes the docked player's background and an open album's panel, as cordinal always has. Interface
// turns the whole palette toward it (AlbumPalette). The strength scales every wash, Subtle to Bold;
// text keeps its contrast at all of them. Light and Dark only: other themes keep their own look.
enum class AlbumColours : uint8_t { Off, Player, Interface };
constexpr int kAlbumStrengths = 4;  // Subtle, Normal, Strong, Bold
struct AlbumColourSettings {
    AlbumColours mode = AlbumColours::Player;
    int strength = 1;
};
AlbumColourSettings& AlbumColourConfig();  // UI thread only
// `base` turned toward `hue` for AlbumColours::Interface: every surface, the borders, hover and the
// selection washed with it, and the accent and playing colour taken from it. The wash backs off until
// the result keeps every PaletteLegibility rule. False, leaving `out` alone, for a palette other than
// Light or Dark, a gray cover (hue < 0), or when no wash would stay legible.
bool AlbumPalette(const Palette& base, double hue, Palette& out);
// The first legibility rule `p` breaks (PRINCIPLES.md, "Legible in every theme"), in words such as
// "sub on bg is 3.9:1, needs 4.5:1", or empty when it keeps them all. Built-in and pack themes are
// held to the same rules through this one function.
std::wstring PaletteLegibility(const Palette& p);

// A theme: its name in View > Theme, its palette (null: follow Windows between Light and Dark),
// optionally its own UI font, the mark of the playing row, what status messages start with,
// whether the sound effects are the theme's own (app_deltarune.cpp) rather than Cordinal's
// synthesized ones, the glyph ratings are drawn with, and the waveform's played and unplayed
// colours. A font built into the executable (`fontResource`, RCDATA) is a pixel font, drawn
// at `fontPx` pixels (and whole multiples of it at higher DPI) without smoothing; without a resource
// `font` names a face every supported Windows has, drawn at `fontPx` dips (0: the system size).
struct Theme {
    const wchar_t* name;
    const Palette* palette;
    const wchar_t* font = nullptr;
    int fontResource = 0, fontPx = 0;
    const wchar_t* playingMark = L"\x25B6";
    const wchar_t* messagePrefix = L"";
    bool gameSounds = false;
    const wchar_t* ratingMark = L"\x2605";
    Rgb wavePlayed = kNoRgb, waveRest = kNoRgb;
};
const Theme& ThemeInfo(ThemeMode mode);
// The palette `mode` shows now (System resolved against Windows' preference).
const Palette& ThemePalette(ThemeMode mode);

// Themes from packs follow the built-in ones, as ThemeMode values from Count on; ThemeInfo for a
// value past them falls back to Light. The caller owns the strings and palettes the entries point
// to and keeps them alive until the next call. UI thread only: other threads see built-in themes.
void SetPackThemes(std::vector<Theme> themes);
int ThemeTotal();  // built-in and pack themes
inline bool PackThemeMode(ThemeMode mode) { return (int)mode >= (int)ThemeMode::Count; }

// A release ships Light, Dark, Apollo and following the system. The other built-in themes, and the
// art and sounds they embed, are compiled in only with CORDINAL_EXTRA_THEMES (build.bat themes).
// Pack themes are always available.
#ifdef CORDINAL_EXTRA_THEMES
constexpr bool kExtraThemes = true;
#else
constexpr bool kExtraThemes = false;
#endif
inline bool ThemeAvailable(ThemeMode mode) {
#ifdef CORDINAL_LITE
    return (int)mode <= (int)ThemeMode::Dark;
#else
    return kExtraThemes || (int)mode <= (int)ThemeMode::Dark || mode == ThemeMode::Apollo ||
           mode == ThemeMode::Spotify || PackThemeMode(mode);
#endif
}
// A saved theme this build leaves out opens as Light or Dark, whichever its palette is.
inline ThemeMode AvailableTheme(ThemeMode mode) {
    if (ThemeAvailable(mode)) return mode;
    const Palette* p = ThemeInfo(mode).palette;
    return p && p->dark ? ThemeMode::Dark : ThemeMode::Light;
}
