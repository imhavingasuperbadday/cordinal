// The Linux Spotify-style shell (ThemeMode::Spotify; app_spotify.cpp on Windows): black outer
// chrome with a "Your Library" rail, a top bar with back/forward/home, search and downloads, the
// active list or cover view in a charcoal panel, optional Lyrics / Up next panels on the right, and
// the player bar along the bottom.
#include "ui_internal.h"

#include "panels.h"
#include "search_online_ui.h"
#include "shelf_ui.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace lx {
namespace {

struct NavEntry {
    int tab = 0;
    LibraryMode mode = LibraryMode::Albums;
    std::wstring search;
};

struct RailItem {
    int kind = 0;  // 0: library view, 1: playlist/folder tab
    int arg = 0;
    std::wstring name;
    int tint = 0;
    bool folder = false, autoList = false;
};

struct SpotifyState {
    Rect topBar, railFrame, mainFrame, bottomBar, upNextFrame, lyricsFrame;
    Rect railBody, railHeader, btnAdd;
    Rect btnBack, btnFwd, btnHome, searchFrame, search, btnBrowse, btnDownloads;
    Rect heart, btnLyrics, btnQueue;
    int railScroll = 0, railFirst = 0, railVisible = 1, railCount = 0;
    std::vector<NavEntry> history;
    int histPos = -1;
    bool initialized = false;
};

SpotifyState st;

int LibraryTab() {
    for (int i = 0; i < (int)g.playlists.size(); ++i)
        if (g.playlists[i].kind == PlaylistKind::Library) return i;
    return 0;
}

int TintForName(const std::wstring& name) {
    uint32_t h = 2166136261u;
    for (wchar_t c : name) h = (h ^ (uint32_t)towlower(c)) * 16777619u;
    return (int)(h % 5);
}

std::vector<RailItem> BuildRail() {
    std::vector<RailItem> rows;
    rows.push_back({0, (int)LibraryMode::Tracks, L"Songs", 0, false, false});
    rows.push_back({0, (int)LibraryMode::Albums, L"Albums", 1, false, false});
    rows.push_back({0, (int)LibraryMode::Artists, L"Artists", 2, false, false});
    const int lib = LibraryTab();
    for (int i = 0; i < (int)g.playlists.size(); ++i) {
        if (i == lib || g.playlists[i].kind == PlaylistKind::Library) continue;
        const Playlist& pl = g.playlists[i];
        const int tint = pl.Folder() ? pl.rules[7] - '0' : TintForName(pl.name);
        rows.push_back({1, i, pl.name, tint, pl.Folder(), pl.kind == PlaylistKind::Auto});
    }
    return rows;
}

int RevealRename(const std::vector<RailItem>& rows, int first, int visible) {
    if (g_renameIndex < 0) return first;
    int row = -1;
    for (int i = 0; i < (int)rows.size(); ++i)
        if (rows[i].kind == 1 && rows[i].arg == g_renameIndex) { row = i; break; }
    if (row < 0 || visible <= 0) return first;
    if (row < first) first = row;
    else if (row >= first + visible) first = row - visible + 1;
    return std::clamp(first, 0, std::max(0, (int)rows.size() - visible));
}

bool SameNav(const NavEntry& a, const NavEntry& b) {
    return a.tab == b.tab && a.mode == b.mode && a.search == b.search;
}

NavEntry CurrentNav() { return {g.active, g.settings.libraryMode, g.search}; }

void EnsureHistory() {
    if (st.initialized) return;
    st.initialized = true;
    st.history = {CurrentNav()};
    st.histPos = 0;
}

void PushCurrentNav() {
    EnsureHistory();
    if (st.histPos >= 0 && st.histPos < (int)st.history.size() && SameNav(st.history[(size_t)st.histPos], CurrentNav()))
        return;
    if (st.histPos >= 0 && st.histPos + 1 < (int)st.history.size())
        st.history.resize((size_t)st.histPos + 1);
    st.history.push_back(CurrentNav());
    st.histPos = (int)st.history.size() - 1;
    if (st.history.size() > 64) {
        st.history.erase(st.history.begin());
        st.histPos = std::max(0, st.histPos - 1);
    }
}

void ApplyNav(const NavEntry& entry) {
    const int tab = g.playlists.empty() ? 0 : std::clamp(entry.tab, 0, (int)g.playlists.size() - 1);
    if (g.active != tab) SetActiveTab(tab);
    if (g.settings.libraryMode != entry.mode) SetLibraryMode(entry.mode);
    if (g.search != entry.search) {
        g.search = entry.search;
        RebuildRows();
        UpdateLinuxSearchSuggest();
    }
    g.redraw = true;
}

void NavigateTab(int tab) {
    if (tab < 0 || tab >= (int)g.playlists.size()) return;
    PushCurrentNav();
    if (g.active != tab) SetActiveTab(tab);
    PushCurrentNav();
}

void NavigateLibrary(LibraryMode mode) {
    PushCurrentNav();
    const int lib = LibraryTab();
    if (g.active != lib) SetActiveTab(lib);
    if (g.settings.libraryMode != mode) SetLibraryMode(mode);
    else RebuildRows();
    PushCurrentNav();
}

void GoBack() {
    EnsureHistory();
    if (!st.history.empty() && !SameNav(st.history[(size_t)st.histPos], CurrentNav())) PushCurrentNav();
    if (st.histPos <= 0) return;
    --st.histPos;
    ApplyNav(st.history[(size_t)st.histPos]);
}

void GoForward() {
    EnsureHistory();
    if (st.history.empty() || !SameNav(st.history[(size_t)st.histPos], CurrentNav())) return;
    if (st.histPos + 1 >= (int)st.history.size()) return;
    ++st.histPos;
    ApplyNav(st.history[(size_t)st.histPos]);
}

void GoHome() {
    PushCurrentNav();
    const int lib = LibraryTab();
    if (!g.search.empty()) g.search.clear();
    if (g.active != lib) SetActiveTab(lib);
    if (g.settings.libraryMode != LibraryMode::Albums) SetLibraryMode(LibraryMode::Albums);
    else RebuildRows();
    PushCurrentNav();
}

void DrawNaiveHouse(const Rect& r, uint32_t color) {
    const float cx = r.x + r.w / 2, top = r.y + S(10);
    Polygon({{cx, top}, {r.x + S(9), top + S(8)}, {r.x + S(13), top + S(11)},
             {cx, top + S(5)}, {r.R() - S(13), top + S(11)}, {r.R() - S(9), top + S(8)}}, color);
    Fill({cx - S(6), top + S(10), S(12), S(10)}, color);
    Fill({cx - S(2), top + S(14), S(4), S(6)}, color);
}

void DrawChevron(const Rect& r, bool left, uint32_t color) {
    const float cx = r.x + r.w / 2, cy = r.y + r.h / 2, s = S(5);
    const float d = left ? -s * 0.5f : s * 0.5f;
    ThickLine(cx + d, cy - s, cx - d, cy, std::max(1.0f, S(2)), color);
    ThickLine(cx - d, cy, cx + d, cy + s, std::max(1.0f, S(2)), color);
}

void DrawMagnifier(const Rect& r, uint32_t color, uint32_t inner) {
    const float cx = r.x + S(18), cy = r.y + r.h / 2 - S(1);
    Circle(cx, cy, S(5.5f), color);
    Circle(cx, cy, S(3.7f), inner);
    ThickLine(cx + S(4), cy + S(4), cx + S(8), cy + S(8), std::max(1.0f, S(1.5f)), color);
}

void DrawBrowseGrid(const Rect& r, uint32_t color) {
    const float s = S(3), gap = S(2);
    const float x = std::round(r.x + (r.w - (2 * s + gap)) / 2);
    const float y = std::round(r.y + (r.h - (2 * s + gap)) / 2);
    for (int i = 0; i < 2; ++i)
        for (int j = 0; j < 2; ++j) FillRound({x + i * (s + gap), y + j * (s + gap), s, s}, S(1), color);
}

void DrawDownloadArrow(const Rect& r, uint32_t color) {
    const float cx = r.x + r.w / 2, top = r.y + S(1), bottom = r.y + r.h - S(2), t = std::max(1.5f, S(1.5f));
    ThickLine(cx, top, cx, bottom, t, color);
    ThickLine(cx, bottom, cx - S(3), bottom - S(3), t, color);
    ThickLine(cx, bottom, cx + S(3), bottom - S(3), t, color);
}

void DrawQueueGlyph(const Rect& r, uint32_t color) {
    const float w = S(12), h = std::max(1.0f, S(1.5f));
    const float x = r.x + (r.w - w) / 2, cy = r.y + r.h / 2;
    for (int i = -1; i <= 1; ++i) Fill({x, std::round(cy + i * S(4) - h / 2), w, h}, color);
}

void DrawNoteGlyph(const Rect& r, uint32_t color) {
    const float cx = r.x + r.w / 2 - S(1), cy = r.y + r.h / 2 + S(3);
    Circle(cx - S(2), cy, S(3), color);
    const float stem = std::max(1.5f, S(1.5f));
    Fill({cx + S(1), cy - S(8), stem, S(8)}, color);
    ThickLine(cx + S(2), cy - S(8), cx + S(6), cy - S(5), stem, color);
}

void DrawFolderGlyph(const Rect& r, uint32_t color) {
    const float x = r.x + S(5), y = r.y + S(7), w = r.w - S(10), h = r.h - S(12);
    Fill({x, y, w * 0.45f, S(3)}, color);
    Fill({x, y + S(2), w, h}, color);
}

void DrawHeartGlyph(const Rect& r, bool filled, uint32_t color) {
    const float cx = r.x + r.w * 0.5f, cy = r.y + r.h * 0.48f;
    const float side = std::min(r.w, r.h);
    const float sc = std::max(4.5f, side * 0.42f) / 16.0f;
    constexpr int kN = 24;
    std::vector<SDL_FPoint> pts;
    pts.reserve(kN);
    for (int i = 0; i < kN; ++i) {
        const float t = (6.2831853f * i) / kN;
        const float s = std::sin(t);
        const float x = 16.0f * s * s * s;
        const float y = 13.0f * std::cos(t) - 5.0f * std::cos(2.0f * t) - 2.0f * std::cos(3.0f * t) - std::cos(4.0f * t);
        pts.push_back({cx + x * sc, cy - y * sc});
    }
    if (filled) {
        std::vector<SDL_FPoint> fan;
        fan.reserve(kN + 2);
        fan.push_back({cx, cy + sc * 2.0f});  // interior point (heart is star-shaped around it)
        for (const SDL_FPoint& p : pts) fan.push_back(p);
        fan.push_back(pts[0]);
        Polygon(fan, color);
    } else {
        const float lw = std::max(1.2f, S(1.6f));
        for (int i = 0; i < kN; ++i) {
            const SDL_FPoint& a = pts[(size_t)i];
            const SDL_FPoint& b = pts[(size_t)((i + 1) % kN)];
            ThickLine(a.x, a.y, b.x, b.y, lw, color);
        }
    }
}

uint32_t TintColor(const Palette& p, int tint) {
    const uint32_t colors[] = {p.accent, p.amber, p.error, p.ok, p.accent2};
    return colors[std::clamp(tint, 0, 4)];
}

void DrawSearchField(const Palette& p) {
    const Rect frame = st.searchFrame;
    if (frame.w <= 0) return;
    const uint32_t pill = p.surface2;
    FillRound(frame, frame.h * 0.5f, pill);
    FrameRound(frame, frame.h * 0.5f, g.searchFocused ? p.text : p.border);
    DrawMagnifier(frame, g.searchFocused ? p.text : p.sub, pill);
    const float textX = frame.x + S(40);
    const float saveW = g.search.empty() ? 0.f : st.search.h - S(4);
    const float textR = st.search.R() - saveW - S(6);
    const float ty = TextY(st.search);
    const std::string cue = "What do you want to play?";
    std::string shown = Utf8(g.search);
    const size_t preeditAt = shown.size();
    if (g.searchFocused) shown += g_preedit;
    if (shown.empty()) DrawText(Font::Normal, cue, textX, ty, p.sub, std::max(0.f, textR - textX));
    DrawText(Font::Normal, shown, textX, ty, p.text, std::max(0.f, textR - textX));
    if (g.searchFocused)
        DrawComposition(shown, preeditAt, textX, ty, textX, std::max(textX, textR + S(2)), p.accent, p.text);
    if (!g.search.empty()) {
        Rect saveR{st.search.R() - st.search.h, st.search.y + S(1), st.search.h - S(2), st.search.h - S(2)};
        bool hot = g_popups.empty() && saveR.In(g_mouseX, g_mouseY);
        if (hot) FillRound(saveR, saveR.h * 0.5f, p.hover);
        DrawText(Font::Normal, "+", saveR.x, TextY(saveR), hot ? p.text : p.sub, saveR.w, 1);
    }
    if (st.btnBrowse.w > 0) {
        Fill({st.btnBrowse.x - S(4), frame.y + S(9), std::max(1.0f, S(1)), frame.h - S(18)}, p.border);
        const bool hot = g_popups.empty() && st.btnBrowse.In(g_mouseX, g_mouseY);
        if (hot) FillRound(st.btnBrowse, S(6), p.hover);
        DrawBrowseGrid(st.btnBrowse, hot ? p.text : p.sub);
    }
}

}  // namespace

