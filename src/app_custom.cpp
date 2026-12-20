// The Layout menu: the normal window's own arrangement (the menu bar's Layout menu, a right-click on
// the player, or the player's handle). The player - transport, shuffle / repeat, the waveform seek
// bar, the times and the volume - docks at any edge of the window:
//   Top / Bottom  a band across the window, the waveform inline between the buttons and the volume
//                 or on a line of its own under them, slim, medium or tall
//   Left / Right  a column: the cover, title and artist at its head, the buttons under them, then
//                 the waveform running down the column, the volume and the level chip at its foot
// Every part can be hidden, as can the now playing line, the level chip, the playlist tabs, the
// search box, the Library's view row, the status bar and the menu bar (Alt or a right-click still
// opens the menus). Up next can join the lyrics as a side panel, on either side. Presets set the
// whole arrangement at once, a blank canvas hides every part to build up from, and Save this layout
// keeps up to eight of your own (settings.ini [Layout] Saved1 to Saved8). Drag the player's handle (the dots at its start) to an edge to dock it
// there; click it for this menu.
#include "app.h"
#include "app_keys.h"
#include "app_apollo.h"
#include "app_packs.h"
#include "app_shelf.h"
#include "app_search_online.h"
#include "app_foobar.h"
#include "app_spotify.h"
#include <commdlg.h>

