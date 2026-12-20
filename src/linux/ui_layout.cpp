// The Linux window's measurements: the menu bar, transport, tabs, browser, list and status, in pixels.
#include "alternate_ui.h"
#include "big_ui.h"
#include "search_online_ui.h"
#include "shelf_ui.h"
#include "ui_internal.h"

namespace lx {

namespace {
Rect PlayerLayout(Rect area) {
    const auto& l = g.settings.layout;
    const unsigned hide = l.hiddenParts;
    const float pad = S(std::clamp(l.pad, 0, 16)), tb = S(ui::kButton), timeW = S(ui::kTimeWidth);
    L.grip = L.cover = L.title = L.subtitle = L.chip = L.seek = L.elapsed = L.remaining = L.colBody = {};
    L.speaker = L.volume = {};
    for (auto& b : L.buttons) b = {};
    const bool now = !(hide & kPartNowPlaying), wave = !(hide & kPartWave);
    const bool transport = !(hide & kPartTransport), order = !(hide & kPartOrder);
    const bool times = !(hide & kPartTimes), volume = !(hide & kPartVolume);
    const bool player = transport || order || wave || times || volume;
    if (l.dock >= 2) {
        const float widths[] = {200, 232, 268};
        const float waveHeights[] = {30, 44, 60};
        float cw = std::min(S(widths[l.waveSize]), area.w / 2);
        Rect col{l.dock == 2 ? area.x : area.R() - cw, area.y, cw, area.h};
        L.player = col;
        if (l.dock == 2) { area.x += cw + S(1); area.w -= cw + S(1); }
        else area.w -= cw + S(1);
        float in = S(12), x = col.x + in, w = std::max(0.f, cw - 2 * in);
        float y = col.y + S(ui::kGrip) + S(2), bottom = col.B() - S(6);
        L.grip = {col.x, col.y, cw, S(ui::kGrip)};
        if (l.points && now) { L.chip = {x, bottom - S(32), w, S(32)}; bottom -= S(40); }
        if (volume) {
            L.speaker = {x, bottom - S(22), S(20), S(18)};
            L.volume = {x + S(22), bottom - S(26), std::max(0.f, w - S(22)), S(26)};
            bottom -= S(34);
        }
        if (g.settings.sideVerticalWave) {
            float controlsNeed = (transport ? S(42) : 0) + (order ? S(30) : 0) +
                                 (times ? S(44) : 0) + (wave ? S(64) : 0);
            if (now) {
                float artCap = std::max(0.f, bottom - y - controlsNeed - S(50));
                float art = std::max(0.f, std::min({w, S(176), col.h / 3, artCap}));
                if (art >= S(32)) {
                    L.cover = {col.x + (cw - art) / 2, y, art, art};
                    y += art + S(8);
                }
                L.title = {x, y, w, S(18)};
                L.subtitle = {x, y + S(19), w, S(18)};
                y += S(47);
            }
            if (transport) {
                float playB = S(36), sideB = S(28), gapT = S(8);
                if (sideB * 2 + playB + gapT * 2 > w) {
                    gapT = S(4);
                    playB = std::max(S(32), w / 3);
                    sideB = std::max(S(24), (w - playB - gapT * 2) / 2);
                }
                float tx = col.x + (cw - (sideB * 2 + playB + gapT * 2)) / 2;
                L.buttons[kBtnPrev] = {tx, y + (playB - sideB) / 2, sideB, sideB};
                L.buttons[kBtnPlay] = {tx + sideB + gapT, y, playB, playB};
                L.buttons[kBtnNext] = {tx + sideB + gapT + playB + gapT, y + (playB - sideB) / 2, sideB, sideB};
                y += playB + S(6);
            }
            if (order) {
                float ordB = S(24), gapO = S(8);
                if (ordB * 3 + gapO * 2 > w) { gapO = S(4); ordB = std::max(S(20), (w - gapO * 2) / 3); }
                float ox = col.x + (cw - (ordB * 3 + gapO * 2)) / 2;
                for (int i = 0; i < 3; ++i) L.buttons[3 + i] = {ox + i * (ordB + gapO), y, ordB, ordB};
                y += ordB + S(8);
            }
            // No MIX strip above the vertical waveform: a mix's chapter and end time live in the status bar.
            if (times) {
                L.elapsed = {x, y, w, S(18)};
                L.remaining = {x, std::max(y, bottom - S(18)), w, S(18)};
                y += S(22);
                bottom -= S(22);
            }
            if (wave) L.seek = {x, y, w, std::max(0.f, bottom - y)};
            return area;
        }
        float waveWant = wave ? S(waveHeights[l.waveSize]) : 0;
        float controlsNeed = (wave ? waveWant + S(4) : 0) + (times ? S(22) : 0) +
                             (transport ? S(44) : 0) + (order ? S(32) : 0);
        if (now) {
            float artCap = std::max(0.f, bottom - y - controlsNeed - S(50));
            float art = std::max(0.f, std::min({w, S(176), col.h / 3, artCap}));
            if (art >= S(32)) {
                L.cover = {col.x + (cw - art) / 2, y, art, art};
                y += art + S(8);
            }
            L.title = {x, y, w, S(18)};
            L.subtitle = {x, y + S(19), w, S(18)};
            y += S(47);
        }
        if (wave) {
            float avail = bottom - y - (times ? S(22) : 0) - (transport ? S(44) : 0) - (order ? S(32) : 0);
            float wh = std::clamp(waveWant, S(18), std::max(S(18), avail));
            L.seek = {x, y, w, wh};
            y += wh + S(4);
        }
        if (times) {
            float halfW = std::max(0.f, w / 2 - S(2));
            L.elapsed = {x, y, halfW, S(16)};
            L.remaining = {x + w - halfW, y, halfW, S(16)};
            y += S(24);
        }
        if (transport) {
            float playB = S(38), sideB = S(30), gapT = S(8);
            if (sideB * 2 + playB + gapT * 2 > w) {
                gapT = S(4);
                playB = std::max(S(34), w / 3);
                sideB = std::max(S(24), (w - playB - gapT * 2) / 2);
            }
            float tx = col.x + (cw - (sideB * 2 + playB + gapT * 2)) / 2;
            L.buttons[kBtnPrev] = {tx, y + (playB - sideB) / 2, sideB, sideB};
            L.buttons[kBtnPlay] = {tx + sideB + gapT, y, playB, playB};
            L.buttons[kBtnNext] = {tx + sideB + gapT + playB + gapT, y + (playB - sideB) / 2, sideB, sideB};
            y += playB + S(6);
        }
        if (order) {
            float ordB = S(26), gapO = S(8);
            if (ordB * 3 + gapO * 2 > w) { gapO = S(4); ordB = std::max(S(22), (w - gapO * 2) / 3); }
            float ox = col.x + (cw - (ordB * 3 + gapO * 2)) / 2;
            for (int i = 0; i < 3; ++i) L.buttons[3 + i] = {ox + i * (ordB + gapO), y, ordB, ordB};
            y += ordB + S(8);
        }
        if (g.settings.sideDetails && bottom - y >= S(54)) L.colBody = {x, y + S(2), w, bottom - y - S(6)};
        return area;
    }
    const float heights[] = {26, 44, 72};
    int overrideSize = std::clamp(g.settings.bandWaveSize, 0, 5);
    float waveH = S(overrideSize ? ui::kBandWaveHeights[overrideSize] : heights[l.waveSize]);
    float rowH = l.waveOwnRow || !wave ? tb : std::max(tb, waveH);
    float playerH = player ? rowH + (wave && l.waveOwnRow ? S(4) + waveH : 0) : 0;
    float art = now ? S(l.largeCover ? ui::kLargeCover : ui::kCover) : 0;
    float zone = l.dock == 0 ? S(ui::kBandTop) + (player ? playerH + S(ui::kBandGap) : 0) +
        (now ? art + S(ui::kBandGap) : 0) : (now ? S(6) + art : 0) + (player ? S(8) + playerH : 0);
    float top = l.dock == 0 ? area.y : std::max(area.y, area.B() - zone);
    L.player = {area.x, top, area.w, zone};
    float py = l.dock == 0 ? top + S(ui::kBandTop) : area.B() - S(4) - playerH;
    float ny = l.dock == 0 ? py + (player ? playerH + S(ui::kBandGap) : 0) : top + S(6);
    if (player) {
        float by = py + (rowH - tb) / 2, ty = by + (tb - S(ui::kTimeHeight)) / 2 + S(1);
        L.grip = {area.x, py, S(ui::kGrip), rowH};
        float x = area.x + S(ui::kGrip), right = area.R() - pad;
        for (int i = 0; i < 6; ++i) {
            if (i == 3 && transport && order) x += S(ui::kOrderGap);
            if (i < 3 ? !transport : !order) continue;
            L.buttons[i] = {x, by, tb, tb}; x += tb;
        }
        if (transport || order) x += S(ui::kButtonsGap);
        if (volume) {
            L.volume = {right - S(ui::kVolumeWidth), by, S(ui::kVolumeWidth), tb};
            L.speaker = {L.volume.x - S(ui::kSpeakerWidth), by + S(4), S(ui::kSpeakerWidth), S(ui::kTimeHeight)};
            right = L.volume.x - S(ui::kVolumeGap);
        }
        float sy = py, sh = rowH;
        if (wave && l.waveOwnRow) {
            sy += rowH + S(4); sh = waveH;
            x = area.x + S(ui::kGrip); right = area.R() - pad;
            ty = sy + (sh - S(ui::kTimeHeight)) / 2 + S(1);
        }
        if (times) {
            L.elapsed = {x, ty, timeW, S(ui::kTimeHeight)};
            L.remaining = {right - timeW, ty, timeW, S(ui::kTimeHeight)};
            x += timeW + S(ui::kTimeGap); right -= timeW + S(ui::kTimeGap);
        }
        if (wave) L.seek = {x, sy, std::max(0.f, right - x), sh};
    }
    if (now) {
        L.cover = {area.x + pad, ny, art, art};
        float line = S(l.largeCover ? ui::kLargeLineHeight : ui::kLineHeight), gap = l.largeCover ? S(ui::kLargeLineGap) : 0;
        float x = L.cover.R() + S(ui::kCoverGap), textY = ny + (art - 2 * line - gap) / 2;
        float w = std::max(0.f, area.R() - pad - x);
        if (l.points) {
            float chipW = std::min(S(220), area.w / 3);
            L.chip = {area.R() - pad - chipW, ny + (art - S(32)) / 2, chipW, S(32)};
            w = std::max(0.f, L.chip.x - S(8) - x);
        }
        L.title = {x, textY, w, line};
        L.subtitle = {x, textY + line + gap, w, line};
    }
    if (l.dock == 0) { area.y += zone; area.h = std::max(0.f, area.h - zone); }
    else area.h = std::max(0.f, area.h - zone);
    return area;
}
}  // namespace

bool SeekVertical() {
    return g.settings.size == ViewSize::Normal && g.settings.layout.dock >= 2 && g.settings.sideVerticalWave &&
           !AlternateMode();
}

int FolderAt(float x, float y) {
    if (!CanvasActive() && L.rows.In(x, y)) {
        int line = LineAt(y);
        if (line >= 0 && g_lines[line].row == -2) {
            int i = g_lines[line].group;
            if (i < (int)g.playlists.size() && g.playlists[i].Folder()) return i;
        }
    }
    if (!L.folderPane.In(x, y)) return -1;
    int row = int((y - L.folderPane.y) / S(kFolderRowHeight));
    if (row < 0 || row + L.folderScroll >= (int)L.folderRows.size()) return -1;
    int index = L.folderRows[row + L.folderScroll];
    return index < (int)g.playlists.size() && g.playlists[index].Folder() ? index : -1;
}

void DoLayout() {
    L.folderPane = {};
    int pw = 0, ph = 0;
    SDL_GetRenderOutputSize(g.renderer, &pw, &ph);
    float W = (float)pw, H = (float)ph;
    const auto& l = g.settings.layout;
    float pad = S(std::clamp(l.pad, 0, 16));
    const unsigned hide = l.hiddenParts;
    L.menuBar = {0, 0, W, l.menuBar && g.settings.size == ViewSize::Normal ? S(ui::kMenuBarHeight) : 0};
    L.barItems.clear();
    float mx = S(1);
    if (L.menuBar.h > 0) for (int m : BarMenus()) {
        float w = TextWidth(Font::Menu, Plain(ui::kMenuBar[m])) + S(14);
        L.barItems.push_back({mx, 0, w, S(ui::kMenuBarHeight - 2)});
        mx += w;
    }
    bool normal = g.settings.size == ViewSize::Normal;
    if (SpotifyMode()) {
        SpotifyLayout(W, H);
        return;
    }
    L.layoutBar = {0, L.menuBar.B(), W, g.settings.layoutBar && normal ? S(ui::kLayoutBarHeight) : 0};
    L.quickBar = {0, L.layoutBar.B(), W, g.settings.quickBar && normal ? S(ui::kQuickBarHeight) : 0};
    L.status = !(hide & kPartStatus) && normal ? Rect{0, H - S(ui::kStatus), W, S(ui::kStatus)} : Rect{0, H, W, 0};
    Rect bounds{0, L.quickBar.B(), W, std::max(0.f, L.status.y - L.quickBar.B())};
    Rect content;
    const bool presentation = LayoutPresentation(bounds, content);
    const bool onlineFull = !presentation && !InternetRadio().active && OnlineBrowseExpanded();
    const bool shelfFull = !presentation && !InternetRadio().active && !OnlineBrowseActive() && ShelfActive();
    if (onlineFull || shelfFull) {
        L.player = L.colBody = L.grip = L.elapsed = L.seek = L.remaining = L.speaker = L.volume = L.cover = L.title =
            L.subtitle = L.chip = {};
        for (auto& b : L.buttons) b = {};
        content = bounds;
    } else if (!presentation) {
        content = PlayerLayout(bounds);
    }
    L.visuals[0] = L.visuals[1] = {};
    if (!presentation && g.settings.theme == ThemeMode::Foobar) {
        L.visuals[0] = {content.x + pad, content.y, S(ui::kFoobarSpectrum), S(ui::kFoobarButton)};
        L.visuals[1] = {L.visuals[0].R() + S(10), content.y,
            std::max(0.f, content.R() - L.visuals[0].R() - S(10) - pad), S(ui::kFoobarButton)};
        content.y += S(ui::kFoobarButton) + S(ui::kBandGap);
        content.h -= S(ui::kFoobarButton) + S(ui::kBandGap);
    }
    if (presentation && (content.w <= 0 || content.h <= 0)) {
        L.tabs = L.onlineTab = L.shelfTab = L.radioTab = L.search = L.viewRow = L.filterRow = L.sideSplit = L.browser = L.splitter = L.list = {};
        L.header = L.rows = L.scrollbar = L.online = L.radioGrid = L.radioSaved = L.radioDiscover = {};
        L.radioGenre = L.radioCountry = L.radioState = L.radioSearch = {};
        L.tabRects.clear();
        for (auto& view : L.views) view = {};
        return;
    }
    float y = content.y, searchW = std::min(S(ui::kSearchWidth), std::floor(content.w / 3));
    float tabH = std::min(S(ui::kTabRow), std::max(0.f, content.B() - y));
    if (tabH < LineHeight(Font::Normal) + S(4)) tabH = 0;
    bool search = !(hide & kPartSearch) && tabH > 0, tabs = !(hide & kPartTabs) && tabH > 0;
    L.search = search ? Rect{content.R() - pad - searchW, y + S(1), searchW, S(ui::kTabRow) - S(2)} : Rect{};
    float tabsW = search ? content.w - pad - searchW - S(ui::kSearchGap) : content.w;
    float radioW = tabs && InternetRadio().tabOpen ? std::min(S(ui::kRadioTabWidth), std::max(0.f, tabsW)) : 0;
    float shelfW = tabs && ShelfTabOpen() ? std::min(S(ui::kShelfTabWidth), std::max(0.f, tabsW - radioW)) : 0;
    float onlineW = tabs && OnlineBrowseTabOpen() ? std::min(S(ui::kOnlineTabWidth), std::max(0.f, tabsW - radioW - shelfW)) : 0;
    L.tabs = {content.x, y, tabsW - radioW - shelfW - onlineW, search || tabs ? tabH : 0};
    L.onlineTab = {L.tabs.R(), y, onlineW, L.tabs.h};
    L.shelfTab = {L.onlineTab.R(), y, shelfW, L.tabs.h};
    L.radioTab = {L.shelfTab.R(), y, radioW, L.tabs.h};
    L.tabRects.clear();
    L.tabSlots = tabs ? CurrentTabSlots() : std::vector<int>{};
    // The tabs share the strip (ui::FitTabPadding, app_tabstrip.cpp FitTabs): roomy, then tight
    // padding, then equal widths with shortened labels.
    float tx = content.x + S(2);
    std::vector<float> labels;
    for (size_t t = 0; t < L.tabSlots.size(); ++t)
        labels.push_back((g.playlists[L.tabSlots[t]].Folder() ? S(18) : 0) +
                         TextWidth(Font::Normal, L.tabSlots[t] == g_renameIndex ? Utf8(g_renameText) : TabLabel(t)));
    int count = (int)labels.size(), room = (int)(L.tabs.w - S(4)), total = 0;
    // Sum the exact widths before rounding, as Windows does: a fraction lost per tab adds up
    // to whole pixels the strip would tighten early for.
    float total26 = 0;
    for (float w : labels) total26 += w;
    total = (int)std::ceil(total26);
    int tabPad = ui::FitTabPadding(total, count, room, (int)S(ui::kTabPad), (int)S(ui::kTabPadTight));
    float equal = count ? std::max(S(ui::kMinTabWidth), std::floor((float)room / count)) : 0;
    for (float label : labels) {
        float w = tabPad < 0 ? equal : label + 2 * tabPad;
        L.tabRects.push_back({tx, y, w, L.tabs.h}); tx += w;
    }
    y += L.tabs.h;
    float sideH = std::max(0.f, content.B() - y);
    const bool onlineBrowse = !presentation && !InternetRadio().active && OnlineBrowseActive();
    const bool onlineFocus = onlineBrowse && OnlineBrowseExpanded();
    if (!onlineBrowse) OnlineBrowseUnloadVisuals();
    const bool shelfOpen = !presentation && !InternetRadio().active && !onlineBrowse && ShelfActive();
    if (!shelfOpen) ShelfUnloadVisuals();
    const bool lyricsFocus = !presentation && normal && !InternetRadio().active && !onlineBrowse && !shelfOpen && LyricsShown() && LyricsExpanded();
    if (shelfOpen) {
        L.lyrics = L.upNext = L.sideSplit = L.viewRow = L.filterRow = L.libPlaylists = L.browser = L.splitter = L.online = L.header = L.rows =
            L.scrollbar = {};
        L.list = {content.x, y, content.w, sideH};
        ApplyAlternateLayout();
        return;
    }
    if (lyricsFocus) {
        L.lyrics = {content.x, y, content.w, sideH};
        L.upNext = L.sideSplit = L.viewRow = L.filterRow = L.libPlaylists = L.browser = L.splitter = L.online = L.list = L.header = L.rows =
            L.scrollbar = {};
        ApplyAlternateLayout();
        return;
    }
    if (onlineFocus) {
        L.lyrics = L.upNext = L.sideSplit = L.viewRow = L.filterRow = L.libPlaylists = L.browser = L.splitter = L.online = L.header = L.rows =
            L.scrollbar = {};
        L.list = {content.x, y, content.w, sideH};
        ApplyAlternateLayout();
        return;
    }
    float sideW = !presentation && (LyricsShown() || l.upNext) ? std::min(S(std::clamp(l.sideWidth, 180, 480)), content.w / 2) : 0;
    float sideX = l.panelsLeft ? content.x : content.R() - sideW;
    if (!presentation) L.lyrics = L.upNext = L.sideSplit = {};
    if (!presentation && LyricsShown()) L.lyrics = {sideX, y, sideW, l.upNext ? sideH / 2 : sideH};
    if (!presentation && l.upNext) L.upNext = {sideX, y + L.lyrics.h, sideW, sideH - L.lyrics.h};
    if (!presentation && sideW > 0 && normal) {
        float dx = l.panelsLeft ? content.x + sideW : sideX;
        L.sideSplit = {dx - S(3), y, S(6), sideH};
    }
    if (l.panelsLeft) content.x += sideW;
    content.w -= sideW;
    const bool libraryControls = normal || g.settings.size == ViewSize::Big;
    bool library = libraryControls && !InternetRadio().active && !onlineBrowse && !g.playlists.empty() &&
        Active().kind == PlaylistKind::Library && !(hide & kPartViews);
    L.viewRow = {content.x, y, content.w, library && content.B() - y >= S(ui::kViewRow + 24) ? S(ui::kViewRow) : 0};
    for (int i = 0, vx = (int)(content.x + pad); i < kViewButtons; ++i) {
        float bw = TextWidth(Font::Normal, ViewButtonLabel(i)) + S(16);
        L.views[i] = {i == kViewButtons - 1 ? content.R() - S(8) - bw : (float)vx,
            y + S(4), bw, S(ui::kViewButton)};
        // The buttons keep their exact widths as they pile up; truncating each leaves the row
        // with uneven gaps that grow with every button, most of all at a fractional scale.
        vx = (int)std::lround(vx + bw + S(4));
    }
    y += L.viewRow.h;
    L.filterRow = {content.x, y, content.w,
                   !InternetRadio().active && !onlineBrowse && !CanvasActive() && libraryControls && g.settings.quickFilters &&
                           content.B() - y >= S(ui::kQuickFilterRowHeight + 24)
                       ? S(ui::kQuickFilterRowHeight)
                       : 0};
    y += L.filterRow.h;
    L.browser = L.splitter = {};
    if (!InternetRadio().active && !onlineBrowse && BrowserShown() && libraryControls && content.B() - y >= S(180)) {
        float h = std::clamp(BrowserHeight(), S(60), std::max(S(60), content.B() - y - S(120)));
        L.browser = {content.x, y, content.w, h};
        L.splitter = {content.x, y + h, content.w, S(5)};
        y += h + S(5);
    }
    L.online = {};
    L.libPlaylists = {};
    float listH = std::max(0.f, content.B() - y);
    if (!InternetRadio().active && !onlineBrowse) {
        float onlineH = OnlineSearchWantedHeight(listH);
        if (onlineH > 0) {
            listH = std::max(0.f, listH - onlineH);
            L.online = {content.x, y + listH, content.w, onlineH};
        }
    }
    const bool showLibPlaylists = normal && !InternetRadio().active && !onlineBrowse && !shelfOpen &&
                                  !g.playlists.empty() && Active().kind == PlaylistKind::Library &&
                                  g.settings.showLibraryPlaylists && g.settings.theme != ThemeMode::Spotify &&
                                  g.settings.theme != ThemeMode::Foobar && g.settings.theme != ThemeMode::Apollo &&
                                  content.w >= S(200) && listH >= S(72);
    if (showLibPlaylists) {
        L.libPlaylists = {content.x, y, content.w, S(36)};
        y += L.libPlaylists.h;
        listH -= L.libPlaylists.h;
    }
    L.folderRows = FolderRows(g.playlists);
    if (CanvasActive() && !L.folderRows.empty() && listH >= S(2 * kFolderRowHeight)) {
        int page = std::min({4, int(L.folderRows.size()), int(listH / (2 * S(kFolderRowHeight)))});
        L.folderPane = {content.x, y, content.w, page * S(kFolderRowHeight)};
        y += L.folderPane.h;
        listH -= L.folderPane.h;
        if (g_renameIndex >= 0 && g.playlists[g_renameIndex].FolderShortcut()) {
            int row = int(std::find(L.folderRows.begin(), L.folderRows.end(), g_renameIndex) - L.folderRows.begin());
            L.folderScroll = std::clamp(L.folderScroll, row - page + 1, row);
        }
        L.folderScroll = std::clamp(L.folderScroll, 0, std::max(0, int(L.folderRows.size()) - page));
    }
    L.list = {content.x, y, content.w, listH};
    float gap = S(6), field = std::max(S(30), std::min(S(150), (content.w - S(70) - 5 * gap) / 3));
    float x = content.x;
    L.radioSaved = {x + gap, y + S(3), S(100), S(25)};
    L.radioDiscover = {x + S(110), y + S(3), S(90), S(25)};
    L.radioGenre = {x + gap, y + S(34), field, S(24)};
    L.radioCountry = {x + gap * 2 + field, y + S(34), field, S(24)};
    L.radioState = {x + gap * 3 + field * 2, y + S(34), field, S(24)};
    L.radioSearch = {x + gap * 4 + field * 3, y + S(34), S(70), S(24)};
    L.radioGrid = {x, y + S(68), content.w, std::max(0.f, content.B() - y - S(68))};
    L.header = {x, y, content.w, std::min(S(24), L.list.h)};
    L.rowH = S(ui::kRow);
    float sb = S(17);
    L.rows = {x, L.header.B(), content.w, std::max(0.f, L.list.B() - L.header.B())};
    bool scroll = g_lines.size() * L.rowH > L.rows.h;
    if (scroll) L.rows.w = std::max(0.f, L.rows.w - sb);
    L.scrollbar = {content.R() - sb, L.rows.y, scroll ? sb : 0, L.rows.h};
    ApplyAlternateLayout();
}

float ContentHeight() { return g_lines.size() * L.rowH; }

float MaxScroll() { return std::max(0.0f, ContentHeight() - L.rows.h); }

void ClampScroll() { g.scroll = std::clamp(g.scroll, 0.0f, MaxScroll()); }

void EnsureVisible(int row) {
    if (row < 0 || row >= (int)g_lineOfRow.size()) return;
    int line = g_lineOfRow[row];
    // Show an album's header with its first track.
    if (line >= 2 && g_lines[line - 1].row == -1 && g_lines[line - 2].row == -1) line -= 2;
    float top = line * L.rowH, bottom = (g_lineOfRow[row] + 1) * L.rowH;
    if (top < g.scroll) g.scroll = top;
    else if (bottom > g.scroll + L.rows.h) g.scroll = bottom - L.rows.h;
    ClampScroll();
}

int LineAt(float y) {
    if (y < L.rows.y || y >= L.rows.B()) return -1;
    int line = (int)((y - L.rows.y + g.scroll) / L.rowH);
    return line >= 0 && line < (int)g_lines.size() ? line : -1;
}

// The track list's columns (column_layout.h, shared with Windows): each shown column's wanted width,
// least width and whether it is the fixed playing gutter, in pixels.
std::vector<ui::ColumnSpec> ColumnSpecs() {
    std::vector<ui::ColumnSpec> specs;
    for (int type : ActiveColumnTypes()) {
        int w = ActiveColumnWidths()[type];
        specs.push_back({type, (int)std::lround(S((float)(w > 0 ? w : ColumnAt(type).width))),
                         (int)std::lround(S((float)ui::ColumnLeast(type))), type == 0 && !*ActiveColumnHeading(0)});
    }
    return specs;
}

// Apollo's "fit the window" Title, which takes the room the other columns leave, or -1: every other
// list keeps each column's own width, with the room past the last one empty.
int ColumnStretch() {
    if (g.settings.theme != ThemeMode::Apollo) return -1;
    const auto& types = ActiveColumnTypes();
    auto at = std::find(types.begin(), types.end(), ui::kColApolloTitle);
    return at == types.end() ? -1 : (int)(at - types.begin());
}

// The shown columns' widths, left to right; worked out again only when the columns, their saved
// widths, the scale or the list's width change (each painted cell asks).
const std::vector<int>& ColumnWidths() {
    struct Key {
        std::vector<int> types, saved;
        float scale = 0, room = -1;
        int stretch = -1;
        bool operator==(const Key&) const = default;
    };
    static Key key;
    static std::vector<int> widths;
    Key now{ActiveColumnTypes(), {}, g.scale, L.rows.w, ColumnStretch()};
    for (int type : now.types) now.saved.push_back(ActiveColumnWidths()[type]);
    if (!(now == key)) {
        key = std::move(now);
        widths = ui::FitColumns(ColumnSpecs(), (int)L.rows.w, ColumnStretch());
    }
    return widths;
}

float ColumnWidth(int column) {
    const auto& types = ActiveColumnTypes();
    auto at = std::find(types.begin(), types.end(), column);
    const auto& widths = ColumnWidths();
    if (at != types.end() && (size_t)(at - types.begin()) < widths.size()) return (float)widths[at - types.begin()];
    int w = ActiveColumnWidths()[column];
    return S((float)(w > 0 ? w : ColumnAt(column).width));
}

uint64_t g_autoTabShown = 0;

std::vector<int> CurrentTabSlots() {
    int shown = -1;
    for (int i = 0; i < (int)g.playlists.size(); ++i)
        if (g_autoTabShown && g.playlists[i].identity == g_autoTabShown && g.playlists[i].kind == PlaylistKind::Auto) shown = i;
    return TabSlots(g.playlists, g.settings.groupAutoTabs, shown);
}

int TabOfPlaylistIndex(int index) { return TabOfPlaylist(g.playlists, L.tabSlots, index); }

bool IsAutoTab(int tab) { return IsAutoGroupTab(g.playlists, L.tabSlots, tab); }

std::string TabLabel(size_t tab) {
    if (tab >= L.tabSlots.size()) return {};
    return TabName(L.tabSlots[tab]) + (IsAutoTab((int)tab) ? " \xE2\x96\xBE" : "");  // ▾: it has a menu
}

std::string TabName(size_t i) {
    const auto& pl = g.playlists[i];
    std::string count;
    if (g.settings.layout.tabCounts) {
        if (pl.kind == PlaylistKind::Library || pl.kind == PlaylistKind::Auto || pl.kind == PlaylistKind::Inbox) {
            struct Count { uint32_t revision = UINT32_MAX; std::string rules; size_t value = 0; };
            static std::map<std::wstring, Count> counts;
            auto& cached = counts[pl.name];
            if (cached.revision != g_lib.Revision() || cached.rules != pl.rules) {
                cached.value = PlaylistTracks(pl).size();
                cached.revision = g_lib.Revision();
                cached.rules = pl.rules;
            }
            count = " (" + std::to_string(cached.value) + ")";
        } else count = " (" + std::to_string(pl.items.size()) + ")";
    }
    return (pl.kind == PlaylistKind::Auto ? "\xE2\x97\x87 " : "") + Utf8(pl.name) + count;

}

}  // namespace lx