bool SpotifyMode() {
    return g.settings.theme == ThemeMode::Spotify && g.settings.size == ViewSize::Normal &&
           !InternetRadio().active && !OnlineBrowseActive() && !ShelfActive();
}

void SpotifyLayout(float width, float height) {
    L.layoutBar = L.quickBar = {};
    L.status = {0, height, 0, 0};
    L.folderPane = {};
    L.folderRows.clear();
    L.tabs = L.onlineTab = L.shelfTab = L.radioTab = L.viewRow = L.filterRow = L.libPlaylists = L.browser = L.splitter =
        L.online = L.lyrics = L.upNext = L.sideSplit = {};
    L.radioSaved = L.radioDiscover = L.radioGenre = L.radioCountry = L.radioState = L.radioSearch = L.radioGrid = {};
    L.visuals[0] = L.visuals[1] = {};
    L.tabRects.clear();
    L.tabSlots.clear();
    for (auto& v : L.views) v = {};
    L.grip = L.colBody = L.chip = L.cover = L.title = L.subtitle = L.elapsed = L.remaining = L.speaker = L.volume =
        L.seek = {};
    for (auto& b : L.buttons) b = {};

    const float menuBottom = L.menuBar.B();
    const float topH = S(52), botH = S(84), gap = S(8);
    st.topBar = {0, menuBottom, width, topH};
    const float midTop = menuBottom + topH;
    const float botTop = std::max(midTop, height - botH);
    st.bottomBar = {0, botTop, width, std::max(0.f, height - botTop)};
    const float midBot = std::max(midTop, botTop - gap);

    // Top bar: back/forward circles, Home, the search pill with its browse button, and Downloads.
    const float navSz = S(32), navY = menuBottom + (topH - navSz) / 2;
    st.btnBack = {S(14), navY, navSz, navSz};
    st.btnFwd = {st.btnBack.R() + S(8), navY, navSz, navSz};
    const float pillH = S(40), pillY = menuBottom + (topH - pillH) / 2;
    const float searchW = std::clamp(width / 3.f, S(260.f), S(470.f));
    const float searchX = std::max(st.btnFwd.R() + S(58), (width - searchW) / 2);
    st.btnHome = {searchX - pillH - S(8), pillY, pillH, pillH};
    const float searchRight = std::max(searchX, std::min(width - S(124), searchX + searchW));
    st.searchFrame = {searchX, pillY, searchRight - searchX, pillH};
    st.btnBrowse = {st.searchFrame.R() - S(42), st.searchFrame.y + S(4), S(36), st.searchFrame.h - S(8)};
    st.search = {st.searchFrame.x, st.searchFrame.y, std::max(0.f, st.btnBrowse.x - S(4) - st.searchFrame.x), pillH};
    L.search = st.search;
    L.tabs = {};
    const float dlW = S(104), dlH = S(32), dlY = menuBottom + (topH - dlH) / 2;
    st.btnDownloads = {width - S(14) - dlW, dlY, dlW, dlH};

    // Rail: header with "+" then the library views and playlist/folder tabs.
    const float railW = std::clamp(width / 5.f, S(240.f), S(286.f));
    st.railFrame = {S(8), midTop, railW, std::max(0.f, midBot - midTop)};
    st.railHeader = {st.railFrame.x + S(16), st.railFrame.y + S(10), std::max(0.f, st.railFrame.w - S(58)), S(28)};
    st.btnAdd = {st.railFrame.R() - S(38), st.railFrame.y + S(10), S(28), S(28)};
    st.railBody = {st.railFrame.x + S(8), st.railFrame.y + S(46), std::max(0.f, st.railFrame.w - S(16)),
                   std::max(0.f, st.railFrame.h - S(52))};
    const auto railRows = BuildRail();
    st.railCount = (int)railRows.size();
    const float railRowH = S(36);
    st.railVisible = std::max(1, (int)(st.railBody.h / railRowH));
    st.railScroll = std::clamp(st.railScroll, 0, std::max(0, st.railCount - st.railVisible));
    st.railFirst = RevealRename(railRows, st.railScroll, st.railVisible);
    st.railScroll = st.railFirst;

    // Main panel, with optional Lyrics / Up next side panels on the right (or expanded Lyrics filling mainFrame).
    float mainLeft = st.railFrame.R() + S(8);
    float mainRight = width - S(8);
    const bool showLyrics = LyricsShown();
    const bool lyricsFocus = showLyrics && LyricsExpanded();
    const bool showUpNext = g.settings.layout.upNext && !lyricsFocus;
    const bool sideLyrics = showLyrics && !lyricsFocus;
    const float sideMax = S((float)std::clamp(g.settings.layout.sideWidth, 220, 420));
    const float sideW = (sideLyrics || showUpNext) ? std::min(sideMax, std::max(S(210.f), width / 4.f)) : 0.f;
    st.upNextFrame = st.lyricsFrame = {};
    if (sideW > 0 && mainRight - sideW - S(8) > mainLeft) {
        const float sx = mainRight - sideW;
        const float padIn = S(4);
        if (sideLyrics && showUpNext) {
            const float split = (midTop + midBot) / 2;
            st.upNextFrame = {sx, midTop, sideW, std::max(0.f, split - midTop - S(4))};
            st.lyricsFrame = {sx, split + S(4), sideW, std::max(0.f, midBot - split - S(4))};
            L.upNext = {st.upNextFrame.x + padIn, st.upNextFrame.y + padIn, std::max(0.f, st.upNextFrame.w - 2 * padIn), std::max(0.f, st.upNextFrame.h - 2 * padIn)};
            L.lyrics = {st.lyricsFrame.x + padIn, st.lyricsFrame.y + padIn, std::max(0.f, st.lyricsFrame.w - 2 * padIn), std::max(0.f, st.lyricsFrame.h - 2 * padIn)};
        } else if (sideLyrics) {
            st.lyricsFrame = {sx, midTop, sideW, std::max(0.f, midBot - midTop)};
            L.lyrics = {st.lyricsFrame.x + padIn, st.lyricsFrame.y + padIn, std::max(0.f, st.lyricsFrame.w - 2 * padIn), std::max(0.f, st.lyricsFrame.h - 2 * padIn)};
        } else {
            st.upNextFrame = {sx, midTop, sideW, std::max(0.f, midBot - midTop)};
            L.upNext = {st.upNextFrame.x + padIn, st.upNextFrame.y + padIn, std::max(0.f, st.upNextFrame.w - 2 * padIn), std::max(0.f, st.upNextFrame.h - 2 * padIn)};
        }
        mainRight = sx - S(8);
    }
    st.mainFrame = {mainLeft, midTop, std::max(0.f, mainRight - mainLeft), std::max(0.f, midBot - midTop)};

    const float inset = S(4);
    if (lyricsFocus) {
        L.lyrics = {st.mainFrame.x + inset, st.mainFrame.y + inset, std::max(0.f, st.mainFrame.w - 2 * inset),
                    std::max(0.f, st.mainFrame.h - 2 * inset)};
        L.list = L.header = L.rows = L.scrollbar = {};
    } else {
        L.list = {st.mainFrame.x + inset, st.mainFrame.y + inset, std::max(0.f, st.mainFrame.w - 2 * inset),
                  std::max(0.f, st.mainFrame.h - 2 * inset)};
        L.header = {L.list.x, L.list.y, L.list.w, std::min(S(24), L.list.h)};
        L.rowH = S(ui::kRow);
        L.rows = {L.list.x, L.header.B(), L.list.w, std::max(0.f, L.list.h - L.header.h)};
        const bool scroll = g_lines.size() * L.rowH > L.rows.h;
        const float sb = S(17);
        if (scroll) L.rows.w = std::max(0.f, L.rows.w - sb);
        L.scrollbar = {L.list.R() - sb, L.rows.y, scroll ? sb : 0, L.rows.h};
    }

    // Bottom bar: cover/title/heart | transport + seek | queue/lyrics + volume.
    L.player = st.bottomBar;
    const float art = S(56), artY = st.bottomBar.y + (st.bottomBar.h - art) / 2;
    L.cover = {S(14), artY, art, art};
    const float leftW = std::clamp(width / 4.f, S(200.f), S(310.f)), heartSz = S(28);
    const float tx = L.cover.R() + S(12);
    const float textR = std::max(tx, leftW - heartSz - S(6));
    L.title = {tx, artY + S(9), std::max(0.f, textR - tx), S(18)};
    L.subtitle = {tx, artY + S(29), std::max(0.f, textR - tx), S(18)};
    st.heart = {textR + S(4), st.bottomBar.y + (st.bottomBar.h - heartSz) / 2, heartSz, heartSz};

    const float volW = std::clamp(width / 10.f, S(86.f), S(116.f)), ry = st.bottomBar.y + (st.bottomBar.h - S(22)) / 2;
    L.volume = {width - S(16) - volW, ry, volW, S(22)};
    L.speaker = {L.volume.x - S(24), ry + S(2), S(20), S(18)};
    const float qx = width - S(16) - volW - S(54);
    st.btnQueue = {qx, ry, S(24), S(22)};
    st.btnLyrics = {qx - S(28), ry, S(24), S(22)};

    const int playSz = (int)S(36), sideSz = (int)S(30), btnGap = (int)S(10);
    const int clusterW = 4 * sideSz + playSz + 4 * btnGap;
    const int rightAnchor = (int)st.btnLyrics.x;
    const int cL = std::max((int)st.heart.R() + (int)S(18), (int)(leftW + S(16)));
    const int cR = std::min(rightAnchor - (int)S(18), (int)(width - leftW - S(16)));
    const int cW = std::max((int)S(240), std::min((int)S(600), cR - cL));
    const int cX = cL + (cR - cL - cW) / 2;
    const int by = (int)st.bottomBar.y + (int)S(8);
    int bx = cX + (cW - clusterW) / 2;
    static constexpr int kOrder[5] = {kBtnShuffle, kBtnPrev, kBtnPlay, kBtnNext, kBtnRepeat};
    for (int i = 0; i < 5; ++i) {
        const int sz = i == 2 ? playSz : sideSz;
        const int yOff = (playSz - sz) / 2;
        L.buttons[kOrder[i]] = {(float)bx, (float)(by + yOff), (float)sz, (float)sz};
        bx += sz + btnGap;
    }
    const int timeW = (int)S(42), sy = by + playSz + (int)S(6);
    const int seekH = std::max((int)S(20), (int)st.bottomBar.B() - sy - (int)S(10));
    L.elapsed = {(float)cX, (float)(sy + (seekH - (int)S(16)) / 2), (float)timeW, S(16)};
    L.remaining = {(float)(cX + cW - timeW), (float)(sy + (seekH - (int)S(16)) / 2), (float)timeW, S(16)};
    L.seek = {(float)(cX + timeW + (int)S(8)), (float)sy,
              (float)std::max(0, cW - 2 * timeW - (int)S(16)), (float)seekH};
}