namespace app {

namespace {

constexpr int kWaveHeights[] = {26, 44, 72};       // the band's waveform height per size (96 DPI)
constexpr int kColumnWaveHeights[] = {30, 44, 60}; // the side column's horizontal waveform height per size
constexpr int kColumnWidths[] = {200, 232, 268};   // the column's width per size
constexpr int kGrip = ui::kGrip;                   // the handle's depth

RECT colBodyRect{};  // reclaimed middle body of the horizontal side-docked player column
int colBodyHover = -1;
struct ColBodyItem {
    RECT rect{};
    double seekTo = -1;       // >= 0 for a chapter jump
    bool resume = false;      // true for the stopped "Resume last track" card
    TrackId track = kNone;    // upcoming track to play on click
};
std::vector<ColBodyItem> colBodyItems;

struct Part {
    bool MainLayout::*on;
    const wchar_t* name;
    bool separatorAfter;
    const wchar_t* key;  // in a pack's layout.ini
};
// The menu's show / hide items, in menu order. The index is the command's offset from
// IDM_LAYOUT_PART_BASE and the key's position in [Layout] Parts, so entries are only ever appended.
const Part kLayoutParts[] = {
    {&MainLayout::transport, L"Previous, play and ne&xt", false, L"transport"},
    {&MainLayout::order, L"S&huffle and repeat", false, L"order"},
    {&MainLayout::wave, L"&Waveform seek bar", false, L"waveform"},
    {&MainLayout::times, L"&Times", false, L"times"},
    {&MainLayout::volume, L"&Volume", true, L"volume"},
    {&MainLayout::nowPlaying, L"&Now playing (cover, title and artist)", false, L"now_playing"},
    {&MainLayout::largeCover, L"Lar&ge cover", false, L"large_cover"},
    {&MainLayout::points, L"&Level and points", true, L"points"},
    {&MainLayout::tabs, L"Playlist t&abs", false, L"tabs"},
    {&MainLayout::search, L"Search b&ox", false, L"search"},
    {&MainLayout::views, L"Library v&iew buttons", false, L"view_buttons"},
    {&MainLayout::upNext, L"&Up next panel", true, L"up_next"},
    {&MainLayout::status, L"Status &bar", false, L"status_bar"},
    {&MainLayout::menuBar, L"&Menu bar", true, L"menu_bar"},
    {&MainLayout::tabCounts, L"Track &counts on tabs", false, L"tab_counts"},
    {&MainLayout::statusDetails, L"Audio &details in the status bar", false, L"status_details"},
    {&MainLayout::hints, L"Playbac&k hints", false, L"hints"},
};
constexpr int kPartCount = (int)std::size(kLayoutParts);

// The built-in presets live in ui_spec.h, in a pack's words, shared with the Linux port.
constexpr int kPresetCount = (int)std::size(ui::kLayoutPresets);
constexpr int kMaxPresets = IDM_WAVE_STYLE_BASE - IDM_LAYOUT_PRESET_BASE;  // built-in and pack presets together
static_assert(ui::kSavedLayouts <= IDM_LAYOUT_FORGET_BASE - IDM_LAYOUT_SAVED_BASE);

// A pack's layout preset: the default arrangement, then what its [layout] section says. Words name
// the dock and the waveform size; a part it leaves out keeps the default, and 0, no or off hides one.
MainLayout LayoutOfPack(const IniSection& s) {
    MainLayout l;
    auto word = [&](const wchar_t* key, std::initializer_list<const wchar_t*> words, int def) {
        const std::wstring* v = s.Get(key);
        int i = 0;
        for (const wchar_t* w : words) {
            if (v && _wcsicmp(v->c_str(), w) == 0) return i;
            ++i;
        }
        return def;
    };
    auto flag = [&](const wchar_t* key, bool def) {
        const std::wstring* v = s.Get(key);
        if (!v || v->empty()) return def;
        return !(*v == L"0" || _wcsicmp(v->c_str(), L"no") == 0 || _wcsicmp(v->c_str(), L"off") == 0 ||
                 _wcsicmp(v->c_str(), L"false") == 0);
    };
    l.player = (Dock)word(L"player", {L"top", L"bottom", L"left", L"right"}, 0);
    l.waveSize = (uint8_t)word(L"waveform_size", {L"slim", L"medium", L"tall"}, 0);
    l.waveOwnRow = flag(L"waveform_row", false);
    l.panelsLeft = flag(L"side_panels_left", false);
    if (const std::wstring* v = s.Get(L"side_width")) l.sideWidth = std::clamp(_wtoi(v->c_str()), 180, 480);
    if (const std::wstring* v = s.Get(L"pad")) l.pad = std::clamp(_wtoi(v->c_str()), 0, 16);
    for (const Part& p : kLayoutParts) l.*p.on = flag(p.key, l.*p.on);
    return l;
}

// A layout written in a pack's words, where ';' may stand for the line breaks (a saved layout's line).
MainLayout LayoutOfText(std::string text) {
    std::replace(text.begin(), text.end(), ';', '\n');
    std::vector<IniSection> sections = ParseIni(text);
    return sections.empty() ? MainLayout{} : LayoutOfPack(sections.front());
}

// The built-in presets, read once.
const std::vector<MainLayout>& PresetLayouts() {
    static const std::vector<MainLayout> layouts = [] {
        std::vector<MainLayout> out;
        for (const ui::LayoutPreset& p : ui::kLayoutPresets) out.push_back(LayoutOfText(p.text));
        return out;
    }();
    return layouts;
}

const MainLayout& BlankCanvas() {
    static const MainLayout blank = LayoutOfText(ui::kBlankCanvas);
    return blank;
}

// Your saved layouts / named workspaces, [Layout] Saved1 to Saved8: empty where a slot is free.
std::wstring SavedKey(int slot) { return L"Saved" + std::to_wstring(slot + 1); }
std::wstring SavedName(int slot) {
    std::wstring text = IniRead(L"Layout", SavedKey(slot).c_str(), L"");
    if (!text.empty()) {
        std::string u8 = ToUtf8(text);
        std::replace(u8.begin(), u8.end(), ';', '\n');
        auto sections = ParseIni(u8);
        if (!sections.empty())
            if (const std::wstring* n = sections.front().Get(L"name"); n && !n->empty()) return *n;
    }
    return L"My layout " + std::to_wstring(slot + 1);
}
std::wstring AutoWorkspaceName(const MainLayout& l, int slot) {
    static const wchar_t* const kDocks[] = {L"Top", L"Bottom", L"Left", L"Right"};
    std::wstring parts;
    auto add = [&](const wchar_t* s) {
        if (!parts.empty()) parts += L" \x00B7 ";
        parts += s;
    };
    if (l.player != Dock::Top) add(kDocks[(int)l.player]);
    if (l.waveOwnRow && l.player != Dock::Left && l.player != Dock::Right) add(L"Wide waveform");
    else if (l.waveSize == 2) add(L"Tall wave");
    if (l.largeCover) add(L"Large cover");
    if (l.upNext) add(L"Up next");
    if (!l.menuBar) add(L"Clean");
    if (g.quickBar) add(L"Quick bar");
    if (parts.empty()) return L"Workspace " + std::to_wstring(slot + 1);
    return parts;
}
bool SavedLayout(int slot, MainLayout& out, bool* outQuickBar = nullptr, std::string* outQuickItems = nullptr,
                 bool* outHasQuick = nullptr) {
    if (outHasQuick) *outHasQuick = false;
    std::wstring text = IniRead(L"Layout", SavedKey(slot).c_str(), L"");
    if (text.empty()) return false;
    std::string u8 = ToUtf8(text);
    std::replace(u8.begin(), u8.end(), ';', '\n');
    auto sections = ParseIni(u8);
    if (sections.empty()) {
        out = MainLayout{};
        return true;
    }
    out = LayoutOfPack(sections.front());
    if (const std::wstring* qb = sections.front().Get(L"quick_bar")) {
        if (outHasQuick) *outHasQuick = true;
        if (outQuickBar)
            *outQuickBar = !(*qb == L"0" || _wcsicmp(qb->c_str(), L"no") == 0 || _wcsicmp(qb->c_str(), L"off") == 0 ||
                             _wcsicmp(qb->c_str(), L"false") == 0);
        if (outQuickItems) {
            const std::wstring* qi = sections.front().Get(L"quick_bar_items");
            *outQuickItems = qi ? ToUtf8(*qi) : std::string();
        }
    }
    return true;
}

// The presets menu's entries past the built-in ones.
std::vector<const PackLayout*> PackPresetsInMenu() {
    auto layouts = PackLayoutPresets();
    if (layouts.size() > (size_t)(kMaxPresets - kPresetCount)) layouts.resize(kMaxPresets - kPresetCount);
    return layouts;
}

bool Side() { return g.layout.player == Dock::Left || g.layout.player == Dock::Right; }
bool AnyPlayerPart() {
    const MainLayout& l = g.layout;
    return l.transport || l.order || l.wave || l.times || l.volume;
}

void Show(HWND h, bool on) { ShowWindow(h, on ? SW_SHOWNA : SW_HIDE); }

}  // namespace

// Whether the normal window's side-docked player runs its waveform vertically down the column.
bool SeekVertical() {
    return g.size == ViewSize::Normal && Side() && g.sideVerticalWave && !ApolloMode() && !FoobarMode() && !SpotifyMode();
}

// The times read toward the waveform in a band, sit left/right under the horizontal waveform in a
// column, and center above/below the vertical waveform in vertical side mode.
void AlignTimes(bool column) {
    const struct { HWND h; DWORD band; DWORD col; DWORD vert; } times[] = {
        {g.elapsed, SS_RIGHT, SS_LEFT, SS_CENTER},
        {g.time, SS_LEFT, SS_RIGHT, SS_CENTER},
    };
    for (const auto& t : times) {
        if (!t.h) continue;
        LONG_PTR style = GetWindowLongPtrW(t.h, GWL_STYLE);
        DWORD align = !column ? t.band : g.sideVerticalWave ? t.vert : t.col;
        LONG_PTR want = (style & ~(LONG_PTR)SS_TYPEMASK) | align;
        if (want == style) continue;
        SetWindowLongPtrW(t.h, GWL_STYLE, want);
        InvalidateRect(t.h, nullptr, TRUE);
    }
}

namespace {

// The now playing line: the cover, the title over the artist line, the level chip on the right.
// Returns its height (0 when hidden).
int PlaceNowPlaying(HDWP& dwp, const RECT& r, int y) {
    const MainLayout& l = g.layout;
    bool chip = l.points && l.nowPlaying;
    Show(g.pointsChip, chip);
    if (!l.nowPlaying) return 0;
    int pad = S(std::clamp(l.pad, 0, 16)), art = S(l.largeCover ? ui::kLargeCover : ui::kCover), chipW = S(220);
    g.artRect = {r.left + pad, y, r.left + pad + art, y + art};
    int x0 = g.artRect.right + S(ui::kCoverGap), w = (int)r.right - x0 - pad - (chip ? chipW + S(8) : 0);
    int line = S(l.largeCover ? ui::kLargeLineHeight : ui::kLineHeight), gap = l.largeCover ? S(ui::kLargeLineGap) : 0;
    int top = y + ui::NowPlayingTextTop(art, line, gap);
    Place(dwp, g.npTitle, x0, top, w, line);
    Place(dwp, g.npSub, x0, top + line + gap, w, line);
    if (chip) Place(dwp, g.pointsChip, r.right - pad - chipW, y + (art - S(32)) / 2, chipW, S(32));
    return art;
}

// One row of the band at `y`, `h` tall: the handle, the buttons, the waveform with its times
// (unless it has a line of its own) and the volume.
void PlaceBandRow(HDWP& dwp, const RECT& r, int y, int h) {
    const MainLayout& l = g.layout;
    // The measurements are shared with the Linux port (ui_spec.h).
    int pad = S(std::clamp(l.pad, 0, 16)), tb = S(ui::kButton), timeW = S(ui::kTimeWidth), volW = S(ui::kVolumeWidth);
    int by = y + (h - tb) / 2, ty = y + (h - S(ui::kTimeHeight)) / 2 + S(1);
    g.gripRect = {r.left, y, r.left + S(kGrip), y + h};
    int x = r.left + S(kGrip);
    if (l.transport)
        for (int i = 0; i < 3; ++i, x += tb) Place(dwp, g.buttons[i], x, by, tb, tb);
    if (l.order) {
        if (l.transport) x += S(ui::kOrderGap);  // a small gap between the transport and the order buttons
        for (int i = 3; i < 6; ++i, x += tb) Place(dwp, g.buttons[i], x, by, tb, tb);
    }
    if (l.transport || l.order) x += S(ui::kButtonsGap);
    int right = r.right - pad;
    if (l.volume) {
        int volX = right - volW;
        Place(dwp, g.volume, volX, by, volW, tb);
        Place(dwp, g.speaker, volX - S(ui::kSpeakerWidth), by + S(4), S(ui::kSpeakerWidth), S(ui::kTimeHeight));
        right = volX - S(ui::kVolumeGap);
    }
    if (l.wave && l.waveOwnRow) return;
    if (l.times) {
        Place(dwp, g.elapsed, x, ty, timeW, S(ui::kTimeHeight));
        Place(dwp, g.time, right - timeW, ty, timeW, S(ui::kTimeHeight));
        x += timeW + S(ui::kTimeGap);
        right -= timeW + S(ui::kTimeGap);
    }
    if (l.wave) Place(dwp, g.seek, x, y, right - x, h);
}

// The player across the top or bottom of `r`; returns what is left for the Library.
RECT LayoutBand(HDWP& dwp, RECT r) {
    colBodyRect = {};
    colBodyItems.clear();
    const MainLayout& l = g.layout;
    bool player = AnyPlayerPart(), ownRow = l.wave && l.waveOwnRow;
    int height = ui::kBandWaveHeights[std::clamp(g.bandWaveSize, 0, 5)];
    int pad = S(std::clamp(l.pad, 0, 16)), timeW = S(58), waveH = S(height ? height : kWaveHeights[std::min<int>(l.waveSize, 2)]);
    int rowH = ownRow || !l.wave ? S(26) : std::max(S(26), waveH);
    int playerH = player ? rowH + (ownRow ? S(4) + waveH : 0) : 0;
    int art = l.nowPlaying ? S(l.largeCover ? ui::kLargeCover : ui::kCover) : 0;
    // Its own line: the waveform under the buttons, as wide as the window, between the times.
    auto waveRow = [&](int y) {
        int x = r.left + S(kGrip), right = r.right - pad, ty = y + (waveH - S(18)) / 2 + S(1);
        if (l.times) {
            Place(dwp, g.elapsed, x, ty, timeW, S(18));
            Place(dwp, g.time, right - timeW, ty, timeW, S(18));
            x += timeW + S(6);
            right -= timeW + S(6);
        }
        Place(dwp, g.seek, x, y, right - x, waveH);
    };
    if (l.player == Dock::Top) {
        // The classic order: the player, the now playing line, then the Library.
        int y = r.top + S(ui::kBandTop);
        if (player) {
            PlaceBandRow(dwp, r, y, rowH);
            if (ownRow) waveRow(y + rowH + S(4));
            y += playerH + S(ui::kBandGap);
        } else {
            y = r.top + S(4);
        }
        if (art) y += PlaceNowPlaying(dwp, r, y) + S(ui::kBandGap);
        g.playerRect = {r.left, r.top, r.right, y};
        r.top = y;
        return r;
    }
    // At the bottom the now playing line sits on the player, over a line dividing them from the Library.
    int zone = (art ? S(6) + art : 0) + (player ? S(4) + playerH + S(4) : 0);
    if (!zone) return r;
    int top = r.bottom - zone, y = top + S(6);
    g.dividers.push_back({r.left, top, r.right, top + 1});
    if (art) y += PlaceNowPlaying(dwp, r, y);
    if (player) {
        y = r.bottom - S(4) - playerH;
        PlaceBandRow(dwp, r, y, rowH);
        if (ownRow) waveRow(y + rowH + S(4));
    }
    g.playerRect = {r.left, top + 1, r.right, r.bottom};
    r.bottom = top;
    return r;
}

// The player as a column down the left or right of `r`; returns what is left for the Library.
// Supports both the horizontal waveform + contextual body layout and the classic full-height
// vertical waveform layout (view.side_vertical_wave / Layout > Waveform > Vertical in side column).
RECT LayoutColumn(HDWP& dwp, RECT r) {
    colBodyRect = {};
    const MainLayout& l = g.layout;
    int colW = std::min(S(kColumnWidths[std::min<int>(l.waveSize, 2)]), (int)(r.right - r.left) / 2);
    bool left = l.player == Dock::Left;
    RECT col = left ? RECT{r.left, r.top, r.left + colW, r.bottom} : RECT{r.right - colW, r.top, r.right, r.bottom};
    if (left) r.left = col.right + 1;
    else r.right = col.left - 1;
    g.dividers.push_back(left ? RECT{col.right, col.top, col.right + 1, col.bottom} : RECT{col.left - 1, col.top, col.left, col.bottom});
    g.playerRect = col;
    int in = S(12), x0 = col.left + in, w = colW - 2 * in;
    g.gripRect = {col.left, col.top, col.right, col.top + S(kGrip)};
    int y = col.top + S(kGrip) + S(2);
    // Reserve the foot first so short windows shrink the cover before anything overlaps.
    int bottom = col.bottom - S(6);
    bool chip = l.points && l.nowPlaying;
    Show(g.pointsChip, chip);
    if (chip) {
        Place(dwp, g.pointsChip, x0, bottom - S(32), w, S(32));
        bottom -= S(32) + S(8);
    }
    if (l.volume) {
        Place(dwp, g.speaker, x0, bottom - S(22), S(20), S(18));
        Place(dwp, g.volume, x0 + S(22), bottom - S(26), std::max(0, w - S(22)), S(26));
        bottom -= S(26) + S(8);
    }
    if (g.sideVerticalWave) {
        const int controlsNeed = (l.transport ? S(42) : 0) + (l.order ? S(30) : 0) +
                                 (l.times ? S(44) : 0) + (l.wave ? S(64) : 0);
        if (l.nowPlaying) {
            int artCap = std::max(0, bottom - y - controlsNeed - S(50));
            int art = std::max(0, std::min({w, S(176), (int)(col.bottom - col.top) / 3, artCap}));
            if (art >= S(32)) {
                g.artRect = {col.left + (colW - art) / 2, y, col.left + (colW - art) / 2 + art, y + art};
                y += art + S(8);
            }
            Place(dwp, g.npTitle, x0, y, w, S(18));
            Place(dwp, g.npSub, x0, y + S(19), w, S(18));
            y += S(19) + S(18) + S(10);
        }
        if (l.transport) {
            int playB = S(36), sideB = S(28), gapT = S(8);
            if (sideB * 2 + playB + gapT * 2 > w) {
                gapT = S(4);
                playB = std::max(S(32), w / 3);
                sideB = std::max(S(24), (w - playB - gapT * 2) / 2);
            }
            int tx = col.left + (colW - (sideB * 2 + playB + gapT * 2)) / 2;
            Place(dwp, g.buttons[0], tx, y + (playB - sideB) / 2, sideB, sideB);
            Place(dwp, g.buttons[1], tx + sideB + gapT, y, playB, playB);
            Place(dwp, g.buttons[2], tx + sideB + gapT + playB + gapT, y + (playB - sideB) / 2, sideB, sideB);
            y += playB + S(6);
        }
        if (l.order) {
            int ordB = S(24), gapO = S(8);
            if (ordB * 3 + gapO * 2 > w) { gapO = S(4); ordB = std::max(S(20), (w - gapO * 2) / 3); }
            int ox = col.left + (colW - (ordB * 3 + gapO * 2)) / 2;
            for (int i = 0; i < 3; ++i) Place(dwp, g.buttons[3 + i], ox + i * (ordB + gapO), y, ordB, ordB);
            y += ordB + S(8);
        }
        // No MIX strip above the vertical waveform: a mix's chapter and end time live in the status bar.
        if (l.times) {
            Place(dwp, g.elapsed, x0, y, w, S(18));
            Place(dwp, g.time, x0, std::max(y, bottom - S(18)), w, S(18));
            y += S(22);
            bottom -= S(22);
        }
        if (l.wave) Place(dwp, g.seek, x0, y, w, std::max(0, bottom - y));
        return r;
    }
    const int waveWant = l.wave ? S(kColumnWaveHeights[std::min<int>(l.waveSize, 2)]) : 0;
    const int controlsNeed = (l.wave ? waveWant + S(4) : 0) + (l.times ? S(22) : 0) +
                             (l.transport ? S(44) : 0) + (l.order ? S(32) : 0);
    // The head: cover art, then title and artist under it.
    if (l.nowPlaying) {
        int artCap = std::max(0, bottom - y - controlsNeed - S(50));
        int art = std::max(0, std::min({w, S(176), (int)(col.bottom - col.top) / 3, artCap}));
        if (art >= S(32)) {
            g.artRect = {col.left + (colW - art) / 2, y, col.left + (colW - art) / 2 + art, y + art};
            y += art + S(8);
        }
        Place(dwp, g.npTitle, x0, y, w, S(18));
        Place(dwp, g.npSub, x0, y + S(19), w, S(18));
        y += S(19) + S(18) + S(10);
    }
    // Horizontal waveform seek bar with elapsed/remaining tucked directly underneath.
    if (l.wave) {
        int avail = bottom - y - (l.times ? S(22) : 0) - (l.transport ? S(44) : 0) - (l.order ? S(32) : 0);
        int wh = std::clamp(waveWant, S(18), std::max(S(18), avail));
        Place(dwp, g.seek, x0, y, w, wh);
        y += wh + S(4);
    }
    if (l.times) {
        int halfW = std::max(0, w / 2 - S(2));
        Place(dwp, g.elapsed, x0, y, halfW, S(16));
        Place(dwp, g.time, x0 + w - halfW, y, halfW, S(16));
        y += S(16) + S(8);
    }
    // Row 1: Transport with a primary Play/Pause button.
    if (l.transport) {
        int playB = S(38), sideB = S(30), gapT = S(8);
        if (sideB * 2 + playB + gapT * 2 > w) {
            gapT = S(4);
            playB = std::max(S(34), w / 3);
            sideB = std::max(S(24), (w - playB - gapT * 2) / 2);
        }
        int tx = col.left + (colW - (sideB * 2 + playB + gapT * 2)) / 2;
        Place(dwp, g.buttons[0], tx, y + (playB - sideB) / 2, sideB, sideB);
        Place(dwp, g.buttons[1], tx + sideB + gapT, y, playB, playB);
        Place(dwp, g.buttons[2], tx + sideB + gapT + playB + gapT, y + (playB - sideB) / 2, sideB, sideB);
        y += playB + S(6);
    }
    // Row 2: Secondary order toggles (shuffle, repeat, resume) centered quietly beneath.
    if (l.order) {
        int ordB = S(26), gapO = S(8);
        if (ordB * 3 + gapO * 2 > w) { gapO = S(4); ordB = std::max(S(22), (w - gapO * 2) / 3); }
        int ox = col.left + (colW - (ordB * 3 + gapO * 2)) / 2;
        for (int i = 0; i < 3; ++i) Place(dwp, g.buttons[3 + i], ox + i * (ordB + gapO), y, ordB, ordB);
        y += ordB + S(8);
    }
    if (g.sideDetails && bottom - y >= S(54)) colBodyRect = {x0, y + S(2), x0 + w, bottom - S(4)};
    return r;
}

// Dragging the handle: a translucent band shows where the player would go.
struct Drag {
    bool on = false, moved = false;
    POINT start{};
    Dock target = Dock::Top;
    HWND preview = nullptr;
} drag;

const wchar_t kPreviewClass[] = L"CordinalDockPreview";

LRESULT CALLBACK PreviewProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_ERASEBKGND) {
        RECT rc;
        GetClientRect(h, &rc);
        FillSolid((HDC)wp, rc, Ref(P().accent));
        return 1;
    }
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
    return DefWindowProcW(h, msg, wp, lp);
}

// The edge of the client area nearest the cursor, each measured against the window's own size.
Dock DockAt(POINT pt) {
    RECT rc;
    GetClientRect(g.hwnd, &rc);
    double w = std::max(1L, rc.right), h = std::max(1L, rc.bottom);
    // The sides need the cursor nearer: a column is the bigger change.
    double d[] = {pt.y / h, (h - pt.y) / h, pt.x / w * 1.6, (w - pt.x) / w * 1.6};
    return (Dock)(std::min_element(std::begin(d), std::end(d)) - std::begin(d));
}

