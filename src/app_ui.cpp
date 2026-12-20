// Fonts, palette colors, cover tiles and the drawing helpers shared by the other modules. The dark
// menu bar, the player bars and the control subclasses live in app_ui_menu.cpp,
// app_ui_trackbar.cpp and app_ui_controls.cpp.
#include "app.h"
#include "app_apollo.h"
#include "app_packs.h"
#include "app_shelf.h"
#include "app_search_online.h"
#include "app_foobar.h"
#include "app_spotify.h"
#include "app_pong.h"
#include "app_ui_internal.h"

namespace app {

// WM_CTLCOLOR* helpers: set the control's text/background colors from the active
// palette and return the brush to use, wrapped as the message's LRESULT.
LRESULT FieldControlColor(HDC dc) {
    SetTextColor(dc, TextColor());
    SetBkColor(dc, Ref(P().surface2));
    return (LRESULT)g.fieldBrush;
}

COLORREF ControlBg(HWND h) {
    for (HWND player : {g.seek, g.volume, g.npTitle, g.npSub, g.elapsed, g.time, g.speaker, g.pointsChip})
        if (h == player) return PlayerColor();
    for (HWND b : g.buttons)
        if (h == b) return PlayerColor();
    return SurfaceColor();
}

LRESULT SurfaceControlColor(HDC dc, COLORREF text) {
    SetTextColor(dc, text);
    SetBkColor(dc, SurfaceColor());
    return (LRESULT)g.surfaceBrush;
}

// A themed checkbox or radio draws its label in the theme's color whatever WM_CTLCOLORBTN says (black,
// even on a dark surface). Keep the native glyph, input and accessibility, but repaint the label after
// it in the palette's text color. ApplyControlTheme sends every such button here (SetChoiceLabelPainter).
LRESULT ChoiceLabelCustomDraw(const NMCUSTOMDRAW* draw) {
    if (draw->dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYPOSTPAINT;
    if (draw->dwDrawStage == CDDS_POSTPAINT) {
        HFONT font = (HFONT)SendMessageW(draw->hdr.hwndFrom, WM_GETFONT, 0, 0);
        if (!font) font = g.font;
        RECT r = draw->rc;
        r.left += MulDiv(16, (int)GetDpiForWindow(draw->hdr.hwndFrom), 96);  // the box or circle and its gap
        FillRect(draw->hdc, &r, g.surfaceBrush);
        ++r.left;
        HGDIOBJ old = SelectObject(draw->hdc, font);
        SetBkMode(draw->hdc, TRANSPARENT);
        SetTextColor(draw->hdc, IsWindowEnabled(draw->hdr.hwndFrom) ? TextColor() : SubColor());
        auto text = WindowText(draw->hdr.hwndFrom);
        UINT state = (UINT)SendMessageW(draw->hdr.hwndFrom, WM_QUERYUISTATE, 0, 0);
        DrawTextW(draw->hdc, text.c_str(), -1, &r,
                  DT_SINGLELINE | DT_VCENTER | ((state & UISF_HIDEACCEL) ? DT_HIDEPREFIX : 0));
        if (g.showFocusBoxes && (draw->uItemState & CDIS_FOCUS) && !(state & UISF_HIDEFOCUS))
            DrawFocusRect(draw->hdc, &r);
        SelectObject(draw->hdc, old);
    }
    return CDRF_DODEFAULT;
}

const wchar_t* s_fontFace = nullptr;  // the theme font the UI fonts were last made with (none: the system's)
// The dark menu bar's font: Windows lays the bar's items out for the system menu font, so its text
// stays in that font even when a theme brings its own (a wider pixel font would overrun the items).
HFONT s_menuFont = nullptr;

// The menu bar's font for app_ui_menu.cpp, which cannot name the static above.
HFONT MenuFont() { return s_menuFont; }

// Makes a font built into the executable (RCDATA `id`) available to this process, once.
bool LoadThemeFont(int id) {
    static std::vector<int> loaded;
    if (std::find(loaded.begin(), loaded.end(), id) != loaded.end()) return true;
    HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(id), RT_RCDATA);
    HGLOBAL data = res ? LoadResource(nullptr, res) : nullptr;
    void* bytes = data ? LockResource(data) : nullptr;
    DWORD count = 0;
    if (!bytes || !AddFontMemResourceEx(bytes, SizeofResource(nullptr, res), nullptr, &count)) return false;
    loaded.push_back(id);
    return true;
}

// (Re)creates every UI font for the current g.dpi and theme; callers follow with ApplyFonts().
// SystemParametersInfoForDpi keeps the base font in step with the OS chrome; the two
// Segoe fonts supply the symbol and Segoe MDL2 Assets transport glyphs.
void CreateFonts() {
    for (HFONT* f : {&g.font, &g.fontBold, &g.fontTitle, &g.fontSymbol, &g.fontArt, &g.fontIcons, &g.fontIconsBig, &g.fontIconsHuge})
        if (*f) {
            DeleteObject(*f);
            *f = nullptr;
        }
    NONCLIENTMETRICSW ncm{sizeof(ncm)};
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0, g.dpi);
    if (s_menuFont) DeleteObject(s_menuFont);
    s_menuFont = CreateFontIndirectW(&ncm.lfMenuFont);
    LOGFONTW lf = ncm.lfMessageFont;
    // The theme's own font. A built-in pixel font stays crisp: whole pixels per font pixel, no
    // smoothing. A system face keeps ClearType and scales like the rest of the UI.
    const Theme& theme = ThemeInfo(g.themeMode);
    s_fontFace = theme.font;
    if (theme.font && theme.fontResource && LoadThemeFont(theme.fontResource)) {
        wcscpy_s(lf.lfFaceName, theme.font);
        lf.lfHeight = -theme.fontPx * std::max(1, ((int)g.dpi + 48) / 96);
        lf.lfQuality = NONANTIALIASED_QUALITY;
    } else if (theme.font && !theme.fontResource) {
        wcscpy_s(lf.lfFaceName, theme.font);
        if (theme.fontPx) lf.lfHeight = -S(theme.fontPx);
    }
    g.font = CreateFontIndirectW(&lf);
    SetChoiceLabelPainter(ChoiceLabelCustomDraw);
    lf.lfWeight = FW_BOLD;
    g.fontBold = CreateFontIndirectW(&lf);
    g.fontTitle = CreateFontIndirectW(&lf);  // compact: now-playing title is just the bold UI font
    LOGFONTW sym = ncm.lfMessageFont;
    wcscpy_s(sym.lfFaceName, L"Segoe UI Symbol");
    sym.lfHeight = -MulDiv(10, (int)g.dpi, 72);
    g.fontSymbol = CreateFontIndirectW(&sym);
    sym.lfHeight = -S(20);
    g.fontArt = CreateFontIndirectW(&sym);
    wcscpy_s(sym.lfFaceName, IconFace());
    sym.lfHeight = -S(13);
    g.fontIcons = CreateFontIndirectW(&sym);
    sym.lfHeight = -S(17);
    g.fontIconsBig = CreateFontIndirectW(&sym);
    sym.lfHeight = -S(21);
    g.fontIconsHuge = CreateFontIndirectW(&sym);
}