void SpotifyDrawBackdrop(const Palette& p) {
    Fill({0, L.menuBar.B(), L.menuBar.w, std::max(0.f, st.bottomBar.B() - L.menuBar.B())}, p.surface);
    if (st.railFrame.w > 0 && st.railFrame.h > 0) FillRound(st.railFrame, S(12), p.bg);
    if (st.mainFrame.w > 0 && st.mainFrame.h > 0) FillRound(st.mainFrame, S(12), p.bg);
    if (st.upNextFrame.w > 0 && st.upNextFrame.h > 0) FillRound(st.upNextFrame, S(12), p.bg);
    if (st.lyricsFrame.w > 0 && st.lyricsFrame.h > 0) FillRound(st.lyricsFrame, S(12), p.bg);
}

void SpotifyDrawChrome(const Palette& p) {
    if (st.mainFrame.w <= 0) return;
    const bool popup = !g_popups.empty();
    auto hot = [&](const Rect& r) { return !popup && r.In(g_mouseX, g_mouseY); };

    // Top bar: back/forward/home circles, the search pill, and the Downloads pill.
    const bool canBack = st.initialized && st.histPos > 0;
    const bool canFwd = st.initialized && st.histPos + 1 < (int)st.history.size();
    FillRound(st.btnBack, st.btnBack.w / 2, hot(st.btnBack) && canBack ? p.hover : p.surface2);
    DrawChevron(st.btnBack, true, canBack ? p.text : p.faint);
    FillRound(st.btnFwd, st.btnFwd.w / 2, hot(st.btnFwd) && canFwd ? p.hover : p.surface2);
    DrawChevron(st.btnFwd, false, canFwd ? p.text : p.faint);
    const bool onHome = g.active == LibraryTab() &&
                        (g.settings.libraryMode == LibraryMode::Albums || g.settings.libraryMode == LibraryMode::AlbumTracks);
    FillRound(st.btnHome, st.btnHome.w / 2, onHome ? p.select : hot(st.btnHome) ? p.hover : p.surface2);
    DrawNaiveHouse(st.btnHome, onHome ? p.text : p.sub);
    DrawSearchField(p);
    auto pill = [&](const Rect& r, bool active) {
        const bool h = hot(r);
        FillRound(r, r.h / 2, active ? p.select : h ? p.hover : p.surface2);
        return h;
    };
    if (st.btnDownloads.w > 0) {
        const bool h = pill(st.btnDownloads, g_web.open);
        const uint32_t ink = g_web.open || h ? p.text : p.sub;
        DrawDownloadArrow({st.btnDownloads.x + S(14), st.btnDownloads.y + S(9), S(12), S(14)}, ink);
        DrawText(Font::Bold, "Downloads", st.btnDownloads.x + S(30), TextY(st.btnDownloads, Font::Bold), ink,
                 std::max(0.f, st.btnDownloads.w - S(34)));
    }

    // Left rail.
    DrawText(Font::Bold, "Your Library", st.railHeader.x, TextY(st.railHeader, Font::Bold), p.text, st.railHeader.w);
    if (hot(st.btnAdd)) FillRound(st.btnAdd, st.btnAdd.w / 2, p.hover);
    DrawText(Font::Bold, "+", st.btnAdd.x, TextY(st.btnAdd, Font::Bold), hot(st.btnAdd) ? p.text : p.sub,
             st.btnAdd.w, 1);
    const auto rows = BuildRail();
    const float rowH = S(36);
    const int visible = std::max(1, (int)(st.railBody.h / rowH));
    st.railCount = (int)rows.size();
    st.railVisible = visible;
    st.railScroll = std::clamp(st.railScroll, 0, std::max(0, st.railCount - visible));
    st.railFirst = RevealRename(rows, st.railScroll, visible);
    st.railScroll = st.railFirst;
    SDL_Rect clip{(int)st.railBody.x, (int)st.railBody.y, (int)st.railBody.w, (int)st.railBody.h};
    SDL_SetRenderClipRect(g.renderer, &clip);
    const int libTab = LibraryTab();
    for (int r = st.railFirst; r < st.railCount && r < st.railFirst + visible; ++r) {
        const RailItem& item = rows[(size_t)r];
        Rect row{st.railBody.x, st.railBody.y + (r - st.railFirst) * rowH, st.railBody.w, rowH - S(2)};
        bool active = false;
        if (item.kind == 0) {
            const LibraryMode mode = g.settings.libraryMode;
            active = g.active == libTab &&
                     ((int)mode == item.arg || (item.arg == (int)LibraryMode::Albums && mode == LibraryMode::AlbumTracks));
        } else {
            active = g.active == item.arg;
        }
        const bool hover = hot(row);
        if (active) FillRound(row, S(6), p.surface2);
        else if (hover) FillRound(row, S(6), p.hover);
        const Rect tile{row.x + S(6), row.y + (row.h - S(24)) / 2, S(24), S(24)};
        const uint32_t tint = item.kind == 0 ? p.accent : TintColor(p, item.tint);
        if (!(item.kind == 1 && item.arg == g_renameIndex)) {
            if (item.folder) {
                FillRound(tile, S(4), Mix(tint, p.bg, 28));
                DrawFolderGlyph(tile, tint);
            } else if (item.kind == 0) {
                FillRound(tile, S(4), Mix(tint, p.bg, 24));
                const char* glyph = item.arg == (int)LibraryMode::Tracks ? "\xE2\x99\xAA"
                                  : item.arg == (int)LibraryMode::Albums ? "\xE2\x96\xA6" : "\xE2\x97\x8B";
                DrawText(Font::Bold, glyph, tile.x, TextY(tile, Font::Bold), p.text, tile.w, 1);
            } else {
                FillRound(tile, S(4), tint);
                wchar_t initial = L'?';
                for (wchar_t c : item.name)
                    if (iswalnum(c)) { initial = (wchar_t)towupper(c); break; }
                const std::string letter = Utf8(std::wstring(1, initial));
                DrawText(Font::Bold, letter, tile.x, TextY(tile, Font::Bold), TextOn(tint), tile.w, 1);
            }
        }
        const Rect textRc{row.x + S(38), row.y, std::max(0.f, row.w - S(44)), row.h};
        if (item.kind == 1 && item.arg == g_renameIndex) {
            Rect field{textRc.x, textRc.y + S(5), textRc.w, textRc.h - S(10)};
            Fill(field, g_renameSelected ? p.select : p.bg);
            Frame(field, p.accent);
            DrawText(Font::Normal, Utf8(g_renameText), field.x + S(3), TextY(field),
                     g_renameSelected ? p.selectText : p.text, std::max(0.f, field.w - S(6)));
            if (!g_renameSelected) {
                const float caret = field.x + S(3) + TextWidth(Font::Normal, Utf8(g_renameText.substr(0, g_renameCaret)));
                Fill({std::min(caret, field.R() - S(2)), field.y + S(3), std::max(1.f, S(1)), field.h - S(6)}, p.text);
            }
        } else {
            uint32_t color = active || hover ? p.text : p.sub;
            if (item.kind == 1 && item.arg == PlayingTab()) color = p.playing;
            DrawText(active ? Font::Bold : Font::Normal, Utf8(item.name), textRc.x, TextY(textRc), color, textRc.w);
        }
    }
    SDL_SetRenderClipRect(g.renderer, nullptr);

    // Bottom bar heart, lyrics and queue buttons.
    if (g.playing != kNone && g_lib.Contains(g.playing)) {
        const bool fav = g_lib.Favorite(g.playing);
        const bool h = hot(st.heart);
        if (h) FillRound(st.heart, st.heart.w / 2, p.hover);
        Rect hr{st.heart.x + S(4), st.heart.y + S(4), std::max(0.f, st.heart.w - S(8)), std::max(0.f, st.heart.h - S(8))};
        DrawHeartGlyph(hr, fav, fav ? (h ? p.accent2 : p.accent) : h ? p.text : p.sub);
    }
    auto iconButton = [&](const Rect& r, bool on, auto draw) {
        const bool h = hot(r);
        if (h) FillRound(r, S(6), p.hover);
        draw(r, on ? p.accent : h ? p.text : p.sub);
        if (on) Circle(r.x + r.w / 2, r.B() - S(2), S(1.8f), p.accent);
    };
    iconButton(st.btnLyrics, LyricsShown(), [](const Rect& r, uint32_t c) { DrawNoteGlyph(r, c); });
    iconButton(st.btnQueue, g.settings.layout.upNext && !LyricsExpanded(), [](const Rect& r, uint32_t c) { DrawQueueGlyph(r, c); });
}