// Where the player would sit if dropped at `dock`, in screen coordinates.
RECT PreviewRect(Dock dock) {
    RECT rc;
    GetClientRect(g.hwnd, &rc);
    int depth = dock == Dock::Top || dock == Dock::Bottom ? S(76) : S(kColumnWidths[std::min<int>(g.layout.waveSize, 2)]);
    RECT r = rc;
    switch (dock) {
        case Dock::Top: r.bottom = r.top + depth; break;
        case Dock::Bottom: r.top = r.bottom - depth; break;
        case Dock::Left: r.right = r.left + depth; break;
        default: r.left = r.right - depth; break;
    }
    MapWindowPoints(g.hwnd, nullptr, (POINT*)&r, 2);
    return r;
}

void EndDrag() {
    drag.on = false;
    if (drag.preview) DestroyWindow(drag.preview);
    drag.preview = nullptr;
}

std::wstring PartKey(const MainLayout& layout) {
    std::wstring s;
    for (const Part& p : kLayoutParts) s += layout.*p.on ? L'1' : L'0';
    return s;
}

}  // namespace

// [Layout]: Player (Dock), Wave (size), WaveRow, PanelsLeft, and Parts: one 0/1 per kLayoutParts
// entry, so a part added later keeps its default in an older file. Revision 1 made the level and
// points chip opt-in: a file saved before it had the chip on by default, so it starts hidden once.
// Revision 2 turned the status bar's audio details back on by default: files saved while they were
// off by default (October 19 to November 19, 2026) show them once.
constexpr int kLayoutRevision = 2;

static struct {
    std::wstring path;
    bool valid = false;
    MainLayout layout{};
    std::string quickBarItems;
} s_layoutBaseline;

void LoadMainLayout() {
    MainLayout& l = g.layout;
    l = MainLayout{};  // missing/new parts retain their defaults when reloading a profile
    l.player = (Dock)std::clamp(IniInt(L"Layout", L"Player", 0), 0, (int)Dock::Count - 1);
    l.waveSize = (uint8_t)std::clamp(IniInt(L"Layout", L"Wave", 0), 0, 2);
    l.waveOwnRow = IniInt(L"Layout", L"WaveRow", 0) != 0;
    l.panelsLeft = IniInt(L"Layout", L"PanelsLeft", 0) != 0;
    l.sideWidth = std::clamp(IniInt(L"Layout", L"SideWidth", 300), 180, 480);
    l.pad = std::clamp(IniInt(L"Layout", L"Pad", ui::kPad), 0, 16);
    std::wstring parts = IniRead(L"Layout", L"Parts", L"");
    for (int i = 0; i < kPartCount && i < (int)parts.size(); ++i) l.*kLayoutParts[i].on = parts[i] == L'1';
    const int revision = IniInt(L"Layout", L"Revision", 0);
    if (revision < 1) l.points = false;
    if (revision < 2) l.statusDetails = true;
    g.defaultLayout = l;
    g.quickBarItems = ToUtf8(IniRead(L"Layout", L"QuickBarItems", L""));
    s_layoutBaseline = {g.iniPath, true, g.defaultLayout, g.quickBarItems};
    LoadWaveLook();
}

// A layout as a pack's layout.ini writes it, read back by LayoutOfPack.
std::wstring LayoutIniText(const MainLayout& l) {
    const wchar_t* docks[] = {L"top", L"bottom", L"left", L"right"};
    const wchar_t* sizes[] = {L"slim", L"medium", L"tall"};
    std::wstring s = L"player = " + std::wstring(docks[(int)l.player]) + L"\nwaveform size = " + sizes[std::min<int>(l.waveSize, 2)] +
                     L"\nwaveform row = " + (l.waveOwnRow ? L"1" : L"0") + L"\nside panels left = " + (l.panelsLeft ? L"1" : L"0") + L"\n";
    if (l.sideWidth != 300) s += L"side width = " + std::to_wstring(l.sideWidth) + L"\n";
    if (l.pad != ui::kPad) s += L"pad = " + std::to_wstring(l.pad) + L"\n";
    s += g.quickBar ? L"quick bar = 1\n" : L"quick bar = 0\n";
    if (!g.quickBarItems.empty()) s += L"quick bar items = " + FromUtf8(g.quickBarItems) + L"\n";
    for (const Part& p : kLayoutParts) s += std::wstring(p.key) + L" = " + (l.*p.on ? L"1" : L"0") + L"\n";
    return s;
}

void SaveMainLayout() {
    const MainLayout& l = g.defaultLayout;
    const bool force = !s_layoutBaseline.valid || s_layoutBaseline.path != g.iniPath;
    if (!force && l == s_layoutBaseline.layout && g.quickBarItems == s_layoutBaseline.quickBarItems) return;
    if (force) {
        s_layoutBaseline.path = g.iniPath;
        s_layoutBaseline.valid = true;
    }
    auto boolStr = [](bool b) -> std::wstring { return b ? L"1" : L"0"; };
    auto intStr = [](auto v) -> std::wstring { return std::to_wstring((int)v); };
    MainLayout& b = s_layoutBaseline.layout;
    bool anyLayout = force;
    if (force || l.player != b.player) { IniWriteIfChanged(L"Layout", L"Player", l.player, b.player, force, intStr); anyLayout = true; }
    if (force || l.waveSize != b.waveSize) { IniWriteIfChanged(L"Layout", L"Wave", l.waveSize, b.waveSize, force, intStr); anyLayout = true; }
    if (force || l.waveOwnRow != b.waveOwnRow) { IniWriteIfChanged(L"Layout", L"WaveRow", l.waveOwnRow, b.waveOwnRow, force, boolStr); anyLayout = true; }
    if (force || l.panelsLeft != b.panelsLeft) { IniWriteIfChanged(L"Layout", L"PanelsLeft", l.panelsLeft, b.panelsLeft, force, boolStr); anyLayout = true; }
    if (force || l.sideWidth != b.sideWidth) { IniWriteIfChanged(L"Layout", L"SideWidth", l.sideWidth, b.sideWidth, force, intStr); anyLayout = true; }
    if (force || l.pad != b.pad) { IniWriteIfChanged(L"Layout", L"Pad", l.pad, b.pad, force, intStr); anyLayout = true; }
    const std::wstring parts = PartKey(l);
    if (force || parts != PartKey(b)) {
        IniWrite(L"Layout", L"Parts", parts);
        anyLayout = true;
    }
    if (anyLayout) IniWrite(L"Layout", L"Revision", std::to_wstring(kLayoutRevision));
    b = l;
    if (force || g.quickBarItems != s_layoutBaseline.quickBarItems) {
        s_layoutBaseline.quickBarItems = g.quickBarItems;
        if (g.quickBarItems.empty()) IniDelete(L"Layout", L"QuickBarItems");
        else IniWrite(L"Layout", L"QuickBarItems", FromUtf8(g.quickBarItems));
    }
}

// A layout setting changed: the menu bar, the seek bar's orientation and every place follow.
void ApplyMainLayout() {
    SyncMenuBar();
    RefreshTabs();       // the counts on the tabs
    UpdateNowPlaying();  // the hints in the now playing line
    Layout();
    InvalidateRect(g.seek, nullptr, TRUE);
    FountainWake();
    SaveMainLayout();
}

// The normal window, inside `r` (the client area above the status bar).
void LayoutNormal(HDWP& dwp, RECT r) {
    if (OnlineBrowseExpanded() || ShelfActive()) {
        for (int i = 0; i < 6; ++i) Show(g.buttons[i], false);
        for (HWND h : {g.seek, g.elapsed, g.time, g.speaker, g.volume, g.npTitle, g.npSub, g.pointsChip}) Show(h, false);
        g.artRect = g.playerRect = g.gripRect = {};
        LayoutLibrary(dwp, r, true);
        return;
    }
    const MainLayout& l = g.layout;
    for (int i = 0; i < 3; ++i) Show(g.buttons[i], l.transport);
    for (int i = 3; i < 6; ++i) Show(g.buttons[i], l.order);
    Show(g.seek, l.wave);
    for (HWND h : {g.elapsed, g.time}) Show(h, l.times);
    for (HWND h : {g.speaker, g.volume}) Show(h, l.volume);
    for (HWND h : {g.npTitle, g.npSub}) Show(h, l.nowPlaying);
    AlignTimes(Side());
    r = Side() ? LayoutColumn(dwp, r) : LayoutBand(dwp, r);
    if (!AnyPlayerPart() && !(Side() && l.nowPlaying)) g.gripRect = {};
    LayoutLibrary(dwp, r, true);
}

// Forward declarations for menus used by the live Layout Top Bar.
namespace {
HMENU PresetsMenu();
HMENU PartsMenu();

bool LayoutCanSave() {
    const MainLayout& l = g.layout;
    for (int i = 0; i < kPresetCount; ++i)
        if (PresetLayouts()[i] == l) return false;
    for (const PackLayout* pack : PackPresetsInMenu())
        if (LayoutOfPack(pack->values) == l) return false;
    if (l == BlankCanvas()) return false;
    MainLayout saved;
    for (int i = 0; i < ui::kSavedLayouts; ++i) {
        bool qb = false, hasQ = false;
        std::string qi;
        if (SavedLayout(i, saved, &qb, &qi, &hasQ) && saved == l &&
            (!hasQ || (qb == g.quickBar && qi == g.quickBarItems)))
            return false;
    }
    return true;
}
}