void ApplyFonts() {
    if (g.tabs) TabCtrl_SetPadding(g.tabs, S(ui::kTabPad), S(3));
    for (HWND h : {g.list, g.tabs, g.search, g.status, g.npSub, g.time, g.elapsed})
        SendMessageW(h, WM_SETFONT, (WPARAM)g.font, TRUE);
    FitTabs();  // the new font measures the labels differently
    SendMessageW(g.npTitle, WM_SETFONT, (WPARAM)g.fontTitle, TRUE);
    SendMessageW(g.speaker, WM_SETFONT, (WPARAM)g.fontSymbol, TRUE);
    for (HWND b : g.buttons) SendMessageW(b, WM_SETFONT, (WPARAM)g.fontSymbol, TRUE);
    RadioFonts();
    OnlineBrowseFonts();
    ShelfFonts();
    SpotifyFonts();
}

void FillSolid(HDC dc, const RECT& r, COLORREF c) {
    SetDCBrushColor(dc, c);
    FillRect(dc, &r, (HBRUSH)GetStockObject(DC_BRUSH));
}

double CoverTileHue(const std::wstring& name) {
    if (name.empty()) return -1;
    uint32_t hash = 2166136261u;  // FNV-1a over the lowercased name
    for (wchar_t c : name) hash = (hash ^ (uint32_t)towlower(c)) * 16777619u;
    return hash % 360;
}