bool SpotifyMouseDown(float x, float y, int button, int clicks) {
    if (!SpotifyMode()) return false;
    EnsureHistory();
    (void)clicks;
    const bool inSearchText = st.search.In(x, y);
    const bool inBottomButton = st.heart.In(x, y) || st.btnLyrics.In(x, y) || st.btnQueue.In(x, y);
    const bool inChrome = st.topBar.In(x, y) || st.railFrame.In(x, y) || inBottomButton;
    if (!inChrome || inSearchText) return false;
    if (g_renameIndex >= 0) EndRename(true);
    g.searchFocused = false;
    SDL_StopTextInput(g.window);
    g_searchSuggest.clear();
    g_searchSuggestSel = -1;
    if (button != SDL_BUTTON_LEFT) {
        g.redraw = true;
        return true;
    }
    if (st.btnBack.In(x, y)) {
        GoBack();
    } else if (st.btnFwd.In(x, y)) {
        GoForward();
    } else if (st.btnHome.In(x, y)) {
        GoHome();
    } else if (st.btnBrowse.In(x, y)) {
        PushCurrentNav();
        OpenOnlineBrowse(false);
    } else if (st.btnDownloads.In(x, y)) {
        OpenWebFetch();
    } else if (st.heart.In(x, y)) {
        if (g.playing != kNone && g_lib.Contains(g.playing)) ToggleFavorites({g.playing});
    } else if (st.btnLyrics.In(x, y)) {
        ToggleLyrics();
    } else if (st.btnQueue.In(x, y)) {
        ToggleQueue();
    } else if (st.btnAdd.In(x, y)) {
        NewPlaylist();
    } else if (st.railFrame.In(x, y)) {
        const float rowH = S(36);
        const int r = st.railFirst + (int)((y - st.railBody.y) / rowH);
        if (y >= st.railBody.y && y < st.railBody.B() && r >= 0 && r < st.railCount) {
            const auto rows = BuildRail();
            if (r < (int)rows.size()) {
                const RailItem& item = rows[(size_t)r];
                if (item.kind == 0) NavigateLibrary((LibraryMode)item.arg);
                else NavigateTab(item.arg);
            }
        }
    }
    g.redraw = true;
    return true;
}

bool SpotifyWheel(float x, float y, float dy) {
    if (!SpotifyMode() || !st.railFrame.In(x, y)) return false;
    st.railScroll = std::clamp(st.railScroll + (dy > 0 ? -3 : 3), 0, std::max(0, st.railCount - st.railVisible));
    st.railFirst = st.railScroll;
    g.redraw = true;
    return true;
}

bool SpotifyKey(const SDL_KeyboardEvent& e) {
    if (!SpotifyMode() || !(e.mod & SDL_KMOD_ALT)) return false;
    if (e.key == SDLK_LEFT) {
        GoBack();
        return true;
    }
    if (e.key == SDLK_RIGHT) {
        GoForward();
        return true;
    }
    return false;
}

}  // namespace lx