// Interactive Layout Top Bar: live one-click customization of presets, player dock, waveform,
// parts, Light/Dark theme & accent colour, and Keep/Save/Reset/Done.
namespace {
enum BarId {
    kBarPresets = 1,
    kBarDock0, kBarDock1, kBarDock2, kBarDock3,
    kBarWave0, kBarWave1, kBarWave2, kBarWaveRow,
    kBarParts,
    kBarLight, kBarDark, kBarAccent, kBarColours,
    kBarMore,
    kBarKeep, kBarSave, kBarReset, kBarDone,
};

struct BarItem {
    RECT rect{};
    int id = 0;
    std::wstring label;
    bool active = false;
    bool primary = false;
    bool disabled = false;
    bool hasDot = false;
    Rgb dot = 0;
};

int barHover = 0;
bool barTracking = false;

std::vector<BarItem> BuildBarItems(int W, std::vector<BarItem>* overflowOut = nullptr) {
    std::vector<BarItem> out;
    if (overflowOut) overflowOut->clear();
    const MainLayout& l = g.layout;
    const int barH = S(ui::kLayoutBarHeight), pad = S(8), bh = S(24), y = (barH - bh) / 2, gap = S(4);
    HDC dc = GetDC(g.hwnd);
    HGDIOBJ old = SelectObject(dc, g.font);
    auto measure = [&](const std::wstring& s, int extra = 0) {
        RECT r{};
        DrawTextW(dc, s.c_str(), -1, &r, DT_CALCRECT | DT_SINGLELINE | DT_NOPREFIX);
        return (int)r.right + S(14) + extra;
    };

    // Right-aligned action buttons first so we know how much width remains on the left.
    const bool unsavedDefault = g.layout != g.defaultLayout;
    const bool canSave = LayoutCanSave();
    std::vector<std::tuple<int, const wchar_t*, bool, bool>> rightDefs = {
        {kBarDone, L"Done", true, false},
        {kBarReset, L"Reset", false, false},
        {kBarSave, L"Save", false, !canSave},
    };
    if (unsavedDefault) rightDefs.push_back({kBarKeep, L"Keep", false, false});
    int rx = W - pad;
    std::vector<BarItem> rightItems;
    for (const auto& [id, label, primary, disabled] : rightDefs) {
        int bw = measure(label);
        if (rx - bw < pad) break;
        rx -= bw;
        rightItems.push_back({{rx, y, rx + bw, y + bh}, id, label, false, primary, disabled});
        rx -= gap;
    }

    const int moreW = measure(L"\x00BB");
    int x = pad;
    std::vector<BarItem> leftAll;
    std::vector<int> leftSpaces;
    auto add = [&](int id, const std::wstring& label, bool active, bool disabled = false, bool hasDot = false,
                   Rgb dot = 0, int space = 4) {
        int bw = measure(label, hasDot ? S(12) : 0);
        leftAll.push_back({{0, y, bw, y + bh}, id, label, active, false, disabled, hasDot, dot});
        leftSpaces.push_back(space);
    };

    add(kBarPresets, L"Presets \x25BE", false, false, false, 0, 8);
    const wchar_t* docks[] = {L"Top", L"Bot", L"Left", L"Right"};
    for (int i = 0; i < 4; ++i) add(kBarDock0 + i, docks[i], (int)l.player == i, false, false, 0, i == 3 ? 8 : 2);
    const wchar_t* waves[] = {L"Slim", L"Med", L"Tall"};
    const int effWave = !Side() && g.bandWaveSize >= 1 && g.bandWaveSize <= 3 ? g.bandWaveSize - 1
                        : (!Side() && g.bandWaveSize > 3 ? -1 : (int)l.waveSize);
    for (int i = 0; i < 3; ++i) add(kBarWave0 + i, waves[i], effWave == i && l.wave, false, false, 0, 2);
    add(kBarWaveRow, Side() ? L"Vert" : L"Row",
        Side() ? (l.wave && g.sideVerticalWave) : (l.wave && l.waveOwnRow), !l.wave, false, 0, 8);
    add(kBarParts, L"Parts \x25BE", false, false, false, 0, 8);
    const bool lightActive = g.themeMode == ThemeMode::Light || (g.themeMode == ThemeMode::System && !g.dark);
    const bool darkActive = g.themeMode == ThemeMode::Dark || (g.themeMode == ThemeMode::System && g.dark);
    add(kBarLight, L"Light", lightActive, false, false, 0, 2);
    add(kBarDark, L"Dark", darkActive, false, false, 0, 2);
    add(kBarAccent, L"Accent \x25BE", false, false, true, P().accent, 2);
    add(kBarColours, L"Colours...", false, false, false, 0, 4);

    // Check if everything fits without an overflow button.
    int totalLeft = 0;
    for (size_t i = 0; i < leftAll.size(); ++i)
        totalLeft += (int)leftAll[i].rect.right + (i + 1 < leftAll.size() ? S(leftSpaces[i]) : 0);
    const bool needMore = x + totalLeft > rx;
    const int limit = needMore ? rx - moreW - gap : rx;
    bool overflowing = false;
    for (size_t i = 0; i < leftAll.size(); ++i) {
        int bw = (int)leftAll[i].rect.right;
        if (x + bw <= limit && !overflowing) {
            BarItem item = leftAll[i];
            item.rect = {x, y, x + bw, y + bh};
            out.push_back(std::move(item));
            x += bw + S(leftSpaces[i]);
        } else {
            overflowing = true;
            if (overflowOut) overflowOut->push_back(leftAll[i]);
        }
    }
    if (overflowing && x + moreW <= rx) {
        out.push_back({{x, y, x + moreW, y + bh}, kBarMore, L"\x00BB", false, false, false});
    }

    SelectObject(dc, old);
    ReleaseDC(g.hwnd, dc);
    for (const BarItem& item : rightItems) out.push_back(item);
    return out;
}

void ShowAccentPopup(POINT pt) {
    HMENU m = CreatePopupMenu();
    const Rgb cur = CustomThemeColors(g.dark).accent;
    for (int i = 0; i < (int)std::size(kAccentPresets); ++i) {
        const Rgb target = g.dark ? kAccentPresets[i].darkAccent : kAccentPresets[i].lightAccent;
        AppendMenuW(m, MF_STRING | (cur == target ? MF_CHECKED : MF_UNCHECKED), 100 + i, kAccentPresets[i].name);
    }
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, 200, L"Custom colour...");
    AppendMenuW(m, MF_STRING, 201, L"Reset all colours for this mode");
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, g.hwnd, nullptr);
    DestroyMenu(m);
    if (cmd >= 100 && cmd < 100 + (int)std::size(kAccentPresets)) {
        const AccentPreset& p = kAccentPresets[cmd - 100];
        CustomThemeColors(g.dark).accent = g.dark ? p.darkAccent : p.lightAccent;
        if (g.themeMode != ThemeMode::Light && g.themeMode != ThemeMode::Dark && g.themeMode != ThemeMode::System)
            g.defaultTheme = g.themeMode = g.dark ? ThemeMode::Dark : ThemeMode::Light;
        ApplyTheme();
        SavePreferences();
    } else if (cmd == 200) {
        static COLORREF custom[16]{};
        CHOOSECOLORW cc{sizeof(cc), g.hwnd, nullptr, Ref(P().accent), custom, CC_RGBINIT | CC_FULLOPEN, 0, nullptr, nullptr};
        if (ChooseColorW(&cc)) {
            CustomThemeColors(g.dark).accent =
                ((Rgb)GetRValue(cc.rgbResult) << 16) | ((Rgb)GetGValue(cc.rgbResult) << 8) | (Rgb)GetBValue(cc.rgbResult);
            if (g.themeMode != ThemeMode::Light && g.themeMode != ThemeMode::Dark && g.themeMode != ThemeMode::System)
                g.defaultTheme = g.themeMode = g.dark ? ThemeMode::Dark : ThemeMode::Light;
            ApplyTheme();
            SavePreferences();
        }
    } else if (cmd == 201) {
        OnCommand(g.dark ? IDM_THEME_RESET_DARK : IDM_THEME_RESET_LIGHT, 0, nullptr);
    }
}

void RunBarItem(const BarItem& item) {
    if (item.disabled) return;
    POINT pt{item.rect.left, item.rect.bottom};
    ClientToScreen(g.hwnd, &pt);
    switch (item.id) {
        case kBarPresets: {
            HMENU m = PresetsMenu();
            InsertMenuW(m, 0, MF_BYPOSITION | MF_STRING, IDM_LAYOUT_BLANK, L"Start from a &blank canvas");
            InsertMenuW(m, 1, MF_BYPOSITION | MF_SEPARATOR, 0, nullptr);
            UpdateLayoutMenu(m);
            int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, g.hwnd, nullptr);
            DestroyMenu(m);
            if (cmd) OnCommand(cmd, 0, nullptr);
            break;
        }
        case kBarDock0: case kBarDock1: case kBarDock2: case kBarDock3:
            OnCommand(IDM_LAYOUT_DOCK_BASE + (item.id - kBarDock0), 0, nullptr);
            break;
        case kBarWave0: case kBarWave1: case kBarWave2:
            g.defaultLayout.wave = g.layout.wave = true;
            if (!Side() && g.bandWaveSize != 0) {
                g.bandWaveSize = 0;
                IniWrite(L"Window", L"BandWaveSize", L"0");
            }
            OnCommand(IDM_LAYOUT_WAVE_BASE + (item.id - kBarWave0), 0, nullptr);
            break;
        case kBarWaveRow:
            OnCommand(Side() ? IDM_LAYOUT_SIDE_VERTICAL : IDM_LAYOUT_WAVE_ROW, 0, nullptr);
            break;
        case kBarParts: {
            HMENU m = PartsMenu();
            UpdateLayoutMenu(m);
            int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, g.hwnd, nullptr);
            DestroyMenu(m);
            if (cmd) OnCommand(cmd, 0, nullptr);
            break;
        }
        case kBarLight:
            OnCommand(IDM_THEME_BASE + (int)ThemeMode::Light, 0, nullptr);
            break;
        case kBarDark:
            OnCommand(IDM_THEME_BASE + (int)ThemeMode::Dark, 0, nullptr);
            break;
        case kBarAccent:
            ShowAccentPopup(pt);
            break;
        case kBarColours:
            ShowPreferences(g.dark ? "theme.dark_accent" : "theme.light_accent");
            break;
        case kBarMore: {
            RECT rc;
            GetClientRect(g.hwnd, &rc);
            std::vector<BarItem> overflow;
            BuildBarItems(rc.right, &overflow);
            HMENU m = CreatePopupMenu();
            for (size_t i = 0; i < overflow.size(); ++i) {
                UINT flags = MF_STRING | (overflow[i].active ? MF_CHECKED : 0) | (overflow[i].disabled ? MF_GRAYED : 0);
                AppendMenuW(m, flags, 500 + (UINT)i, overflow[i].label.c_str());
            }
            int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, g.hwnd, nullptr);
            DestroyMenu(m);
            if (cmd >= 500 && cmd < 500 + (int)overflow.size()) {
                BarItem chosen = overflow[cmd - 500];
                chosen.rect = item.rect;
                RunBarItem(chosen);
            }
            break;
        }
        case kBarKeep:
            OnCommand(IDM_LAYOUT_KEEP_DEFAULT, 0, nullptr);
            break;
        case kBarSave:
            OnCommand(IDM_LAYOUT_SAVE, 0, nullptr);
            break;
        case kBarReset:
            OnCommand(IDM_LAYOUT_PRESET_BASE, 0, nullptr);
            break;
        case kBarDone:
            OnCommand(IDM_LAYOUT_BAR, 0, nullptr);
            break;
    }
}

// ---------------------------------------------------------------------------
// Customizable Quick Top Bar: user-chosen widgets, dividers, and palette commands.
struct QuickItem {
    RECT rect{};
    std::string token;     // widget id, "|", or "cmd:<Menu > Path>"
    std::wstring label;
    int tokenIndex = -1;   // position in parsed token list (-1 for overflow / + button)
    bool separator = false;
    bool active = false;
    bool isMore = false;
    bool isEdit = false;
};

int quickHover = -2;  // tokenIndex, -3 for More, -4 for Edit, -2 for none
RECT quickFilterRect{};
int quickFilterHover = -1;

struct FilterPill {
    RECT rect{};
    int index = 0;
    std::wstring label;
    bool active = false;
};

std::vector<FilterPill> BuildFilterPills() {
    std::vector<FilterPill> out;
    if (IsRectEmpty(&quickFilterRect)) return out;
    const int pad = S(8), bh = S(20), y = quickFilterRect.top + (quickFilterRect.bottom - quickFilterRect.top - bh) / 2,
              gap = S(5);
    HDC dc = GetDC(g.hwnd);
    HGDIOBJ old = SelectObject(dc, g.font);
    int x = quickFilterRect.left + pad;
    for (int i = 0; i < (int)std::size(ui::kQuickFilters); ++i) {
        std::wstring lbl = FromUtf8(ui::kQuickFilters[i].label);
        RECT r{};
        DrawTextW(dc, lbl.c_str(), -1, &r, DT_CALCRECT | DT_SINGLELINE | DT_NOPREFIX);
        int bw = (int)r.right + S(14);
        if (x + bw > quickFilterRect.right - pad) break;
        std::wstring q = FromUtf8(ui::kQuickFilters[i].query);
        bool active = (i == 0 && g.filter.empty()) || (i > 0 && _wcsicmp(g.filter.c_str(), q.c_str()) == 0);
        out.push_back({{x, y, x + bw, y + bh}, i, std::move(lbl), active});
        x += bw + gap;
    }
    SelectObject(dc, old);
    ReleaseDC(g.hwnd, dc);
    return out;
}

std::vector<std::string> ParseQuickTokens() {
    std::vector<std::string> out;
    ui::ForEachQuickBarToken(g.quickBarItems.c_str(), [&](const char* s, size_t n) {
        out.emplace_back(s, n);
    });
    return out;
}

void SaveQuickTokens(const std::vector<std::string>& tokens) {
    std::string csv;
    for (size_t i = 0; i < tokens.size(); ++i) {
        if (i) csv += ',';
        csv += tokens[i];
    }
    if (tokens.empty()) csv = ui::kEmptyQuickBar;
    g.quickBarItems = csv == ui::kDefaultQuickBarItems ? std::string() : csv;
    if (g.quickBarItems.empty()) IniDelete(L"Layout", L"QuickBarItems");
    else IniWrite(L"Layout", L"QuickBarItems", FromUtf8(g.quickBarItems));
    InvalidateRect(g.hwnd, nullptr, FALSE);
}

bool QuickTokenActive(const std::string& token) {
    if (token == "favorite") return g.playing != kNone && g_lib.Contains(g.playing) && g_lib.Favorite(g.playing);
    if (token == "equalizer") return g.eq.enabled;
    if (token == "replaygain") return g.rgOn;
    if (token == "lyrics") return LyricsPanelShown();
    if (token == "up_next") return g.layout.upNext;
    if (token == "browser") return g.browserVisible;
    if (token == "radio") return g.radio;
    if (token == "shuffle") return g.shuffle != kShuffleOff;
    if (token == "stop_after") return g.stopAfterCurrent;
    if (token == "layout_bar") return g.layoutBar;
    if (token == "mini") return MiniPlayerWindow() != nullptr;
    if (token == "lean_back") return LeanBackWindow() != nullptr;
    return false;
}

std::wstring QuickTokenLabel(const std::string& token) {
    if (const ui::QuickBarWidget* w = ui::FindQuickBarWidget(token.data(), token.size())) {
        if (token == "theme") return g.dark ? L"Light mode" : L"Dark mode";
        return FromUtf8(w->label);
    }
    if (token.size() > 4 && token.compare(0, 4, "cmd:") == 0) {
        std::string path = token.substr(4);
        size_t pos = path.rfind('>');
        if (pos != std::string::npos) path = path.substr(pos + 1);
        while (!path.empty() && path.front() == ' ') path.erase(0, 1);
        while (!path.empty() && path.back() == '.') path.pop_back();
        return FromUtf8(path);
    }
    return FromUtf8(token);
}

int QuickBarTop() { return g.layoutBar ? S(ui::kLayoutBarHeight) : 0; }