CoverTile CoverTileFor(const std::wstring& name) {
    double hue = CoverTileHue(name);
    if (hue < 0) return {P().surface2, P().faint};
    return P().dark ? CoverTile{HsvColor(hue, 0.38, 0.30), HsvColor(hue, 0.28, 0.86)}
                    : CoverTile{HsvColor(hue, 0.20, 0.90), HsvColor(hue, 0.50, 0.42)};
}

std::wstring CoverInitial(const std::wstring& name) {
    auto first = std::find_if(name.begin(), name.end(), [](wchar_t c) { return iswalnum(c) != 0; });
    return first == name.end() ? L"\x266B" : std::wstring(1, (wchar_t)towupper(*first));
}

void DrawCoverArt(HDC dc, const RECT& r, const ArtImage& art) {
    int side = std::min(art.width, art.height);
    BITMAPINFO bi{};
    bi.bmiHeader = {sizeof(bi.bmiHeader), art.width, -art.height, 1, 32};
    SetStretchBltMode(dc, HALFTONE);
    SetBrushOrgEx(dc, 0, 0, nullptr);
    // The crop is centred both ways, so it is the same whichever end of a top-down DIB the
    // source y counts from.
    StretchDIBits(dc, r.left, r.top, r.right - r.left, r.bottom - r.top, (art.width - side) / 2, (art.height - side) / 2,
                  side, side, art.pixels.data(), &bi, DIB_RGB_COLORS, SRCCOPY);
}

void DrawDiscArt(HDC dc, const RECT& r, const ArtImage& disc) {
    if (disc.Empty()) return;
    BITMAPINFO bi{};
    bi.bmiHeader = {sizeof(bi.bmiHeader), disc.width, -disc.height, 1, 32};
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bmp) return;
    memcpy(bits, disc.pixels.data(), disc.pixels.size() * sizeof(uint32_t));
    HDC mem = CreateCompatibleDC(dc);
    HGDIOBJ old = SelectObject(mem, bmp);
    // Kept to its own shape: a disc that isn't square sits centred in the square it was given.
    int side = std::min(r.right - r.left, r.bottom - r.top);
    int w = disc.width >= disc.height ? side : MulDiv(side, disc.width, disc.height);
    int h = disc.height >= disc.width ? side : MulDiv(side, disc.height, disc.width);
    BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    GdiAlphaBlend(dc, r.left + (side - w) / 2, r.top + (side - h) / 2, w, h, mem, 0, 0, disc.width, disc.height, blend);
    SelectObject(mem, old);
    DeleteDC(mem);
    DeleteObject(bmp);
}

void DrawCoverPlaceholder(HDC dc, const RECT& r, const std::wstring& name) {
    CoverTile t = CoverTileFor(name);
    FillSolid(dc, r, Ref(t.tile));
    LOGFONTW lf{};
    GetObjectW(g.font, sizeof(lf), &lf);
    lf.lfHeight = -std::max(8, (int)(r.bottom - r.top) * 9 / 20);
    lf.lfWidth = 0;
    lf.lfWeight = FW_SEMIBOLD;
    HFONT font = CreateFontIndirectW(&lf);
    HGDIOBJ old = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, Ref(t.ink));
    std::wstring initial = CoverInitial(name);
    RECT tr = r;
    DrawTextW(dc, initial.c_str(), (int)initial.size(), &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(dc, old);
    DeleteObject(font);
}

void DrawCoverFrame(HDC dc, const RECT& r) {
    COLORREF edge;
    if (const int strength = atmosphere::TrackFeelConfig().EffectiveStrength(); strength > 0) {
        edge = Ref(atmosphere::FeelCoverRim(P(), ActiveTrackFeel(), strength, FeelBreath()));
    } else {
        auto mix = [](int a, int b) { return (Rgb)(a + (b - a) * 14 / 100); };
        const Rgb bg = P().bg, tx = P().text;
        edge = Ref(mix(bg >> 16 & 255, tx >> 16 & 255) << 16 | mix(bg >> 8 & 255, tx >> 8 & 255) << 8 |
                   mix(bg & 255, tx & 255));
    }
    HGDIOBJ ob = SelectObject(dc, GetStockObject(NULL_BRUSH)), op = SelectObject(dc, GetStockObject(DC_PEN));
    SetDCPenColor(dc, edge);
    Rectangle(dc, r.left - 1, r.top - 1, r.right + 1, r.bottom + 1);
    SelectObject(dc, ob);
    SelectObject(dc, op);
}

void ThemeEqControls();

namespace {
Palette s_albumPal;         // the palette AlbumPalette turned toward the playing album, when it is in use
Palette s_feelPal;          // the palette FeelPalette graded for the playing track's feel
double s_albumHue = -1;     // the hue it was turned toward (-1: the theme's own palette)
int s_albumStrength = -1;   // and at which strength
atmosphere::TrackFeel s_feel{};  // the track feeling last applied to the palette
int s_feelStrength = -1;    // and at which Track feel strength
bool s_albumOnly = false;   // ApplyTheme for a new album colour alone: the layout and frame stay as they are

// The hue the whole interface should take now: the player's (RefreshPlayerTint) with Album colours set
// to the whole interface, else none. Only Light and Dark turn, so other themes want none: otherwise each
// new album would re-apply their theme for nothing.
double WantedAlbumHue() {
    if (AlbumColourConfig().mode != AlbumColours::Interface) return -1;
    const ThemeMode m = g.themeMode;
    return (m == ThemeMode::System || m == ThemeMode::Light || m == ThemeMode::Dark) ? g.playerHue : -1;
}

atmosphere::TrackFeel WantedTrackFeel() {
    if (atmosphere::TrackFeelConfig().EffectiveStrength() <= 0) return {};
    const ThemeMode m = g.themeMode;
    if (m != ThemeMode::System && m != ThemeMode::Light && m != ThemeMode::Dark) return {};
    return TargetTrackFeel();
}
}  // namespace

bool AlbumPaletteStale() {
    const auto wantedFeel = WantedTrackFeel();
    return WantedAlbumHue() != s_albumHue || (s_albumHue >= 0 && AlbumColourConfig().strength != s_albumStrength) ||
           wantedFeel != s_feel || (wantedFeel.Active() && atmosphere::TrackFeelConfig().EffectiveStrength() != s_feelStrength);
}

bool RefreshAlbumPalette() {
    if (!AlbumPaletteStale()) return false;
    const bool outer = s_albumOnly;  // ApplyTheme calls RefreshPlayerTint, which may come back here
    s_albumOnly = true;
    ApplyTheme();
    s_albumOnly = outer;
    return true;
}