std::vector<QuickItem> BuildQuickItems(int W, std::vector<QuickItem>* overflowOut = nullptr) {
    std::vector<QuickItem> out;
    if (overflowOut) overflowOut->clear();
    if (!g.quickBar) return out;
    const int top = QuickBarTop(), barH = S(ui::kQuickBarHeight), pad = S(8), bh = S(22), y = top + (barH - bh) / 2,
              gap = S(4);
    HDC dc = GetDC(g.hwnd);
    HGDIOBJ old = SelectObject(dc, g.font);
    auto measure = [&](const std::wstring& s) {
        RECT r{};
        DrawTextW(dc, s.c_str(), -1, &r, DT_CALCRECT | DT_SINGLELINE | DT_NOPREFIX);
        return (int)r.right + S(14);
    };

    const int editW = measure(L"+");
    const int moreW = measure(L"\x00BB");
    int rx = W - pad - editW;
    QuickItem editBtn{{rx, y, rx + editW, y + bh}, "", L"+", -1, false, false, false, true};
    rx -= gap;

    auto tokens = ParseQuickTokens();
    std::vector<QuickItem> all;
    for (int i = 0; i < (int)tokens.size(); ++i) {
        if (tokens[i] == "|") {
            all.push_back({{0, y + S(3), S(7), y + bh - S(3)}, "|", L"", i, true});
            continue;
        }
        std::wstring lbl = QuickTokenLabel(tokens[i]);
        int bw = measure(lbl);
        all.push_back({{0, y, bw, y + bh}, tokens[i], std::move(lbl), i, false, QuickTokenActive(tokens[i])});
    }

    int totalW = 0;
    for (size_t i = 0; i < all.size(); ++i) totalW += (int)all[i].rect.right + (i + 1 < all.size() ? gap : 0);
    int x = pad;
    const bool needMore = x + totalW > rx;
    const int limit = needMore ? rx - moreW - gap : rx;
    bool overflowing = false, anyOverflowBtn = false;
    for (const QuickItem& it : all) {
        int bw = (int)it.rect.right;
        if (!overflowing && x + bw <= limit) {
            QuickItem placed = it;
            placed.rect = {x, it.rect.top, x + bw, it.rect.bottom};
            out.push_back(std::move(placed));
            x += bw + gap;
        } else {
            overflowing = true;
            if (!it.separator) {
                anyOverflowBtn = true;
                if (overflowOut) overflowOut->push_back(it);
            }
        }
    }
    while (!out.empty() && out.back().separator && anyOverflowBtn) {
        x = out.back().rect.left;
        out.pop_back();
    }
    if (anyOverflowBtn && x + moreW <= rx)
        out.push_back({{x, y, x + moreW, y + bh}, "", L"\x00BB", -1, false, false, true, false});
    if (editBtn.rect.left >= pad) out.push_back(editBtn);

    SelectObject(dc, old);
    ReleaseDC(g.hwnd, dc);
    return out;
}

void RunQuickToken(const std::string& token) {
    if (token == "theme") {
        OnCommand(IDM_THEME_BASE + (int)(g.dark ? ThemeMode::Light : ThemeMode::Dark), 0, nullptr);
        return;
    }
    if (token == "favorite") {
        if (g.playing != kNone && g_lib.Contains(g.playing)) {
            const bool fav = !g_lib.Favorite(g.playing);
            g_lib.SetFavorite(g.playing, fav);
            g.dirty = true;
            InvalidateRect(g.hwnd, nullptr, FALSE);
            if (g.list) InvalidateRect(g.list, nullptr, FALSE);
            if (g.libView) InvalidateRect(g.libView, nullptr, FALSE);
            ShowMessage(fav ? L"Added playing track to Favorites." : L"Removed playing track from Favorites.");
        } else {
            OnCommand(IDM_FAVORITE, 0, nullptr);
        }
        return;
    }
    if (const ui::QuickBarWidget* w = ui::FindQuickBarWidget(token.data(), token.size())) {
        if (w->menuPath && *w->menuPath) {
            if (int cmd = MenuCommandByName(FromUtf8(w->menuPath)); cmd > 0) OnCommand(cmd, 0, nullptr);
        }
        return;
    }
    if (token.size() > 4 && token.compare(0, 4, "cmd:") == 0) {
        if (int cmd = MenuCommandByName(FromUtf8(token.substr(4))); cmd > 0) OnCommand(cmd, 0, nullptr);
    }
}

void ShowQuickCustomizeMenu(POINT pt, int clickedTokenIndex) {
    auto tokens = ParseQuickTokens();
    auto hasToken = [&](const std::string& tok) {
        return std::find(tokens.begin(), tokens.end(), tok) != tokens.end();
    };
    HMENU m = CreatePopupMenu();
    if (clickedTokenIndex >= 0 && clickedTokenIndex < (int)tokens.size()) {
        std::wstring lbl = tokens[clickedTokenIndex] == "|" ? L"separator" : QuickTokenLabel(tokens[clickedTokenIndex]);
        AppendMenuW(m, MF_STRING | (clickedTokenIndex == 0 ? MF_GRAYED : 0), 10, (L"Move \"" + lbl + L"\" left").c_str());
        AppendMenuW(m, MF_STRING | (clickedTokenIndex + 1 >= (int)tokens.size() ? MF_GRAYED : 0), 11,
                    (L"Move \"" + lbl + L"\" right").c_str());
        AppendMenuW(m, MF_STRING, 12, (L"Remove \"" + lbl + L"\"").c_str());
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    }
    HMENU widgets = m;
#ifndef CORDINAL_LITE
    widgets = CreatePopupMenu();
    AppendMenuW(m, MF_POPUP, (UINT_PTR)widgets, L"Show &buttons");
#endif
    for (int i = 0; i < (int)std::size(ui::kQuickBarWidgets); ++i) {
        const auto& w = ui::kQuickBarWidgets[i];
        AppendMenuW(widgets, MF_STRING | (hasToken(w.id) ? MF_CHECKED : MF_UNCHECKED), 100 + i, FromUtf8(w.label).c_str());
    }
    static const char* const kExtraCmds[] = {
        "Edit > Edit tags...",
        "Edit > Tag album from MusicBrainz...",
        "Library > Convert...",
        "Library > Find duplicates...",
        "Library > Save music from the web...",
        "Library > Organize files...",
        "Playback > Headphones and device settings...",
        "View > Artist info...",
        "View > Games and stats > Year in review...",
        "File > Preferences...",
    };
    HMENU pin = CreatePopupMenu();
    for (int i = 0; i < (int)std::size(kExtraCmds); ++i) {
        std::string tok = std::string("cmd:") + kExtraCmds[i];
        AppendMenuW(pin, MF_STRING | (hasToken(tok) ? MF_CHECKED : MF_UNCHECKED), 200 + i, QuickTokenLabel(tok).c_str());
    }
    AppendMenuW(m, MF_POPUP, (UINT_PTR)pin, L"Pin another &command");
    AppendMenuW(m, MF_STRING, 20, L"Add &separator");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, 21, L"&Reset quick top bar");
    AppendMenuW(m, MF_STRING, 22, L"&Hide quick top bar");

    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, g.hwnd, nullptr);
    DestroyMenu(m);
    if (cmd == 10 && clickedTokenIndex > 0 && clickedTokenIndex < (int)tokens.size()) {
        std::swap(tokens[clickedTokenIndex], tokens[clickedTokenIndex - 1]);
        SaveQuickTokens(tokens);
    } else if (cmd == 11 && clickedTokenIndex >= 0 && clickedTokenIndex + 1 < (int)tokens.size()) {
        std::swap(tokens[clickedTokenIndex], tokens[clickedTokenIndex + 1]);
        SaveQuickTokens(tokens);
    } else if (cmd == 12 && clickedTokenIndex >= 0 && clickedTokenIndex < (int)tokens.size()) {
        tokens.erase(tokens.begin() + clickedTokenIndex);
        SaveQuickTokens(tokens);
    } else if (cmd >= 100 && cmd < 100 + (int)std::size(ui::kQuickBarWidgets)) {
        std::string id = ui::kQuickBarWidgets[cmd - 100].id;
        auto it = std::find(tokens.begin(), tokens.end(), id);
        if (it != tokens.end()) tokens.erase(it);
        else tokens.push_back(id);
        SaveQuickTokens(tokens);
    } else if (cmd >= 200 && cmd < 200 + (int)std::size(kExtraCmds)) {
        std::string tok = std::string("cmd:") + kExtraCmds[cmd - 200];
        auto it = std::find(tokens.begin(), tokens.end(), tok);
        if (it != tokens.end()) tokens.erase(it);
        else tokens.push_back(tok);
        SaveQuickTokens(tokens);
    } else if (cmd == 20) {
        tokens.push_back("|");
        SaveQuickTokens(tokens);
    } else if (cmd == 21) {
        g.quickBarItems.clear();
        IniDelete(L"Layout", L"QuickBarItems");
        InvalidateRect(g.hwnd, nullptr, FALSE);
    } else if (cmd == 22) {
        OnCommand(IDM_QUICKBAR_TOGGLE, 0, nullptr);
    }
}
void DrawChromePill(HDC dc, RECT rect, const std::wstring& label, int radius, bool active, bool hovered,
                    bool disabled = false, bool hasDot = false, Rgb dot = 0) {
    Rgb fill = disabled ? P().surface : (active ? P().accent : hovered ? P().hover : P().surface2);
    Rgb border = disabled ? P().border : (active ? P().accent : P().border);
    Rgb fg = disabled ? P().faint : (active ? TextOn(fill) : P().text);
    SetDCPenColor(dc, Ref(border));
    SetDCBrushColor(dc, Ref(fill));
    RoundRect(dc, rect.left, rect.top, rect.right, rect.bottom, radius, radius);
    if (hasDot) {
        int ds = S(8), dx = rect.left + S(7), dy = (rect.top + rect.bottom - ds) / 2;
        SetDCPenColor(dc, Ref(P().border));
        SetDCBrushColor(dc, Ref(dot));
        Ellipse(dc, dx, dy, dx + ds, dy + ds);
        rect.left += ds + S(4);
    }
    SetTextColor(dc, Ref(fg));
    DrawTextW(dc, label.c_str(), -1, &rect, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
}

void DrawChromeStrip(HDC dc, RECT r) {
    FillSolid(dc, r, Ref(P().surface));
    FillSolid(dc, {r.left, r.bottom - 1, r.right, r.bottom}, Ref(P().border));
}
}  // namespace

void SetQuickFilterRect(RECT r) { quickFilterRect = r; }

void PaintColumnBody(HDC dc) {
    colBodyItems.clear();
    if (g.size != ViewSize::Normal || !Side() || FoobarMode() || ApolloMode()) return;
    auto blendRgb = [](Rgb a, Rgb b, int pct) -> Rgb {
        auto ch = [&](int s) -> Rgb {
            int x = (int)((a >> s) & 0xFF), y = (int)((b >> s) & 0xFF);
            return (Rgb)(x + (y - x) * pct / 100) << s;
        };
        return ch(16) | ch(8) | ch(0);
    };
    auto draw = [&](RECT rc, const wchar_t* txt, COLORREF col, bool bold = false, bool right = false, bool center = false) {
        SelectObject(dc, bold ? g.fontBold : g.font);
        SetTextColor(dc, col);
        UINT align = center ? DT_CENTER : right ? DT_RIGHT : DT_LEFT;
        DrawTextW(dc, txt, -1, &rc, align | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    };
    auto drawMixPill = [&](int x, int y, int h) -> int {
        SelectObject(dc, g.font);
        SIZE ext{};
        GetTextExtentPoint32W(dc, L"MIX", 3, &ext);
        int pw = ext.cx + S(10), ph = std::min(h, S(16));
        RECT pr{x, y + (h - ph) / 2, x + pw, y + (h - ph) / 2 + ph};
        Rgb bg = g.playerSurface ? g.playerSurface : P().surface;
        FillSolid(dc, pr, Ref(blendRgb(bg, P().accent, 22)));
        SetTextColor(dc, Ref(blendRgb(P().accent, P().text, 35)));
        DrawTextW(dc, L"MIX", 3, &pr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        return pw;
    };
    if (IsRectEmpty(&colBodyRect)) return;
    SetBkMode(dc, TRANSPARENT);
    HGDIOBJ oldFont = SelectObject(dc, g.font);
    const RECT& r = colBodyRect;
    // The player column is invalidated without an erase, and the text here is transparent, so paint the
    // body's own background first: otherwise a changed line ("ends at" after a seek) lands on the old one.
    FillRect(dc, &r, PlayerBrush());
    FillSolid(dc, {r.left, r.top, r.right, r.top + 1}, Ref(P().border));
    int y = r.top + S(10), bottom = r.bottom;
    if (y + S(32) > bottom) {
        SelectObject(dc, oldFont);
        return;
    }
    auto labelOf = [](TrackId id) {
        if (!g_lib.Contains(id)) return std::wstring{};
        const Track& t = g_lib[id];
        return t.title ? g_lib.Str(t.title) : StemOf(g_lib.Str(t.file));
    };
    if (g.playing == kNone && !RadioPlaying()) {
        if (g.resumeTrack != kNone && g_lib.Contains(g.resumeTrack)) {
            draw({r.left, y, r.right, y + S(16)}, L"Resume last track", SubColor());
            y += S(18);
            RECT card{r.left, y, r.right, std::min<int>(bottom, y + S(44))};
            if (colBodyHover == 0) FillSolid(dc, card, Ref(P().hover));
            colBodyItems.push_back({card, -1, true, kNone});
            std::wstring title = labelOf(g.resumeTrack);
            std::wstring sub = g.resumePos > 0 ? L"Continue at " + FormatDuration(g.resumePos) : L"Click to play";
            draw({card.left + S(4), card.top + S(4), card.right - S(4), card.top + S(22)}, title.c_str(), TextColor(), true);
            draw({card.left + S(4), card.top + S(22), card.right - S(4), card.bottom - S(2)}, sub.c_str(), Ref(P().accent));
        } else {
            size_t count = 0;
            double secs = 0;
            for (TrackId id = 0; id < g_lib.Count(); ++id)
                if (g_lib[id].InLibrary()) { ++count; secs += g_lib[id].Duration(); }
            std::wstring sum = count ? std::to_wstring(count) + (count == 1 ? L" track" : L" tracks") + L" \x00B7 " + FormatDuration(secs)
                                     : L"No tracks in library";
            draw({r.left, y, r.right, y + S(18)}, sum.c_str(), SubColor());
            draw({r.left, y + S(20), r.right, y + S(38)}, L"Space to play \x00B7 Ctrl+K", Ref(P().faint));
        }
        SelectObject(dc, oldFont);
        return;
    }
    if (g.playing != kNone && !RadioPlaying() && g_lib.Contains(g.playing)) {
        const Track& pt = g_lib[g.playing];
        const double pos = g.engine.Position(), dur = CurrentDuration();
        const bool isMix = g.mixInfo && dur >= 3600.0;
        std::wstring spec = CodecBadgeText(g.playing);
        if (pt.sampleRate) {
            wchar_t rb[32] = {};
            swprintf_s(rb, L"%.1f kHz", pt.sampleRate / 1000.0);
            if (!spec.empty()) spec += L" \x00B7 ";
            spec += rb;
        }
        if (isMix || !spec.empty()) {
            int sx = r.left;
            if (isMix) sx += drawMixPill(sx, y, S(18)) + S(6);
            if (!spec.empty()) draw({sx, y, r.right, y + S(18)}, spec.c_str(), SubColor());
            y += S(21);
        }
        const auto& chapters = PlayingChapters();
        if (isMix && y + S(18) <= bottom) {
            std::wstring info = EndsAtText(pos, dur);
            if (!chapters.empty()) {
                std::wstring chText = std::to_wstring(chapters.size()) + (chapters.size() == 1 ? L" chapter" : L" chapters");
                info = info.empty() ? chText : info + L" \x00B7 " + chText;
            } else if (info.empty()) {
                info = FormatDuration(dur) + L" mix";
            }
            draw({r.left, y, r.right, y + S(16)}, info.c_str(), Ref(P().faint));
            y += S(20);
        }
        const int rowH = S(20);
        if (!chapters.empty() && y + S(18) + rowH <= bottom) {
            draw({r.left, y, r.right, y + S(16)}, L"Chapters", SubColor());
            y += S(18);
            int cur = -1;
            for (int i = 0; i < (int)chapters.size(); ++i)
                if (chapters[i].start <= pos + 0.5) cur = i;
            int visible = std::max(1, (bottom - y) / rowH);
            int first = cur >= 0 ? std::clamp(cur - visible / 2, 0, std::max(0, (int)chapters.size() - visible)) : 0;
            for (int i = first; i < (int)chapters.size() && y + rowH <= bottom; ++i) {
                RECT row{r.left, y, r.right, y + rowH};
                if (colBodyHover == (int)colBodyItems.size()) FillSolid(dc, row, Ref(P().hover));
                colBodyItems.push_back({row, chapters[i].start, false, kNone});
                std::wstring title = chapters[i].title.empty() ? L"Chapter " + std::to_wstring(i + 1) : FromUtf8(chapters[i].title);
                std::wstring ts = FormatDuration(chapters[i].start);
                int tsW = S(42);
                draw({row.left + S(3), row.top, std::max<int>(row.left + S(3), row.right - tsW - S(4)), row.bottom},
                     title.c_str(), i == cur ? Ref(P().accent) : TextColor(), i == cur);
                draw({row.right - tsW, row.top, row.right - S(2), row.bottom}, ts.c_str(), SubColor(), false, true);
                y += rowH;
            }
        } else if (!g.layout.upNext) {
            // Only show the compact Up next preview when the dedicated Up next side panel is closed.
            if (auto up = UpcomingTracks(); !up.empty() && y + S(18) + rowH <= bottom) {
                draw({r.left, y, r.right, y + S(16)}, L"Up next", SubColor());
                y += S(18);
                for (size_t i = 0; i < up.size() && i < 6 && y + rowH <= bottom; ++i) {
                    RECT row{r.left, y, r.right, y + rowH};
                    if (colBodyHover == (int)colBodyItems.size()) FillSolid(dc, row, Ref(P().hover));
                    colBodyItems.push_back({row, -1, false, up[i]});
                    std::wstring title = labelOf(up[i]);
                    draw({row.left + S(3), row.top, row.right - S(2), row.bottom}, title.c_str(), TextColor());
                    y += rowH;
                }
            }
        }
    }
    SelectObject(dc, oldFont);
}

// The details under a side-docked player say when a mix ends and which chapter is playing; both move
// with playback and seeks while nothing else repaints the column, so redraw it when either changes.
void ColumnBodyTick() {
    static std::wstring shown;
    std::wstring now;
    if (!IsRectEmpty(&colBodyRect) && g.playing != kNone && !RadioPlaying() && g_lib.Contains(g.playing)) {
        const double pos = g.engine.Position(), dur = CurrentDuration();
        if (g.mixInfo && dur >= 3600.0) now = EndsAtText(pos, dur);
        int cur = -1;
        const auto& chapters = PlayingChapters();
        for (int i = 0; i < (int)chapters.size(); ++i)
            if (chapters[i].start <= pos + 0.5) cur = i;
        now += L"|" + std::to_wstring(cur);
    }
    if (now == shown) return;
    shown = std::move(now);
    InvalidateColumnBody();
}

void InvalidateColumnBody() {
    if (g.hwnd && !IsRectEmpty(&colBodyRect)) InvalidateRect(g.hwnd, &colBodyRect, FALSE);
}

// The window's own paint under the controls: the dividers, the Layout Top Bar and the player's handle.
void PaintLayoutChrome(HDC dc) {
    PaintColumnBody(dc);
    const bool anyStrip = g.size == ViewSize::Normal &&
                          (g.layoutBar || g.quickBar || !IsRectEmpty(&quickFilterRect));
    if (anyStrip) {
        RECT rc;
        GetClientRect(g.hwnd, &rc);
        SetBkMode(dc, TRANSPARENT);
        HGDIOBJ oldFont = SelectObject(dc, g.font);
        HGDIOBJ oldPen = SelectObject(dc, GetStockObject(DC_PEN));
        HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(DC_BRUSH));
        if (g.layoutBar) {
            DrawChromeStrip(dc, {0, 0, rc.right, S(ui::kLayoutBarHeight)});
            for (const BarItem& item : BuildBarItems(rc.right))
                DrawChromePill(dc, item.rect, item.label, S(5), item.primary || item.active,
                               !item.disabled && item.id == barHover, item.disabled, item.hasDot, item.dot);
        }
        if (g.quickBar) {
            int top = QuickBarTop(), barH = S(ui::kQuickBarHeight);
            DrawChromeStrip(dc, {0, top, rc.right, top + barH});
            for (const QuickItem& item : BuildQuickItems(rc.right)) {
                if (item.separator) {
                    int mx = (item.rect.left + item.rect.right) / 2;
                    FillSolid(dc, {mx, item.rect.top, mx + std::max(1, S(1)), item.rect.bottom}, Ref(P().border));
                    continue;
                }
                const int hovKey = item.isMore ? -3 : item.isEdit ? -4 : item.tokenIndex;
                DrawChromePill(dc, item.rect, item.label, S(4), item.active, hovKey == quickHover);
            }
        }
        if (!IsRectEmpty(&quickFilterRect)) {
            DrawChromeStrip(dc, quickFilterRect);
            for (const FilterPill& pill : BuildFilterPills())
                DrawChromePill(dc, pill.rect, pill.label, S(10), pill.active, pill.index == quickFilterHover);
        }
        SelectObject(dc, oldBrush);
        SelectObject(dc, oldPen);
        SelectObject(dc, oldFont);
    }
    for (const RECT& d : g.dividers) FillSolid(dc, d, Ref(P().border));
    if (IsRectEmpty(&g.gripRect)) return;
    const RECT& r = g.gripRect;
    bool across = r.right - r.left > r.bottom - r.top;  // the column's handle lies across its head
    int dot = std::max(2, S(2)), step = dot + std::max(2, S(2)), cols = across ? 4 : 2, rows = across ? 2 : 3;
    int x = (r.left + r.right - (cols * step - (step - dot))) / 2, y = (r.top + r.bottom - (rows * step - (step - dot))) / 2;
    COLORREF c = Ref(drag.on ? P().accent : P().faint);
    for (int i = 0; i < cols; ++i)
        for (int j = 0; j < rows; ++j) FillSolid(dc, {x + i * step, y + j * step, x + i * step + dot, y + j * step + dot}, c);
}

// The handle's and Layout Top Bar's mouse messages (window coordinates).
bool LayoutMouse(UINT msg, LPARAM lp) {
    if (msg == WM_MOUSELEAVE) {
        barTracking = false;
        if (barHover || quickHover != -2 || quickFilterHover >= 0 || colBodyHover >= 0) {
            barHover = 0;
            quickHover = -2;
            quickFilterHover = -1;
            colBodyHover = -1;
            InvalidateRect(g.hwnd, nullptr, FALSE);
        }
        return false;
    }
    POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    if (msg == WM_MOUSEMOVE && g.size == ViewSize::Normal && !drag.on) {
        RECT rc;
        GetClientRect(g.hwnd, &rc);
        int nextF = -1, nextQuick = -2, nextBar = 0, nextCol = -1;
        const bool inCol = !IsRectEmpty(&colBodyRect) && PtInRect(&colBodyRect, pt);
        const bool inFilter = !IsRectEmpty(&quickFilterRect) && PtInRect(&quickFilterRect, pt);
        const int qTop = QuickBarTop(), qBot = qTop + S(ui::kQuickBarHeight);
        const bool inQuick = g.quickBar && pt.y >= qTop && pt.y < qBot;
        const int barH = S(ui::kLayoutBarHeight);
        const bool inBar = g.layoutBar && pt.y >= 0 && pt.y < barH;
        if ((inCol || inFilter || inQuick || inBar) && !barTracking) {
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, g.hwnd, 0};
            barTracking = TrackMouseEvent(&tme) != 0;
        }
        if (inCol) {
            for (int i = 0; i < (int)colBodyItems.size(); ++i)
                if (PtInRect(&colBodyItems[i].rect, pt)) { nextCol = i; break; }
        } else if (inFilter) {
            for (const FilterPill& pill : BuildFilterPills())
                if (PtInRect(&pill.rect, pt)) { nextF = pill.index; break; }
        } else if (inQuick) {
            for (const QuickItem& item : BuildQuickItems(rc.right)) {
                if (!item.separator && PtInRect(&item.rect, pt)) {
                    nextQuick = item.isMore ? -3 : item.isEdit ? -4 : item.tokenIndex;
                    break;
                }
            }
        } else if (inBar) {
            for (const BarItem& item : BuildBarItems(rc.right))
                if (!item.disabled && PtInRect(&item.rect, pt)) { nextBar = item.id; break; }
        }
        if (nextCol != colBodyHover) {
            colBodyHover = nextCol;
            if (!IsRectEmpty(&colBodyRect)) InvalidateRect(g.hwnd, &colBodyRect, FALSE);
        }
        if (nextF != quickFilterHover) {
            quickFilterHover = nextF;
            if (!IsRectEmpty(&quickFilterRect)) InvalidateRect(g.hwnd, &quickFilterRect, FALSE);
        }
        if (nextQuick != quickHover) {
            quickHover = nextQuick;
            RECT bar{0, qTop, rc.right, qBot};
            InvalidateRect(g.hwnd, &bar, FALSE);
        }
        if (nextBar != barHover) {
            barHover = nextBar;
            RECT bar{0, 0, rc.right, barH};
            InvalidateRect(g.hwnd, &bar, FALSE);
        }
        if (inCol || inFilter || inQuick || inBar) return true;
    }
    if (g.size == ViewSize::Normal && !IsRectEmpty(&colBodyRect) && !drag.on &&
        msg == WM_LBUTTONDOWN && PtInRect(&colBodyRect, pt)) {
        for (const ColBodyItem& item : colBodyItems) {
            if (PtInRect(&item.rect, pt)) {
                if (item.resume) Resume();
                else if (item.seekTo >= 0) RequestSeek(item.seekTo);
                else if (item.track != kNone) {
                    std::vector<TrackId> now = UpcomingTracks();
                    auto at = std::find(now.begin(), now.end(), item.track);
                    if (at != now.end() && (size_t)(at - now.begin()) < g.queue.size() &&
                        g.queue[at - now.begin()] == *at) {
                        PlayQueued((int)(at - now.begin()));
                    } else if (g.playingPl >= 0 && g.playingPl < (int)g.playlists.size()) {
                        const auto& items = g.playlists[g.playingPl].items;
                        auto in = std::find(items.begin(), items.end(), item.track);
                        if (in != items.end()) PlayTrack(g.playingPl, (int)(in - items.begin()), true);
                    }
                }
                return true;
            }
        }
        return true;
    }
    if (g.size == ViewSize::Normal && !IsRectEmpty(&quickFilterRect) && !drag.on &&
        msg == WM_LBUTTONDOWN && PtInRect(&quickFilterRect, pt)) {
        for (const FilterPill& pill : BuildFilterPills()) {
            if (PtInRect(&pill.rect, pt)) {
                OnCommand(IDM_QUICK_FILTER_BASE + pill.index, 0, nullptr);
                return true;
            }
        }
        return true;
    }
    if (g.size == ViewSize::Normal && g.quickBar && !drag.on &&
        (msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN)) {
        RECT rc;
        GetClientRect(g.hwnd, &rc);
        int qTop = QuickBarTop(), qBot = qTop + S(ui::kQuickBarHeight);
        if (pt.y >= qTop && pt.y < qBot) {
            POINT screenPt = pt;
            ClientToScreen(g.hwnd, &screenPt);
            std::vector<QuickItem> ov;
            for (const QuickItem& item : BuildQuickItems(rc.right, &ov)) {
                if (!PtInRect(&item.rect, pt)) continue;
                if (msg == WM_RBUTTONDOWN || item.isEdit) {
                    ShowQuickCustomizeMenu(screenPt, item.isEdit || item.isMore ? -1 : item.tokenIndex);
                    return true;
                }
                if (item.isMore) {
                    HMENU m = CreatePopupMenu();
                    for (size_t i = 0; i < ov.size(); ++i)
                        AppendMenuW(m, MF_STRING | (ov[i].active ? MF_CHECKED : 0), 600 + (UINT)i, ov[i].label.c_str());
                    POINT pop{item.rect.left, item.rect.bottom};
                    ClientToScreen(g.hwnd, &pop);
                    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pop.x, pop.y, 0, g.hwnd, nullptr);
                    DestroyMenu(m);
                    if (cmd >= 600 && cmd < 600 + (int)ov.size()) RunQuickToken(ov[cmd - 600].token);
                    return true;
                }
                if (!item.separator) {
                    RunQuickToken(item.token);
                    RECT bar{0, qTop, rc.right, qBot};
                    InvalidateRect(g.hwnd, &bar, FALSE);
                }
                return true;
            }
            if (msg == WM_RBUTTONDOWN) ShowQuickCustomizeMenu(screenPt, -1);
            return true;
        }
    }
    if (g.size == ViewSize::Normal && g.layoutBar && !drag.on && msg == WM_LBUTTONDOWN) {
        RECT rc;
        GetClientRect(g.hwnd, &rc);
        int barH = S(ui::kLayoutBarHeight);
        if (pt.y >= 0 && pt.y < barH) {
            for (const BarItem& item : BuildBarItems(rc.right)) {
                if (!item.disabled && PtInRect(&item.rect, pt)) {
                    RunBarItem(item);
                    return true;
                }
            }
            return true;
        }
    }
    switch (msg) {
        case WM_LBUTTONDOWN:
            if (g.size != ViewSize::Normal || !PtInRect(&g.gripRect, pt)) return false;
            drag = {};
            drag.on = true;
            drag.start = pt;
            drag.target = g.layout.player;
            SetCapture(g.hwnd);
            InvalidateRect(g.hwnd, &g.gripRect, FALSE);
            return true;
        case WM_MOUSEMOVE:
            if (!drag.on) return false;
            if (!drag.moved && std::abs(pt.x - drag.start.x) + std::abs(pt.y - drag.start.y) < S(6)) return true;
            if (!drag.moved) {
                drag.moved = true;
                RegisterAppClass(kPreviewClass, PreviewProc, 0, false);
                drag.preview = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST,
                                               kPreviewClass, L"", WS_POPUP, 0, 0, 0, 0, g.hwnd, nullptr, g.inst, nullptr);
                if (drag.preview) SetLayeredWindowAttributes(drag.preview, 0, 80, LWA_ALPHA);
                drag.target = Dock::Count;  // forces the first placement below
            }
            if (Dock d = DockAt(pt); d != drag.target) {
                drag.target = d;
                RECT r = PreviewRect(d);
                if (drag.preview)
                    SetWindowPos(drag.preview, HWND_TOPMOST, r.left, r.top, r.right - r.left, r.bottom - r.top,
                                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
            }
            return true;
        case WM_LBUTTONUP:
        case WM_CAPTURECHANGED: {
            if (!drag.on) return false;
            bool released = msg == WM_LBUTTONUP, moved = drag.moved;
            Dock target = drag.target;
            EndDrag();  // before ReleaseCapture: its WM_CAPTURECHANGED must find the drag over
            if (released) ReleaseCapture();
            InvalidateRect(g.hwnd, &g.gripRect, FALSE);
            if (!released) return true;
            if (!moved) {
                POINT at{g.gripRect.left, g.gripRect.bottom};
                ClientToScreen(g.hwnd, &at);
                ShowLayoutMenu(at);
            } else if (target != g.layout.player && target < Dock::Count) {
                g.defaultLayout.player = g.layout.player = target;
                ApplyMainLayout();
            }
            return true;
        }
    }
    return false;
}