// Resolves light/dark from the mode (System follows the OS setting) and repaints all
// themed chrome from the active Palette, turned toward the playing album's colour when Album
// colours cover the whole interface. Safe to call before the main window exists:
// it then only builds the brushes and menu theme, which is how startup applies the
// theme before creating any window.
void ApplyTheme() {
    g.pal = &ThemePalette(g.themeMode);
    s_albumHue = WantedAlbumHue();
    s_albumStrength = AlbumColourConfig().strength;
    if (s_albumHue >= 0 && AlbumPalette(*g.pal, s_albumHue, s_albumPal)) g.pal = &s_albumPal;
    s_feel = WantedTrackFeel();
    s_feelStrength = atmosphere::TrackFeelConfig().EffectiveStrength();
    if (s_feel.Active() && s_feelStrength > 0 && atmosphere::FeelPalette(*g.pal, s_feel, s_feelStrength, s_feelPal))
        g.pal = &s_feelPal;
    g.dark = g.pal->dark;
    ApplyMenuTheme(g.dark);
    for (HBRUSH* b : {&g.fieldBrush, &g.surfaceBrush})
        if (*b) DeleteObject(*b);
    g.fieldBrush = CreateSolidBrush(Ref(P().surface2));
    g.surfaceBrush = CreateSolidBrush(SurfaceColor());
    RefreshPlayerTint();
    if (!g.hwnd) return;
    // A theme with a font of its own changes every font, and the layout with them.
    const bool fontsChanged = ThemeInfo(g.themeMode).font != s_fontFace;
    if (fontsChanged) {
        CreateFonts();
        ApplyFonts();
    }
    ApplyWindowTheme(g.hwnd, P());
    if (g.themeMode == ThemeMode::Foobar) {  // foobar2000's caption text is the system's white, not the palette's green
        COLORREF caption = Ref(0xFFFFFF);
        DwmSetWindowAttribute(g.hwnd, 36 /* DWMWA_TEXT_COLOR */, &caption, sizeof(caption));
    }
    if (g.eqWnd) {
        ApplyWindowTheme(g.eqWnd, P());
        ThemeEqControls();
    }
    if (g.headphonesWnd) SendMessageW(g.headphonesWnd, WM_THEMECHANGED, 0, 0);
    ThemeBrowser();
    LibViewTheme();
    LyricsTheme();
    FoobarTheme();
    CirclePongTheme();
    MiniPlayerTick();
    ApplyControlTheme(g.list, g.dark);
    ApplyControlTheme(g.header, g.dark);
    ListView_SetBkColor(g.list, WindowBg());
    ListView_SetTextBkColor(g.list, WindowBg());
    ListView_SetTextColor(g.list, TextColor());
    SetWindowTheme(g.search, g.dark ? L"DarkMode_CFD" : L"Explorer", nullptr);
    ApplyControlTheme(g.tips, g.dark);
    // Status bar and tabs are painted by us in both modes, from the palette. Re-running
    // SetWindowTheme on the status bar on palette-only updates shrinks comctl32's measured height
    // from 23 px to 22 px on the next WM_SIZE.
    if (!s_albumOnly) {
        SetWindowTheme(g.status, L"", L"");
        SetWindowTheme(g.tabs, L"", L"");
    }
    SendMessageW(g.status, SB_SETBKCOLOR, 0, (LPARAM)SurfaceColor());
    ApolloTheme();
    ShelfThemeChanged();
    SyncQueueForTheme(g.themeMode == ThemeMode::Spotify);
    SpotifyTheme();
    // Player arrangements can change even when both themes use the system font; an album's colour
    // changes neither the arrangement nor the frame.
    if (fontsChanged || (!g.startupTheme && !s_albumOnly)) Layout();
    // The first pass runs while the window is still hidden and about to paint from scratch, so
    // the frame recalculation, fountain wake and invalidations would only be repeated work.
    if (!g.startupTheme) {
        if (!s_albumOnly)
            SetWindowPos(g.hwnd, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
        WaveformTrackChanged(true);
        FountainWake();  // a theme change starts or stops the DELTARUNE-only effect immediately
        RedrawWindow(g.hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_FRAME);
        if (g.eqWnd) RedrawWindow(g.eqWnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_FRAME);
    }
}

// A FieldLookup for the title-format engine. withPlayback adds the two pseudo-fields
// that only exist for the playing track: playback_time and playback_time_remaining.
FieldLookup Lookup(TrackId id, bool withPlayback) {
    return [id, withPlayback](const std::wstring& name, std::wstring& out) {
        if (withPlayback) {
            if (name == L"playback_time") {
                out = FormatDuration(g.engine.Position());
                return true;
            }
            if (name == L"playback_time_remaining") {
                out = FormatDuration(std::max(0.0, g.engine.Duration() - g.engine.Position()));
                return true;
            }
        }
        if (name.starts_with(L"apollo_")) return ApolloField(id, name, out);
        // A pack's own field (fields.ini) fills in where cordinal has no field of that name.
        return LookupField(id, name, out) || PackField(id, name, out);
    };
}

std::wstring WindowText(HWND h) {
    int len = GetWindowTextLengthW(h);
    std::wstring text(len + 1, L'\0');
    GetWindowTextW(h, text.data(), len + 1);
    text.resize(len);
    return text;
}

// Compares against what the control already shows without a heap allocation for ordinary text.
// This runs several times per UI tick and the strings involved are almost always short.
void SetTextIfChanged(HWND h, const std::wstring& text) {
    if (!h) return;
    const int len = GetWindowTextLengthW(h);
    if ((size_t)len != text.size()) {
        SetWindowTextW(h, text.c_str());
        return;
    }
    if (!len) return;
    wchar_t stack[256];
    if ((size_t)len < std::size(stack)) {
        if (GetWindowTextW(h, stack, len + 1) != len || text.compare(0, std::wstring::npos, stack, (size_t)len) != 0)
            SetWindowTextW(h, text.c_str());
        return;
    }
    // Longer text (a notice, a long playlist name): one buffer, sized for the terminator.
    std::wstring current((size_t)len + 1, L'\0');
    const int got = GetWindowTextW(h, current.data(), len + 1);
    current.resize(got > 0 ? (size_t)got : 0);
    if (current != text) SetWindowTextW(h, text.c_str());
}

void SetStatusPart(int part, const std::wstring& text) {
    if (g.statusParts[part] == text) return;
    g.statusParts[part] = text;
    // Owner drawn so the text color follows the theme; borderless, so the parts read as one flat
    // strip split by the hairlines DrawMainItem draws, not as three sunken boxes.
    SendMessageW(g.status, SB_SETTEXTW, part | SBT_OWNERDRAW | SBT_NOBORDERS, (LPARAM)part);
}

// Part 0's playing line and the joined text it set there; a message or any other text set on part 0
// never matches `g_statusFull`, so it draws as it is and never as a stale fitted line.
static std::vector<statusline::Piece> g_statusLine;
static std::wstring g_statusFull;

void SetStatusLine(const std::vector<statusline::Piece>& line) {
    std::wstring full = statusline::Join(line);
    if (g_statusLine != line) {
        g_statusLine = line;
        g.statusParts[0].clear();  // redraw even when only a short form changed
    }
    g_statusFull = full;
    SetStatusPart(0, full);
}

std::wstring StatusPartText(int part, HDC dc, int width) {
    if (part < 0 || part >= 3) return {};
    const std::wstring& text = g.statusParts[part];
    if (part != 0 || g_statusLine.empty() || text != g_statusFull) return text;
    return statusline::Fit(g_statusLine, width, [dc](const std::wstring& s) {
        SIZE size{};
        return GetTextExtentPoint32W(dc, s.c_str(), (int)s.size(), &size) ? (double)size.cx : 1e9;
    });
}

void ShowMessage(const std::wstring& text) {
    g.message = ThemeInfo(g.themeMode).messagePrefix + text;
    g.messageUntil = GetTickCount64() + 6000;
    SetStatusPart(ApolloMode() ? 1 : 0, g.message);  // Apollo's first part always counts the tracks
    MessageBlip();
}

std::wstring EmptyViewText() {
    if (!g.filter.empty()) return L"No tracks match your search. Press Esc in the search box to clear it.";
    if (LibraryActive()) {
        for (const auto& pane : g.panes)
            if (!pane.selected.empty()) return L"No tracks match the browser filters. Select All in each browser column to reset.";
        return L"Your library is empty. Add a music folder with Library > Library folders to keep it up to date, "
               L"or drop music here to add what it holds now.";
    }
    if (Active().Editable()) return L"This playlist is empty. Drop music here, or press Ctrl+O to add files.";
    if (Active().kind == PlaylistKind::Auto) return L"No tracks match this auto-playlist. Change its rules from the Playlist menu.";
    return L"Nothing here yet.";
}

bool TranslateMainKey(MSG* msg) {
    if ((g.rename && msg->hwnd == g.rename) || InlineCellEditing()) return false;
    bool main = msg->hwnd == g.hwnd || IsChild(g.hwnd, msg->hwnd);
    if (main && msg->message == WM_SYSKEYDOWN && SpotifyHandleKey((UINT)msg->wParam, true)) return true;
    if (main && msg->message == WM_KEYDOWN) {
        if (msg->hwnd == LeanBackWindow() &&
            GetKeyState(VK_CONTROL) >= 0 && GetKeyState(VK_MENU) >= 0) {
            if (msg->wParam == VK_TAB) { ShowCommandPalette(); return true; }
            if (msg->wParam == VK_SPACE && (msg->lParam & (1LL << 30))) return true;
            return false;
        }
        bool ctrl = GetKeyState(VK_CONTROL) < 0, alt = GetKeyState(VK_MENU) < 0;
        bool shift = GetKeyState(VK_SHIFT) < 0;
        wchar_t cls[32]{};
        GetClassNameW(msg->hwnd, cls, (int)std::size(cls));
        bool editing = _wcsicmp(cls, WC_EDITW) == 0 || _wcsnicmp(cls, L"RichEdit", 8) == 0;
        if (((RadioActive() && msg->hwnd == RadioView()) || (ShelfActive() && msg->hwnd == ShelfView())) &&
            !ctrl && !alt && !shift && (msg->wParam == VK_LEFT || msg->wParam == VK_RIGHT)) return false;
        if (!ctrl && !alt && !shift && msg->wParam == VK_SPACE &&
            (msg->hwnd == RadioTab() || (RadioActive() && IsChild(RadioView(), msg->hwnd) && !editing) ||
             (ShelfActive() && (msg->hwnd == ShelfView() || IsChild(ShelfView(), msg->hwnd)) && !editing))) return false;
        // Editing a query or playlist name must keep the normal edit-control shortcuts.
        if (editing &&
            ((ctrl && (msg->wParam == 'Z' || msg->wParam == VK_LEFT || msg->wParam == VK_RIGHT ||
                       msg->wParam == VK_RETURN)) || msg->wParam == VK_F2))
            return false;
        if (!editing && !ctrl && !alt && !shift) {
            if (msg->wParam == VK_LEFT || msg->wParam == VK_RIGHT) {
                SeekBy(msg->wParam == VK_LEFT ? -5.0 : 5.0);
                return true;
            }
            if (msg->wParam == VK_SPACE) {
                if (!(msg->lParam & (1LL << 30))) TogglePause();
                return true;
            }
        }
        if (msg->wParam == VK_TAB && !ctrl && !alt) {
            std::vector<HWND> stops;
            for (HWND b : g.buttons) stops.push_back(b);
            stops.insert(stops.end(), {g.seek, g.volume, RadioTab(), g.search});
            if (RadioActive()) {
                auto radio = RadioTabStops();
                stops.insert(stops.end(), radio.begin(), radio.end());
            } else {
                for (HWND b : g.viewButtons) stops.push_back(b);
                for (const auto& pane : g.panes) stops.push_back(pane.list);
                stops.push_back(CanvasActive() ? g.libView : g.list);
                stops.push_back(UpNextPanel());
            }
            std::erase_if(stops, [](HWND h) { return !h || !IsWindowVisible(h) || !IsWindowEnabled(h); });
            if (stops.empty()) return false;
            auto it = std::find(stops.begin(), stops.end(), GetFocus());
            int i = it == stops.end() ? -1 : (int)(it - stops.begin());
            int count = (int)stops.size();
            int next = GetKeyState(VK_SHIFT) < 0 ? (i < 0 ? count - 1 : (i + count - 1) % count) : (i + 1) % count;
            SendMessageW(g.hwnd, WM_CHANGEUISTATE, MAKEWPARAM(UIS_CLEAR, UISF_HIDEFOCUS), 0);
            SetFocus(stops[next]);
            return true;
        }
    }
    return TranslateAcceleratorW(g.hwnd, g.accel, msg) != 0;
}

// One off-screen surface, shared by every double-buffered control paint and kept between paints.
// Controls repaint far more often than they change size, and a lyrics glide or a toast fade repaints
// sixty times a second, so a compatible DC and bitmap per paint was pure churn. The surface only
// grows, and a smaller paint uses the same top-left corner, so a paint's pixels are unchanged. A
// nested paint (one that pumps a message) gets its own throwaway surface instead.
struct PaintSurface {
    // A larger paint uses a throwaway surface instead, so what is kept stays small: panels, the
    // lyrics column and notices are all well under this, while a large dialog is rare and transient.
    static constexpr size_t kMaxRetainedBytes = 1u << 20;
    HDC dc = nullptr;
    HBITMAP bitmap = nullptr;
    HGDIOBJ previous = nullptr;
    int width = 0, height = 0;
    bool busy = false;  // a paint is drawing into it

    bool Acquire(HDC target, int w, int h) {
        if (dc && width >= w && height >= h) return true;
        const int nw = std::max(1, std::max(w, width)), nh = std::max(1, std::max(h, height));
        if ((size_t)nw * (size_t)nh * 4 > kMaxRetainedBytes) return false;
        Reset();
        HDC created = CreateCompatibleDC(target);
        if (!created) return false;
        HBITMAP bmp = CreateCompatibleBitmap(target, nw, nh);
        if (!bmp) {
            DeleteDC(created);
            return false;
        }
        previous = SelectObject(created, bmp);
        dc = created;
        bitmap = bmp;
        width = nw;
        height = nh;
        return true;
    }

    void Reset() {
        if (dc && previous) SelectObject(dc, previous);
        if (bitmap) DeleteObject(bitmap);
        if (dc) DeleteDC(dc);
        dc = nullptr;
        bitmap = nullptr;
        previous = nullptr;
        width = height = 0;
    }
};
PaintSurface paintSurface;

void TrimMemory() {
    ReleaseGroupArt();
    OnlineSearchTrimMemory();
    SpotifyTrimMemory();
    ReleaseWaveformMemory();
    ReleasePlaybackMemory();
    paintSurface.Reset();  // sized for the largest panel that last painted; a paint makes a new one
    CompactLibrary();
}

// Registers a window class once; registering again fails harmlessly, so callers
// can invoke this on every show without a per-site "registered" flag.
void RegisterAppClass(const wchar_t* cls, WNDPROC proc, UINT style, bool appIcon) {
    WNDCLASSEXW wc{sizeof(wc)};
    wc.style = style;
    wc.lpfnWndProc = proc;
    wc.hInstance = g.inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    if (appIcon) wc.hIcon = LoadIconW(g.inst, MAKEINTRESOURCEW(IDI_APP));
    wc.lpszClassName = cls;
    RegisterClassExW(&wc);
}

// Runs a window's drawing through an off-screen bitmap and blits it once, so a redraw
// never shows a half-painted frame.
void DoubleBufferedPaint(HWND hwnd, void (*draw)(HDC, RECT)) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    RECT rc, area = ps.rcPaint;
    GetClientRect(hwnd, &rc);
    int w = area.right - area.left, h = area.bottom - area.top;
    if (w > 0 && h > 0) {
        // The bitmap holds only the area being repainted; the viewport shifts drawing into it.
        // The shared surface is used whenever no other paint is already drawing into it.
        const bool shared = !paintSurface.busy && paintSurface.Acquire(dc, w, h);
        HDC mem = shared ? paintSurface.dc : CreateCompatibleDC(dc);
        HBITMAP bmp = shared ? nullptr : CreateCompatibleBitmap(dc, w, h);
        HGDIOBJ oldBmp = shared || !mem || !bmp ? nullptr : SelectObject(mem, bmp);
        if (mem && (shared || bmp)) {
            if (shared) paintSurface.busy = true;
            // Save every DC attribute (clip region, viewport, fonts, colours, bk mode) so one
            // window's IntersectClipRect or GDI state can never bleed into the next paint.
            const int saved = SaveDC(mem);
            SelectClipRgn(mem, nullptr);
            SetBkMode(mem, OPAQUE);
            SetViewportOrgEx(mem, -area.left, -area.top, nullptr);
            draw(mem, rc);
            if (saved) RestoreDC(mem, saved);
            else SetViewportOrgEx(mem, 0, 0, nullptr);
            BitBlt(dc, area.left, area.top, w, h, mem, 0, 0, SRCCOPY);
            if (shared) paintSurface.busy = false;
        }
        if (!shared) {
            if (oldBmp) SelectObject(mem, oldBmp);
            if (bmp) DeleteObject(bmp);
            if (mem) DeleteDC(mem);
        }
    }
    EndPaint(hwnd, &ps);
}

}  // namespace app