bool LayoutSetCursor(POINT pt) {
    if (g.size == ViewSize::Normal && !IsRectEmpty(&colBodyRect) && !drag.on && PtInRect(&colBodyRect, pt)) {
        for (const ColBodyItem& item : colBodyItems) {
            if (PtInRect(&item.rect, pt)) {
                SetCursor(LoadCursorW(nullptr, IDC_HAND));
                return true;
            }
        }
    }
    if (g.size == ViewSize::Normal && !IsRectEmpty(&quickFilterRect) && !drag.on && PtInRect(&quickFilterRect, pt)) {
        for (const FilterPill& pill : BuildFilterPills()) {
            if (PtInRect(&pill.rect, pt)) {
                SetCursor(LoadCursorW(nullptr, IDC_HAND));
                return true;
            }
        }
    }
    if (g.size == ViewSize::Normal && g.quickBar && !drag.on && pt.y >= QuickBarTop() &&
        pt.y < QuickBarTop() + S(ui::kQuickBarHeight)) {
        RECT rc;
        GetClientRect(g.hwnd, &rc);
        for (const QuickItem& item : BuildQuickItems(rc.right)) {
            if (!item.separator && PtInRect(&item.rect, pt)) {
                SetCursor(LoadCursorW(nullptr, IDC_HAND));
                return true;
            }
        }
    }
    if (g.size == ViewSize::Normal && g.layoutBar && !drag.on && pt.y >= 0 && pt.y < S(ui::kLayoutBarHeight)) {
        RECT rc;
        GetClientRect(g.hwnd, &rc);
        for (const BarItem& item : BuildBarItems(rc.right)) {
            if (!item.disabled && PtInRect(&item.rect, pt)) {
                SetCursor(LoadCursorW(nullptr, IDC_HAND));
                return true;
            }
        }
    }
    if (g.size != ViewSize::Normal || (!drag.on && !PtInRect(&g.gripRect, pt))) return false;
    SetCursor(LoadCursorW(nullptr, IDC_SIZEALL));
    return true;
}

namespace {

// Start from a preset: the built-in ones, the packs', then the ones you saved, and Reset the layout.
HMENU PresetsMenu() {
    HMENU presets = CreatePopupMenu();
    for (int i = 0; i < kPresetCount; ++i) AppendMenuW(presets, MF_STRING, IDM_LAYOUT_PRESET_BASE + i, ui::kLayoutPresets[i].name);
    auto packs = PackPresetsInMenu();
    if (!packs.empty()) AppendMenuW(presets, MF_SEPARATOR, 0, nullptr);
    for (size_t i = 0; i < packs.size(); ++i)
        AppendMenuW(presets, MF_STRING, IDM_LAYOUT_PRESET_BASE + kPresetCount + i, packs[i]->name.c_str());
    // Your own, each with its number as its access key.
    HMENU forget = CreatePopupMenu();
    bool any = false;
    MainLayout saved;
    for (int i = 0; i < ui::kSavedLayouts; ++i) {
        if (!SavedLayout(i, saved)) continue;
        if (!any) AppendMenuW(presets, MF_SEPARATOR, 0, nullptr);
        any = true;
        std::wstring name = L"&" + std::to_wstring(i + 1) + L"  " + SavedName(i);
        AppendMenuW(presets, MF_STRING, IDM_LAYOUT_SAVED_BASE + i, name.c_str());
        AppendMenuW(forget, MF_STRING, IDM_LAYOUT_FORGET_BASE + i, name.c_str());
    }
    AppendMenuW(presets, MF_SEPARATOR, 0, nullptr);
    if (any) AppendMenuW(presets, MF_POPUP, (UINT_PTR)forget, L"&Forget a saved layout");
    else DestroyMenu(forget);
    // The classic preset again, by the name people look for.
    AppendMenuW(presets, MF_STRING, IDM_LAYOUT_PRESET_BASE, L"&Reset the layout");
    return presets;
}

// Show: every part the normal window can hide, with the Library's own toggles in its group.
HMENU PartsMenu() {
    HMENU m = CreatePopupMenu();
    for (int i = 0; i < kPartCount; ++i) {
        AppendMenuW(m, MF_STRING, IDM_LAYOUT_PART_BASE + i, kLayoutParts[i].name);
        // The column browser and the lyrics after the view buttons, and which side the side panels
        // take after Up next.
        if (kLayoutParts[i].on == &MainLayout::views) {
            AppendMenuW(m, MF_STRING, IDC_VIEW4, L"Column b&rowser");
            AppendMenuW(m, MF_STRING, IDM_LYRICS, L"L&yrics panel\tCtrl+L");
        }
        if (kLayoutParts[i].on == &MainLayout::upNext) AppendMenuW(m, MF_STRING, IDM_LAYOUT_PANELS_LEFT, L"Side panels on the l&eft");
        if (kLayoutParts[i].separatorAfter) AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    }
    return m;
}

// The menu bar's Layout menu, and the right-click menu of the player. Start from a preset or from a
// blank canvas, then dock the player, size the waveform and show each part you want; Save this layout
// keeps the result among the presets. The window's other arrangements follow: Up next, the window's
// size, Big mode's panels and the mini player. The checks come from UpdateLayoutMenu.
void FillLayoutMenu(HMENU m, bool playerMenu = false) {
    HMENU tools = m;
    if (playerMenu) {
        tools = CreatePopupMenu();
        AppendMenuW(m, MF_POPUP, (UINT_PTR)tools, L"Layout &tools");
    }
    AppendMenuW(tools, MF_STRING, IDM_LAYOUT_BAR, L"&Customize layout bar");
    AppendMenuW(tools, MF_STRING, IDM_QUICKBAR_TOGGLE, L"&Quick top bar");
    AppendMenuW(tools, MF_STRING, IDM_QUICKBAR_EDIT, L"Customize quick &top bar...");
    AppendMenuW(tools, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(tools, MF_POPUP, (UINT_PTR)PresetsMenu(), L"Start from a &preset");
    AppendMenuW(tools, MF_STRING, IDM_LAYOUT_BLANK, L"Start from a &blank canvas");
    AppendMenuW(tools, MF_STRING, IDM_LAYOUT_SAVE, L"Sa&ve this layout");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    HMENU dock = CreatePopupMenu();
    const wchar_t* docks[] = {L"At the &top", L"At the &bottom", L"On the &left", L"On the &right"};
    for (int i = 0; i < (int)Dock::Count; ++i) AppendMenuW(dock, MF_STRING, IDM_LAYOUT_DOCK_BASE + i, docks[i]);
    AppendMenuW(m, MF_POPUP, (UINT_PTR)dock, L"P&layer position");
    HMENU wave = CreatePopupMenu();
    const wchar_t* sizes[] = {L"&Slim", L"&Medium", L"&Tall"};
    if (Side()) {
        for (int i = 0; i < 3; ++i) AppendMenuW(wave, MF_STRING, IDM_LAYOUT_WAVE_BASE + i, sizes[i]);
    } else AppendMenuW(wave, MF_STRING, IDM_LAYOUT_WAVE_SIZE, L"&Size...");
    AppendMenuW(wave, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(wave, MF_STRING, IDM_LAYOUT_WAVE_ROW, L"On a line of its &own");
    AppendMenuW(wave, MF_STRING, IDM_LAYOUT_SIDE_VERTICAL, L"&Vertical in side column");
    AppendWaveLookMenu(wave);
    AppendMenuW(m, MF_POPUP, (UINT_PTR)wave, L"Wave&form");
    AppendMenuW(m, MF_POPUP, (UINT_PTR)PartsMenu(), L"&Show");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, IDM_QUEUE_SHOW, L"&Up next\tCtrl+Shift+Q");
    HMENU windowSizes = CreatePopupMenu();
    const wchar_t* sizeNames[] = {L"&Compact", L"&Normal", L"Big mode &plus", L"&Big mode"};
    for (int i = 0; i < (int)ViewSize::Count; ++i) AppendMenuW(windowSizes, MF_STRING, IDM_SIZE_BASE + i, sizeNames[i]);
    AppendMenuW(windowSizes, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(windowSizes, MF_STRING, IDM_SMALLER, L"S&maller\tCtrl+-");
    AppendMenuW(windowSizes, MF_STRING, IDM_LARGER, L"&Larger\tCtrl+=");
    AppendMenuW(m, MF_POPUP, (UINT_PTR)windowSizes, L"Window si&ze");
    HMENU panels = CreatePopupMenu();
    const wchar_t* panelNames[] = {L"&Library", L"&Now playing", L"&Up next"};
    for (int i = 0; i < kPanelCount; ++i) AppendMenuW(panels, MF_STRING, IDM_PANEL_BASE + i, panelNames[i]);
    AppendMenuW(panels, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(panels, MF_STRING, IDM_PANELS_RESET, L"&Reset the layout");
    AppendMenuW(m, MF_POPUP, (UINT_PTR)panels, L"Big mo&de panels");
    AppendMenuW(m, MF_STRING, IDM_MINI_PLAYER, L"&Mini player\tCtrl+Shift+M");
}

}  // namespace

HMENU LayoutMenu() {
    HMENU m = CreatePopupMenu();
    FillLayoutMenu(m);
    return m;
}

// The menu bar keeps its Layout menu between openings, but what it lists follows the layout (the
// waveform's sizes on a side, the layouts you saved), so it is filled again each time it opens.
void RefreshLayoutPopup(HMENU popup) {
    HMENU bar = MainMenuBar();
    if (!bar || !popup || GetSubMenu(bar, ui::kLayoutMenu) != popup) return;
    while (GetMenuItemCount(popup) > 0) DeleteMenu(popup, 0, MF_BYPOSITION);
    FillLayoutMenu(popup);
    ApplyShortcutLabels(popup);
}

void UpdateLayoutMenu(HMENU m) {
    const MainLayout& l = g.layout;
    CheckMenuRadioItem(m, IDM_LAYOUT_DOCK_BASE, IDM_LAYOUT_DOCK_BASE + (int)Dock::Count - 1,
                       IDM_LAYOUT_DOCK_BASE + (int)l.player, MF_BYCOMMAND);
    if (Side()) CheckMenuRadioItem(m, IDM_LAYOUT_WAVE_BASE, IDM_LAYOUT_WAVE_BASE + 2,
                                  IDM_LAYOUT_WAVE_BASE + l.waveSize, MF_BYCOMMAND);
    auto check = [&](UINT id, bool on) { CheckMenuItem(m, id, MF_BYCOMMAND | (on ? MF_CHECKED : MF_UNCHECKED)); };
    auto enable = [&](UINT id, bool on) { EnableMenuItem(m, id, MF_BYCOMMAND | (on ? MF_ENABLED : MF_GRAYED)); };
    check(IDM_LAYOUT_BAR, g.layoutBar);
    check(IDM_QUICKBAR_TOGGLE, g.quickBar);
    check(IDM_LAYOUT_WAVE_ROW, l.waveOwnRow);
    check(IDM_LAYOUT_SIDE_VERTICAL, g.sideVerticalWave);
    UpdateWaveLookMenu(m);
    check(IDM_LAYOUT_PANELS_LEFT, l.panelsLeft);
    check(IDC_VIEW4, g.browserVisible);
    for (int i = 0; i < kPartCount; ++i) check(IDM_LAYOUT_PART_BASE + i, l.*kLayoutParts[i].on);
    // Items that only mean something in some arrangements are grayed rather than hidden.
    enable(IDM_LAYOUT_WAVE_ROW, !Side() && l.wave);
    enable(IDM_LAYOUT_SIDE_VERTICAL, Side() && l.wave);
    auto partId = [](bool MainLayout::*on) {
        int i = 0;
        while (i < kPartCount && kLayoutParts[i].on != on) ++i;
        return (UINT)(IDM_LAYOUT_PART_BASE + i);
    };
    enable(partId(&MainLayout::largeCover), !Side() && l.nowPlaying);  // the column's cover is always large
    enable(partId(&MainLayout::points), l.nowPlaying);                 // the chip sits with Now playing
    enable(IDC_VIEW4, LibraryActive());
    // The start the window's layout still is, if any: a preset, the blank canvas or one of yours.
    int preset = -1;
    for (int i = 0; i < kPresetCount && preset < 0; ++i)
        if (PresetLayouts()[i] == l) preset = i;
    auto packs = PackPresetsInMenu();
    for (size_t i = 0; i < packs.size() && preset < 0; ++i)
        if (LayoutOfPack(packs[i]->values) == l) preset = kPresetCount + (int)i;
    for (int i = 0; i < kPresetCount + (int)packs.size(); ++i) check(IDM_LAYOUT_PRESET_BASE + i, i == preset);
    const bool blank = l == BlankCanvas();
    check(IDM_LAYOUT_BLANK, blank);
    int mine = -1;
    MainLayout saved;
    for (int i = 0; i < ui::kSavedLayouts; ++i) {
        bool qb = false, hasQ = false;
        std::string qi;
        bool same = mine < 0 && preset < 0 && !blank && SavedLayout(i, saved, &qb, &qi, &hasQ) && saved == l &&
                    (!hasQ || (qb == g.quickBar && qi == g.quickBarItems));
        if (same) mine = i;
        check(IDM_LAYOUT_SAVED_BASE + i, same);
    }
    // Saving is for a layout of your own, not one the menu already starts from.
    enable(IDM_LAYOUT_SAVE, preset < 0 && !blank && mine < 0);
}

// OnCommand's share: true when `id` was a layout command.
bool LayoutCommand(int id) {
    if (id == IDM_LAYOUT_WAVE_SIZE) { ShowPreferences("view.band_wave_size"); return true; }
    MainLayout& l = g.layout;
    MainLayout& savedLayout = g.defaultLayout;
    if (id >= IDM_LAYOUT_DOCK_BASE && id < IDM_LAYOUT_DOCK_BASE + (int)Dock::Count) {
        savedLayout.player = l.player = (Dock)(id - IDM_LAYOUT_DOCK_BASE);
    } else if (id >= IDM_LAYOUT_WAVE_BASE && id <= IDM_LAYOUT_WAVE_BASE + 2) {
        savedLayout.waveSize = l.waveSize = (uint8_t)(id - IDM_LAYOUT_WAVE_BASE);
    } else if (id == IDM_LAYOUT_WAVE_ROW) {
        savedLayout.waveOwnRow = l.waveOwnRow = !l.waveOwnRow;
    } else if (id == IDM_LAYOUT_SIDE_VERTICAL) {
        g.sideVerticalWave = !g.sideVerticalWave;
        IniWrite(L"Window", L"SideVerticalWave", g.sideVerticalWave ? L"1" : L"0");
        ApplyMainLayout();
        WaveformTrackChanged(true);
        WaveformTick();
        return true;
    } else if (id == IDM_LAYOUT_PANELS_LEFT) {
        savedLayout.panelsLeft = l.panelsLeft = !l.panelsLeft;
    } else if (id >= IDM_LAYOUT_PART_BASE && id < IDM_LAYOUT_PART_BASE + kPartCount) {
        bool& on = l.*kLayoutParts[id - IDM_LAYOUT_PART_BASE].on;
        savedLayout.*kLayoutParts[id - IDM_LAYOUT_PART_BASE].on = on = !on;
        if (&on == &l.menuBar && !on) ShowMessage(L"Menu bar hidden. Press Alt, or right-click the player, for the menus.");
    } else if (id >= IDM_LAYOUT_PRESET_BASE && id < IDM_LAYOUT_PRESET_BASE + kPresetCount) {
        savedLayout = l = PresetLayouts()[id - IDM_LAYOUT_PRESET_BASE];
    } else if (id >= IDM_LAYOUT_PRESET_BASE + kPresetCount && id < IDM_LAYOUT_PRESET_BASE + kMaxPresets) {
        auto packs = PackPresetsInMenu();
        size_t i = id - IDM_LAYOUT_PRESET_BASE - kPresetCount;
        if (i >= packs.size()) return true;
        savedLayout = l = LayoutOfPack(packs[i]->values);
    } else if (id == IDM_LAYOUT_BLANK) {
        savedLayout = l = BlankCanvas();
        ShowMessage(L"A blank canvas. Add the parts you want from Layout > Show.");
    } else if (id == IDM_LAYOUT_SAVE) {
        int slot = -1;
        MainLayout saved;
        for (int i = 0; i < ui::kSavedLayouts && slot < 0; ++i)
            if (!SavedLayout(i, saved)) slot = i;
        if (slot < 0) {
            ShowMessage(L"Eight layouts are saved. Forget one under Layout > Start from a preset first.");
            return true;
        }
        std::wstring name = AutoWorkspaceName(l, slot);
        std::wstring text = L"name = " + name + L"\n" + LayoutIniText(l);
        std::replace(text.begin(), text.end(), L'\n', L';');
        if (IniWrite(L"Layout", SavedKey(slot).c_str(), text))
            ShowMessage(L"\"" + name + L"\" saved. It is under Layout > Start from a preset.");
        return true;
    } else if (id >= IDM_LAYOUT_SAVED_BASE && id < IDM_LAYOUT_SAVED_BASE + ui::kSavedLayouts) {
        MainLayout saved;
        bool qb = g.quickBar, hasQ = false;
        std::string qi = g.quickBarItems;
        if (!SavedLayout(id - IDM_LAYOUT_SAVED_BASE, saved, &qb, &qi, &hasQ)) return true;
        savedLayout = l = saved;
        if (hasQ) {
            g.quickBar = qb;
            g.quickBarItems = qi;
            IniWrite(L"Layout", L"QuickBar", g.quickBar ? L"1" : L"0");
            if (g.quickBarItems.empty()) IniDelete(L"Layout", L"QuickBarItems");
            else IniWrite(L"Layout", L"QuickBarItems", FromUtf8(g.quickBarItems));
        }
    } else if (id >= IDM_LAYOUT_FORGET_BASE && id < IDM_LAYOUT_FORGET_BASE + ui::kSavedLayouts) {
        std::wstring name = SavedName(id - IDM_LAYOUT_FORGET_BASE);
        IniDelete(L"Layout", SavedKey(id - IDM_LAYOUT_FORGET_BASE).c_str());
        ShowMessage(L"\"" + name + L"\" forgotten. The window keeps the layout it has.");
        return true;
    } else if (id == IDM_LAYOUT_BAR) {
        if (g.size != ViewSize::Normal) OnCommand(IDM_SIZE_BASE + (int)ViewSize::Normal, 0, nullptr);
        g.layoutBar = !g.layoutBar;
        IniWrite(L"Layout", L"LayoutBar", g.layoutBar ? L"1" : L"0");
        Layout();
        InvalidateRect(g.hwnd, nullptr, TRUE);
        return true;
    } else if (id == IDM_QUICKBAR_TOGGLE) {
        if (g.size != ViewSize::Normal) OnCommand(IDM_SIZE_BASE + (int)ViewSize::Normal, 0, nullptr);
        g.quickBar = !g.quickBar;
        IniWrite(L"Layout", L"QuickBar", g.quickBar ? L"1" : L"0");
        Layout();
        InvalidateRect(g.hwnd, nullptr, TRUE);
        return true;
    } else if (id == IDM_QUICKBAR_EDIT) {
        if (g.size != ViewSize::Normal) OnCommand(IDM_SIZE_BASE + (int)ViewSize::Normal, 0, nullptr);
        if (!g.quickBar) {
            g.quickBar = true;
            IniWrite(L"Layout", L"QuickBar", L"1");
            Layout();
            InvalidateRect(g.hwnd, nullptr, TRUE);
        }
        POINT pt{S(16), QuickBarTop() + S(ui::kQuickBarHeight)};
        ClientToScreen(g.hwnd, &pt);
        ShowQuickCustomizeMenu(pt, -1);
        return true;
    } else if (id == IDM_LAYOUT_KEEP_DEFAULT) {
        SaveStartupDefaults(CaptureStartupPreferences(), kDefaultLayout);
        ShowMessage(L"Layout saved as your startup default.");
        InvalidateRect(g.hwnd, nullptr, FALSE);
        return true;
    } else if (id == IDM_LAYOUT_MENUS) {
        POINT pt;
        GetCursorPos(&pt);
        ShowCompactMenu(pt);
        return true;
    } else {
        return false;
    }
    ApplyMainLayout();
    return true;
}

// The right-click menu of the normal window's player and its now playing line: the layout, and the
// menu bar's menus too while the bar is hidden.
void ShowLayoutMenu(POINT pt) {
    if (pt.x == -1 && pt.y == -1) GetCursorPos(&pt);
    HMENU m = CreatePopupMenu();
#ifdef CORDINAL_LITE
    FillLayoutMenu(m);
#else
    FillLayoutMenu(m, true);
#endif
    if (!GetMenu(g.hwnd)) {
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(m, MF_STRING, IDM_LAYOUT_MENUS, L"Player me&nus...\tAlt");
    }
    UpdateLayoutMenu(m);
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, g.hwnd, nullptr);
    DestroyMenu(m);
    if (cmd) OnCommand(cmd, 0, nullptr);
}

}  // namespace app
