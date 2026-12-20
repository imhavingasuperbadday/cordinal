// The Linux window's input: hit testing, the mouse, the keyboard and the drags that reorder tracks.
#include "alternate_ui.h"
#include "big_ui.h"
#include "search_online_ui.h"
#include "shelf_ui.h"
#include "ui_internal.h"

namespace lx {

std::vector<SearchSuggestion> g_searchSuggest;
int g_searchSuggestSel = -1;

void UpdateLinuxSearchSuggest() {
    if (!g.searchFocused || InternetRadio().active || OnlineBrowseActive() || ShelfActive()) {
        g_searchSuggest.clear();
        g_searchSuggestSel = -1;
        return;
    }
    g_searchSuggest = SearchSuggestions(g_lib, g.search, 8);
    g_searchSuggestSel = -1;
}

void SaveLinuxSearchAsAutoPlaylist() {
    if (g.search.empty() || InternetRadio().active || OnlineBrowseActive()) return;
    AutoPlaylist a;
    if (!SearchToAutoPlaylist(g.search, a)) return;
    std::string rules = SerializeAutoPlaylist(a);
    std::wstring name = CleanPlaylistName(g.search);
    if (name.empty()) name = L"Search";
    if (name.size() > 60) name.resize(60);
    g.search.clear();
    g_searchSuggest.clear();
    g_searchSuggestSel = -1;
    for (size_t i = 0; i < g.playlists.size(); ++i) {
        if (g.playlists[i].kind != PlaylistKind::Auto || g.playlists[i].rules != rules) continue;
        SetActiveTab((int)i);
        return;
    }
    g.playlists.push_back(Playlist{UniquePlaylistName(g.playlists, name), {}, PlaylistKind::Auto, rules});
    g.libraryDirty = true;
    SetActiveTab((int)g.playlists.size() - 1);
}

int MenuHit(float x, float y, int* popup) {
    for (int k = (int)g_popups.size() - 1; k >= 0; --k) {
        const Popup& p = g_popups[k];
        if (!Rect{p.x, p.y, p.w, p.h}.In(x, y)) continue;
        *popup = k;
        for (size_t i = 0; i < p.items.size(); ++i)
            if (!p.items[i].separator && PopupItemRect(p, i).In(x, y)) return (int)i;
        return -1;
    }
    *popup = -1;
    return -1;
}

// Hovering an item with a submenu opens it beside the item; hovering another closes it.
void HoverMenu(int popup, int item) {
    if (popup < 0) return;
    Popup& p = g_popups[popup];
    if (p.hover == item) return;
    p.hover = item;
    g_popups.resize(popup + 1);
    if (item >= 0 && !p.items[item].sub.empty() && p.items[item].enabled) {
        Rect r = PopupItemRect(p, item);
        OpenPopup(r.R() - S(4), r.y - S(kMenuPad), p.items[item].sub, true);
    }
    g.redraw = true;
}

int BarItemAt(float x, float y) {
    for (size_t i = 0; i < L.barItems.size(); ++i)
        if (L.barItems[i].In(x, y)) return (int)i;
    return -1;
}

float Density() { return SDL_GetWindowPixelDensity(g.window); }

double SeekValueAt(float x, float y) {
    float inset = S(ui::kSliderInset);
    float value = SeekVertical() ? y - L.seek.y : x - L.seek.x;
    float length = SeekVertical() ? L.seek.h : L.seek.w;
    return std::clamp((double)(value - inset) / std::max(1.0f, length - 2 * inset), 0.0, 1.0) * TrackDuration();
}

std::string SectionTime(double seconds) {
    char text[32];
    int minutes = (int)(seconds / 60);
    snprintf(text, sizeof(text), "%d:%04.1f", minutes, seconds - minutes * 60.0);
    return text;
}

void OpenSectionMenu(float x, float y) {
    double duration = TrackDuration();
    if (g.playing == kNone || duration <= 0) return;
    g_sectionMenuTrack = g.playing;
    g_sectionMenuPos = SeekValueAt(x, y);
    PlaybackSection section = SectionOf(g.playing);
    bool marked = section.end - section.start > 0.05;
    std::string loop = marked ? "Loop " + SectionTime(section.start) + " to " + SectionTime(section.end) :
        "Loop this section (" + SectionTime(g_sectionMenuPos) + " to " + SectionTime(std::min(g_sectionMenuPos + 30, duration)) + ")";
    g_barOpen = -1;
    OpenPopup(x, y, {Item("Play from " + SectionTime(g_sectionMenuPos), kSectionPlay), Separator(),
                    Item(loop, kSectionLoop, {}, marked && section.on),
                    Item("Section starts here (" + SectionTime(g_sectionMenuPos) + ")", kSectionStart),
                    Item("Section ends here (" + SectionTime(g_sectionMenuPos) + ")", kSectionEnd),
                    Item("Clear section", kSectionClear, {}, false, marked)});
}

float VolumeAt(float x) {
    float inset = S(ui::kSliderInset);
    return std::clamp((x - L.volume.x - inset) / std::max(1.0f, L.volume.w - 2 * inset), 0.0f, 1.0f);
}

// The header's columns (column_layout.h, as on Windows in app_columns.cpp): a press on a divider
// resizes the column on its left; a press on a column sorts by it when released where it began, or
// drags it to a new place once it moves.
namespace {
std::vector<int> g_columnStart;  // the widths when a divider press began
int g_columnSlot = -1;           // a moving column's landing slot
}  // namespace

// The divider under the mouse, by the index of the column on its left, or -1.
int ColumnEdgeAt(float x, float y) {
    if (!L.header.In(x, y)) return -1;
    return ui::DividerAt(ColumnSpecs(), ColumnWidths(), (int)std::lround(x - L.header.x), (int)std::lround(S(4)),
                         ColumnStretch());
}

int ColumnAt(float x) { return ui::ColumnAtX(ColumnWidths(), (int)std::floor(x - L.header.x)); }

// The header column to light: the one pressed or moving, else the one hovered when it sorts or moves.
int HeaderHotColumn() {
    if (g_drag == Drag::ColumnPress || g_drag == Drag::ColumnMove) return g_dragColumn;
    if (g_drag != Drag::None || !g_popups.empty() || !L.header.In(g_mouseX, g_mouseY) || ColumnEdgeAt(g_mouseX, g_mouseY) >= 0)
        return -1;
    int column = ColumnAt(g_mouseX);
    if (column < 0) return -1;
    const auto specs = ColumnSpecs();
    return ui::SortsBy(specs[column].type) || !specs[column].fixed ? column : -1;
}

// Where a moving column would land, or -1.
float HeaderDropX() {
    if (g_drag != Drag::ColumnMove || g_columnSlot < 0) return -1;
    float x = L.header.x;
    const auto& widths = ColumnWidths();
    for (int i = 0; i < g_columnSlot && i < (int)widths.size(); ++i) x += widths[i];
    return x;
}

void SortBy(int c) {
    Playlist& pl = Active();
    // The playing indicator and # are not sort keys, as on Windows (app_playlists.cpp SortByColumn); a
    // third click goes back to the list's own order.
    if (!ui::SortsBy(c)) return;
    const ui::SortState next = ui::NextSort({pl.sortColumn, pl.sortAscending}, c, true);
    pl.sortColumn = next.column;
    pl.sortAscending = next.ascending;
    g.libraryDirty = true;
    RebuildRows();
}

void ClickGroup(int group, bool add) {
    if (group < 0 || group >= (int)g_groups.size()) return;
    const Group& gr = g_groups[group];
    if (!add) std::fill(g.selected.begin(), g.selected.end(), 0);
    for (int r = gr.first; r < gr.first + gr.count; ++r) g.selected[r] = 1;
    g.focus = g.anchor = gr.first;
}

void PrepareTrackDrag(float x, float y, int clicked, bool collapseOnClick) {
    g_trackDrag = {};
    // Any list's tracks can be dragged into the queue editor; only an editable one reorders.
    for (size_t i = 0; i < g.selected.size() && i < g.rowItems.size(); ++i)
        if (g.selected[i]) g_trackDrag.sources.push_back(g.rowItems[i]);
    g_trackDrag.ids = SelectedTracks();
    if (g_trackDrag.ids.empty()) return;
    if (!Active().identity) Active().identity = g_nextPlaylistIdentity++;
    g_trackDrag.playlist = Active().identity;
    g_trackDrag.snapshot = Active().items;
    g_trackDrag.pending = true;
    g_trackDrag.collapseOnClick = collapseOnClick;
    g_trackDrag.clicked = clicked;
    g_trackDrag.x = x;
    g_trackDrag.y = y;
}

int TrackDropTarget(float y) {
    if (g.rows.empty() || y < L.rows.y) return 0;
    if (y >= L.rows.B()) return (int)g.rows.size();
    int line = LineAt(y);
    if (line < 0) return (int)g.rows.size();
    if (g_lines[line].row == -2) return 0;
    if (g_lines[line].row < 0) return g_groups[g_lines[line].group].first;
    float top = L.rows.y + line * L.rowH - g.scroll;
    return std::clamp(g_lines[line].row + (y >= top + L.rowH / 2 ? 1 : 0), 0, (int)g.rows.size());
}

void MoveDraggedTracks() {
    if (!Active().Editable() || g_trackDrag.sources.empty() || g.rowItems.empty() || g_trackDrag.target < 0) return;
    if (Active().identity != g_trackDrag.playlist || Active().items != g_trackDrag.snapshot) {
        ShowMessage(L"The playlist changed while dragging; no tracks were moved.");
        return;
    }
    Playlist& pl = Active();
    const size_t n = pl.items.size();
    std::vector<size_t> order(n);
    std::iota(order.begin(), order.end(), 0);
    if (pl.sortColumn > 0 && pl.sortColumn < ColumnTotal()) {
        std::unordered_map<TrackId, std::wstring> keys;
        for (TrackId id : pl.items) {
            if (!g_lib.Contains(id)) return;
            keys.emplace(id, FormatTitle(ColumnAt(pl.sortColumn).sort, Lookup(id, false)));
        }
        std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
            int r = CompareNatural(keys[pl.items[a]], keys[pl.items[b]]);
            return pl.sortAscending ? r < 0 : r > 0;
        });
    }
    std::vector<size_t> sortedPosition(n);
    for (size_t i = 0; i < n; ++i) sortedPosition[order[i]] = i;
    size_t target = g_trackDrag.target < (int)g.rowItems.size() ? sortedPosition[g.rowItems[g_trackDrag.target]]
                                                                : sortedPosition[g.rowItems.back()] + 1;
    std::vector<char> selected(n, 0);
    for (size_t source : g_trackDrag.sources) if (source < n) selected[source] = 1;
    std::vector<size_t> moved, kept;
    size_t insertion = 0;
    for (size_t i = 0; i < n; ++i) {
        if (selected[order[i]]) moved.push_back(order[i]);
        else { if (i < target) ++insertion; kept.push_back(order[i]); }
    }
    if (moved.empty()) return;
    kept.insert(kept.begin() + (ptrdiff_t)insertion, moved.begin(), moved.end());
    if (kept == order) return;
    std::vector<size_t> mapping(n);
    std::vector<char> movedNew(n, 0);
    std::vector<TrackId> items;
    items.reserve(n);
    for (size_t i = 0; i < n; ++i) {
        mapping[kept[i]] = i;
        movedNew[i] = selected[kept[i]];
        items.push_back(pl.items[kept[i]]);
    }
    pl.items.swap(items);
    RecordPlaylistEdit(pl, std::move(items), L"move");
    pl.sortColumn = -1;
    pl.sortAscending = true;
    if (pl.kind == PlaylistKind::NowPlaying) RemapNowPlaying(mapping);
    g.libraryDirty = true;
    g.rows.clear(); g.rowItems.clear(); g.selected.clear(); g.focus = g.anchor = -1;
    RebuildRows();
    for (size_t i = 0; i < g.rowItems.size(); ++i)
        if (movedNew[g.rowItems[i]]) {
            g.selected[i] = 1;
            if (g.focus < 0) g.focus = g.anchor = (int)i;
        }
    if (g.focus >= 0) EnsureVisible(g.focus);
}

static uint64_t pressedFolder;

namespace {
void CancelFolderItemDrag() {
    if (!g_folderDrag.pending && !g_folderDrag.dragging) return;
    const bool captured = g_folderDrag.dragging;
    g_folderDrag = {};
    if (captured) SDL_CaptureMouse(false);
    g.redraw = true;
}

void UpdateFolderItemDrag(float x, float y) {
    auto& d = g_folderDrag;
    d.dropFolder = d.reorderFolder = d.reorderPos = d.dropLine = -1;
    d.dropAfter = d.dropLibrary = false;
    if (d.dragging && L.rows.h > 0) {
        if (y < L.rows.y + S(18) && g.scroll > 0) {
            g.scroll = std::max(0.f, g.scroll - L.rowH);
            g.redraw = true;
        } else if (y > L.rows.B() - S(18) && g.scroll < MaxScroll()) {
            g.scroll = std::min(MaxScroll(), g.scroll + L.rowH);
            g.redraw = true;
        }
    }
    if (x < L.rows.x || x >= L.rows.R() || y < L.rows.y) return;
    const int line = y < L.rows.B() ? LineAt(y) : -1;
    if (line >= 0) {
        const Line& ln = g_lines[line];
        if (ln.row != -2) {
            if (g.active == 0) d.dropLibrary = true;
            return;
        }
        if (ln.group < 0 || ln.group >= (int)g.playlists.size() || !g.playlists[ln.group].Folder()) return;
        const int src = FolderIndexByIdentity(d.identity);
        if (ln.group == src) {
            if (ln.part == -1) return;
            const float top = L.rows.y + (float)line * L.rowH - g.scroll;
            const bool after = y >= top + L.rowH * 0.5f;
            int pos;
            if (ln.part == -2) pos = after ? ln.runStart + ln.runCount : ln.runStart;
            else pos = ln.part + (after ? 1 : 0);
            d.reorderFolder = src;
            d.reorderPos = std::clamp(pos, 0, (int)g.playlists[src].items.size());
            d.dropLine = line;
            d.dropAfter = after;
        } else {
            d.dropFolder = ln.group;
        }
    } else if (g.active == 0) {
        d.dropLibrary = true;
    }
}
}  // namespace

void MouseDown(const SDL_MouseButtonEvent& e) {
    pressedFolder = 0;
    float x = e.x * Density(), y = e.y * Density();
    g_mouseX = x;
    g_mouseY = y;
    SetListAtmospherePointer(x, y, true);
    g.redraw = true;
    bool onFolderItem = false;
    if (!CanvasActive() && L.rows.In(x, y)) {
        const int line = LineAt(y);
        if (line >= 0 && g_lines[line].row == -2 && g_lines[line].part != -1) onFolderItem = true;
    }
    if (!onFolderItem) ClearFolderSelection();
    // A click takes the keys from the input method's composition: the compositor commits or
    // drops its preedit of its own, so what was shown here goes now.
    g_preedit.clear(), g_preeditCursor = g_preeditLen = 0;
    if (g_exclude.open) {
        if (e.button == SDL_BUTTON_LEFT && g_exclude.confirm.In(x, y)) ConfirmExclude(true);
        else if (e.button == SDL_BUTTON_LEFT && g_exclude.cancel.In(x, y)) ConfirmExclude(false);
        return;
    }
    if (g_recent.open) {
        if (e.button == SDL_BUTTON_LEFT) RecentAdditionsClick(x, y);
        return;
    }
    if (g_renameIndex >= 0) {
        int tab = TabOfPlaylistIndex(g_renameIndex);
        if (tab >= 0 && tab < (int)L.tabRects.size() && L.tabRects[tab].In(x, y)) return;
        EndRename(true);
    }
    if (PanelOpen()) {
        PanelMouseDown(x, y, e.button, e.clicks);
        return;
    }
    if (g_web.open) { if (e.button == SDL_BUTTON_LEFT) WebClick(x, y); return; }
    if (g_aboutOpen) {
        if (e.button == SDL_BUTTON_LEFT) AboutClick(x, y);
        else g_aboutOpen = false;
        return;
    }
    if (g_dataCachesOpen) {
        if (e.button == SDL_BUTTON_LEFT) DataCachesClick(x, y);
        else g_dataCachesOpen = false;
        return;
    }
    if (g_relocateOpen) {
        if (e.button == SDL_BUTTON_LEFT) RelocateClick(x, y);
        else g_relocateOpen = false;
        return;
    }
    if (g_folders.open) {
        if (e.button == SDL_BUTTON_LEFT) FoldersClick(x, y);
        return;
    }
    if (!g_popups.empty()) {
        int popup = -1, hit = MenuHit(x, y, &popup);
        int bar = BarItemAt(x, y);
        if (popup >= 0) {
            if (hit >= 0 && g_popups[popup].items[hit].sub.empty() && g_popups[popup].items[hit].enabled) {
                MenuItem item = g_popups[popup].items[hit];
                CloseMenus();
                RunAction(item);
            }
            return;
        }
        bool same = bar >= 0 && bar == g_barOpen;
        CloseMenus();
        if (bar >= 0 && !same) OpenBarMenu(bar);
        return;
    }
    if (int bar = BarItemAt(x, y); bar >= 0) {
        OpenBarMenu(bar);
        return;
    }
    if (e.button == SDL_BUTTON_LEFT && LayoutBarMouseDown(x, y)) return;
    if (QuickBarMouseDown(x, y, e.button)) return;
    if (SpotifyMode() && SpotifyMouseDown(x, y, e.button, e.clicks)) return;
    if (e.button == SDL_BUTTON_LEFT && L.sideSplit.w > 0 && L.sideSplit.In(x, y)) {
        g_drag = Drag::SideSplit;
        g_dragStart = x;
        g_dragStartValue = (float)g.settings.layout.sideWidth;
        SDL_CaptureMouse(true);
        return;
    }
    if (AlternateMouseDown(x, y, e.button, e.clicks)) return;
    if (PresentationMouseDown(x, y, e.button, e.clicks)) return;
    if (e.button == SDL_BUTTON_LEFT && g.searchFocused && !g_searchSuggest.empty() && L.search.w > 0 && !InternetRadio().active) {
        float w = std::max(L.search.w, S(260));
        float sx = std::min(L.search.x, L.search.R() - w);
        if (sx < 0) sx = L.search.x;
        float rowH = S(24);
        Rect pop{sx, L.search.B() + S(1), w, (float)g_searchSuggest.size() * rowH};
        if (pop.In(x, y)) {
            int idx = (int)((y - pop.y) / rowH);
            if (idx >= 0 && idx < (int)g_searchSuggest.size()) {
                g.search = ApplySearchSuggestion(g.search, g_searchSuggest[idx].insert);
                RebuildRows();
                OnlineSearchQueryChanged(g.search);
                UpdateLinuxSearchSuggest();
                g.redraw = true;
            }
            return;
        }
    }
    if (e.button == SDL_BUTTON_LEFT && !g.search.empty() && !InternetRadio().active && !OnlineBrowseActive() && L.search.w > 0) {
        Rect saveR{L.search.R() - L.search.h, L.search.y + S(1), L.search.h - S(1), L.search.h - S(2)};
        if (saveR.In(x, y)) {
            SaveLinuxSearchAsAutoPlaylist();
            g.redraw = true;
            return;
        }
    }
    bool wasSearch = g.searchFocused;
    g.searchFocused = L.search.In(x, y);
    if (g.searchFocused && InternetRadio().active) InternetRadio().filterFocus = 0;
    if (g.searchFocused != wasSearch) {
        if (g.searchFocused) { SDL_StartTextInput(g.window); UpdateLinuxSearchSuggest(); }
        else { SDL_StopTextInput(g.window); g_searchSuggest.clear(); g_searchSuggestSel = -1; }
    }
    if (StartupReviewMouseDown(x, y, e.button)) return;
    if (e.button == SDL_BUTTON_LEFT && ToastMouseDown(x, y)) return;
    if (e.button == SDL_BUTTON_LEFT && L.lyrics.In(x, y)) {
        LyricsMouseDown(x, y, e.clicks);
        return;
    }
    if (e.button == SDL_BUTTON_RIGHT && L.lyrics.In(x, y)) {
        OpenLyricsMenu(x, y);
        return;
    }
    if (QueueMouseDown(x, y, e.button, e.clicks, SDL_GetModState())) return;
    if (!L.browser.In(x, y)) BrowserBlur();
    if (OnlineBrowseActive() && OnlineBrowseMouseDown(x, y, e.button, e.clicks)) return;
    if (ShelfActive() && ShelfMouseDown(x, y, e.button, e.clicks)) return;
    if (!InternetRadio().active && !OnlineBrowseActive() && !ShelfActive() && OnlineSearchMouseDown(x, y, e.button, e.clicks)) return;
    int folderHit = FolderAt(x, y);
    if (L.folderPane.In(x, y) || folderHit >= 0) {
        const int line = (!CanvasActive() && L.rows.In(x, y)) ? LineAt(y) : -1;
        const bool inlineFolder = !CanvasActive() && line >= 0 && line < (int)g_lines.size() && g_lines[line].row == -2;
        if (inlineFolder && folderHit >= 0 && g_lines[line].part != -1) {
            const Line ln = g_lines[line];
            Playlist& pl = g.playlists[folderHit];
            const int lo = ln.part == -2 ? ln.runStart : ln.part;
            const int hi = ln.part == -2 ? ln.runStart + ln.runCount - 1 : ln.part;
            if (lo < 0 || hi < lo || hi >= (int)pl.items.size()) return;
            if (e.button == SDL_BUTTON_RIGHT) {
                bool alreadySel = pl.identity == folderSelIdentity;
                if (alreadySel)
                    for (int k = lo; k <= hi; ++k)
                        if (!folderSel.count(k)) { alreadySel = false; break; }
                if (!alreadySel) {
                    folderSelIdentity = pl.identity;
                    folderSel.clear();
                    folderAnchor = lo;
                    for (int k = lo; k <= hi; ++k) folderSel.insert(k);
                    g.redraw = true;
                }
                OpenFolderItemMenu(x, y, folderHit);
                return;
            }
            if (e.button != SDL_BUTTON_LEFT) return;
            const SDL_Keymod mod = SDL_GetModState();
            const bool ctrl = (mod & SDL_KMOD_CTRL) != 0, shift = (mod & SDL_KMOD_SHIFT) != 0;
            const bool alreadySel = pl.identity == folderSelIdentity && folderSel.count(lo) != 0;
            if (pl.identity != folderSelIdentity) { folderSel.clear(); folderAnchor = -1; }
            folderSelIdentity = pl.identity;
            if (shift && folderAnchor >= 0) {
                if (!ctrl) folderSel.clear();
                const int a = std::min(folderAnchor, lo), b = std::max(folderAnchor, hi);
                for (int k = a; k <= b; ++k) folderSel.insert(k);
            } else if (ctrl) {
                bool allIn = true;
                for (int k = lo; k <= hi; ++k)
                    if (!folderSel.count(k)) { allIn = false; break; }
                for (int k = lo; k <= hi; ++k)
                    if (allIn) folderSel.erase(k);
                    else folderSel.insert(k);
                folderAnchor = lo;
            } else if (!alreadySel) {
                folderSel.clear();
                for (int k = lo; k <= hi; ++k) folderSel.insert(k);
                folderAnchor = lo;
            }
            g.redraw = true;
            if (e.clicks >= 2) {
                CancelFolderItemDrag();
                PlayTracks(pl.items, lo);
                return;
            }
            CancelFolderItemDrag();
            g_folderDrag = {};
            g_folderDrag.pending = true;
            g_folderDrag.identity = pl.identity;
            g_folderDrag.pressIndex = lo;
            g_folderDrag.x = x;
            g_folderDrag.y = y;
            g_folderDrag.wasSelected = alreadySel;
            g_folderDrag.album = ln.part == -2;
            g_folderDrag.simpleClick = !(ctrl || shift);
            return;
        }
        const bool headerHit = inlineFolder || CanvasActive() || L.folderPane.In(x, y);
        if (folderHit < 0) {
            if (e.button == SDL_BUTTON_LEFT && y < L.folderPane.y + S(kFolderRowHeight))
                RunAction(Item("New folder", kNewFolder));
        } else if (headerHit && e.button == SDL_BUTTON_RIGHT) {
            OpenFolderHeaderMenu(x, y, folderHit);
        } else if (headerHit && e.button == SDL_BUTTON_LEFT) {
            if (CanvasActive() ? x < L.folderPane.x + S(28) : x >= L.rows.x + S(24) && x < L.rows.x + S(52)) {
                g.playlists[folderHit].CycleColor();
                g.libraryDirty = g.redraw = true;
            } else {
                if (!g.playlists[folderHit].identity) g.playlists[folderHit].identity = g_nextPlaylistIdentity++;
                pressedFolder = g.playlists[folderHit].identity;
                SDL_CaptureMouse(true);
            }
        }
        return;
    }
    if (e.button == SDL_BUTTON_RIGHT) {
        if (L.tabs.In(x, y)) {
            for (size_t t = 0; t < L.tabRects.size() && t < L.tabSlots.size(); ++t) {
                if (!L.tabRects[t].In(x, y)) continue;
                SetActiveTab(L.tabSlots[t]);
                std::vector<MenuItem> menu{Item("New playlist", kNewPl), Item("New folder", kNewFolder)};
                if (Active().Folder()) {
                    auto create = Submenu("New", std::move(menu));
                    menu = {std::move(create), Item("Favorites", kMix)};
                    if (Active().FolderShortcut()) menu.push_back(Item("Open as Tab", kPinFolder));
                    else menu.push_back(Item("Close tab", kClosePl));
                    menu.push_back(Item("Change folder color", kFolderColor));
                    menu.push_back(Item("Rename", kRenamePl));
                    menu.push_back(Submenu("Move tab", {
                        Item("Move left", kMovePlLeft, {}, false, g.active > 1),
                        Item("Move right", kMovePlRight, {}, false, g.active > 0 && g.active + 1 < (int)g.playlists.size())}));
                    menu.push_back(Item("Delete folder", kDeleteFolder));
                } else menu.push_back(Item("Favorites", kMix));
                OpenPopup(x, y, std::move(menu));
                return;
            }
        }
        if ((InternetRadio().active || OnlineBrowseActive() || ShelfActive()) && L.list.In(x, y)) return;
        if (L.buttons[kBtnResume].In(x, y) && g.settings.resumeOn) { OpenComebacks(false); return; }  // the remembered songs
        if (L.cover.w > 0 && L.cover.In(x, y) && g_coverFor != kNone && g_lib.Contains(g_coverFor)) {
            OpenCoverMenu(x, y, g_coverFor);
            return;
        }
        if (L.player.In(x, y) && !L.seek.In(x, y)) {
            g_barOpen = -1;
            OpenPopup(x, y, FullBarMenu(ui::kLayoutMenu, true));
            return;
        }
        if (L.seek.In(x, y) && g.playing != kNone) { OpenSectionMenu(x, y); return; }
        if (L.browser.In(x, y)) { BrowserMouseDown(L.browser, x, y, e.button, e.clicks, SDL_GetModState()); return; }
        if (CanvasActive() && L.list.In(x, y)) { CanvasMouseDown(L.list, x, y, e.button, e.clicks, SDL_GetModState()); return; }
        int line = L.rows.In(x, y) ? LineAt(y) : -1;
        if (line >= 0 && g_lines[line].row == -1 && g.settings.theme != ThemeMode::Foobar) {
            int group = g_lines[line].group;
            float top = L.rows.y + (line - g_lines[line].part) * L.rowH - g.scroll;
            if (GroupCoverRect(top).In(x, y) && group >= 0 && group < (int)g_groups.size() &&
                g_groups[group].first < g.rows.size()) {
                TrackId id = g.rows[g_groups[group].first];
                if (g_lib.Contains(id)) {
                    OpenCoverMenu(x, y, id);
                    return;
                }
            }
        } else if (line >= 0 && g_lines[line].row >= 0) {
            int row = g_lines[line].row;
            if (!g.selected[row]) SelectOnly(row);
            g.focus = row;
            OpenRowMenu(x, y);
        } else if (L.header.In(x, y)) {
            OpenHeaderMenu(x, y);
        }
        return;
    }
    if (e.button == SDL_BUTTON_MIDDLE && L.onlineTab.In(x, y)) { CloseOnlineBrowse(); return; }
    if (e.button == SDL_BUTTON_MIDDLE && L.radioTab.In(x, y)) { CloseRadio(); return; }
    if (e.button != SDL_BUTTON_LEFT) return;
    if (L.grip.In(x, y)) {
        g_drag = Drag::Dock;
        g_dragStart = x;
        g_dragStartValue = y;
        SDL_CaptureMouse(true);
    }
    else if (L.buttons[kBtnPrev].In(x, y)) Previous();
    else if (L.buttons[kBtnPlay].In(x, y)) TogglePause();
    else if (L.buttons[kBtnNext].In(x, y)) Next();
    else if (L.buttons[kBtnShuffle].In(x, y)) ToggleShuffle();
    else if (L.buttons[kBtnRepeat].In(x, y)) CycleRepeat();
    else if (L.buttons[kBtnResume].In(x, y)) SetResumeOn(!g.settings.resumeOn);
    else if (L.chip.w > 0 && L.chip.In(x, y)) OpenPoints();
    else if (L.cover.In(x, y) || L.title.In(x, y)) {
        if (!Resume()) RevealPlaying();
    } else if (L.subtitle.In(x, y)) {
        if (!Resume()) {
            bool shift = (SDL_GetModState() & SDL_KMOD_SHIFT) != 0;
            RunAction(Item("", shift ? kPlayingShowArtist : kPlayingShowAlbum));
        }
    }
    else if (Rect{L.speaker.x, L.volume.y, L.speaker.w, L.volume.h}.In(x, y)) ToggleMute();
    else if (L.volume.In(x, y) && g.settings.softwareVolume) {  // off: the system sets the level
        g_drag = Drag::Volume;
        g_muteVolume = 0;
        SetVolume(VolumeAt(x));
    } else if (L.seek.In(x, y) && g.playing != kNone) {
        g_drag = Drag::Seek;
        g_seekPreview = SeekValueAt(x, y);
    } else if (L.onlineTab.In(x, y)) {
        Rect close{L.onlineTab.R() - S(22), L.onlineTab.y + S(3), S(19), L.onlineTab.h - S(6)};
        if (close.In(x, y)) CloseOnlineBrowse(); else OpenOnlineBrowse(false);
    } else if (L.shelfTab.In(x, y)) {
        ToggleShelf();
    } else if (L.radioTab.In(x, y)) {
        Rect close{L.radioTab.R() - S(22), L.radioTab.y + S(3), S(19), L.radioTab.h - S(6)};
        if (close.In(x, y)) CloseRadio(); else OpenRadio();
    } else if (InternetRadio().active && L.list.In(x, y)) {
        auto& radio = InternetRadio();
        if (L.radioSaved.In(x, y)) { radio.filterFocus = 0; RadioSetMode(false); }
        else if (L.radioDiscover.In(x, y)) { radio.filterFocus = 0; RadioSetMode(true); }
        else if (L.radioGenre.In(x, y) || L.radioCountry.In(x, y) || L.radioState.In(x, y)) {
            radio.filterFocus = L.radioGenre.In(x, y) ? 1 : L.radioCountry.In(x, y) ? 2 : 3;
            radio.editSelectAll = false; SDL_StartTextInput(g.window);
        } else if (L.radioSearch.In(x, y)) {
            radio.filterFocus = 0;
            if (!radio.discover) RadioSetMode(true); else RadioSearch();
        } else {
            radio.filterFocus = 0;
            for (int i = 0; i < (int)radio.rows.size(); ++i) {
                Rect r = RadioCard(i);
                if (!L.radioGrid.In(x, y) || !r.In(x, y)) continue;
                radio.selected = i;
                if (x >= r.R() - S(32) && y < r.y + S(32)) { if (e.clicks < 2) RadioToggleFavorite(i); }
                else if (e.clicks >= 2) RadioPlay(i);
                break;
            }
        }
    } else if (L.viewRow.h > 0 && L.viewRow.In(x, y)) {
        for (int i = 0; i < kViewButtons; ++i)
            if (L.views[i].In(x, y)) {
                if (i < (int)LibraryMode::Count) SetLibraryMode((LibraryMode)i);
                else ToggleBrowser();
            }
    } else if (L.filterRow.h > 0 && L.filterRow.In(x, y)) {
        float px = L.filterRow.x + S(8), bh = S(20), by = L.filterRow.y + (L.filterRow.h - bh) / 2;
        for (int i = 0; i < (int)std::size(ui::kQuickFilters); ++i) {
            float bw = TextWidth(Font::Normal, ui::kQuickFilters[i].label) + S(14);
            if (px + bw > L.filterRow.R() - S(8)) break;
            if (Rect{px, by, bw, bh}.In(x, y)) {
                MenuItem it = Item("", kQuickFilterPick);
                it.arg = i;
                RunAction(it);
                return;
            }
            px += bw + S(5);
        }
    } else if (L.libPlaylists.h > 0 && L.libPlaylists.In(x, y)) {
        const float bh = S(24), by = L.libPlaylists.y + (L.libPlaylists.h - bh) / 2;
        float px = L.libPlaylists.x + S(8) + TextWidth(Font::Bold, "Playlists") + S(10);
        for (int i = 1; i < (int)g.playlists.size(); ++i) {
            const Playlist& pl = g.playlists[i];
            if (pl.kind == PlaylistKind::Library || pl.kind == PlaylistKind::Inbox ||
                pl.kind == PlaylistKind::NowPlaying || pl.Folder())
                continue;
            std::string lbl = Utf8(pl.name);
            if (!pl.items.empty()) lbl += " · " + std::to_string(pl.items.size());
            float bw = std::min(S(210), TextWidth(Font::Normal, lbl) + S(18));
            if (px + bw + S(34) > L.libPlaylists.R() - S(6)) break;
            if (Rect{px, by, bw, bh}.In(x, y)) {
                SetActiveTab(i);
                return;
            }
            px += bw + S(6);
        }
        if (Rect{px, by, S(26), bh}.In(x, y)) {
            NewPlaylist();
            return;
        }
    } else if (L.splitter.h > 0 && L.splitter.In(x, y)) {
        g_drag = Drag::Splitter;
        g_dragStart = y;
        g_dragStartValue = L.browser.h;
    } else if (L.browser.In(x, y)) {
        BrowserMouseDown(L.browser, x, y, e.button, e.clicks, SDL_GetModState());
    } else if (CanvasActive() && L.list.In(x, y)) {
        CanvasMouseDown(L.list, x, y, e.button, e.clicks, SDL_GetModState());
        if (L.folderPane.w && e.button == SDL_BUTTON_LEFT && e.clicks == 1) PrepareTrackDrag(x, y, -1, false);
    } else if (L.scrollbar.w > 0 && L.scrollbar.In(x, y)) {
        g_drag = Drag::Scroll;
        g_dragStart = y;
        g_dragStartValue = g.scroll;
    } else if (int edge = ColumnEdgeAt(x, y); edge >= 0) {
        g_drag = Drag::ColumnEdge;
        g_dragColumn = edge;
        g_dragStart = x;
        g_columnStart = ColumnWidths();
    } else if (L.header.In(x, y)) {
        if (int col = ColumnAt(x); col >= 0) {
            g_drag = Drag::ColumnPress;
            g_dragColumn = col;
            g_dragStart = x;
            g_columnSlot = -1;
        }
    } else if (L.tabs.In(x, y)) {
        for (size_t t = 0; t < L.tabRects.size() && t < L.tabSlots.size(); ++t)
            if (L.tabRects[t].In(x, y)) {
                const int i = L.tabSlots[t];
                Rect close{L.tabRects[t].R() - S(22), L.tabRects[t].y + S(3), S(19), L.tabRects[t].h - S(6)};
                if (g.playlists[i].Folder() && x < L.tabRects[t].x + S(23)) {
                    g.playlists[i].CycleColor();
                    g.libraryDirty = g.redraw = true;
                } else if (IsAutoTab((int)t) && i == g.active && !InternetRadio().active) OpenAutoTabMenu((int)t);
                else if (close.In(x, y) && !IsAutoTab((int)t) && !g.playlists[i].FolderShortcut() &&
                         (g.playlists[i].kind == PlaylistKind::Static || g.playlists[i].kind == PlaylistKind::Auto))
                    ClosePlaylist(i, true);
                else SetActiveTab(i);
                break;
            }
    } else if (L.rows.In(x, y)) {
        int line = L.rows.In(x, y) ? LineAt(y) : -1;
        SDL_Keymod mod = SDL_GetModState();
        if (line < 0) {
            SelectOnly(-1);
            return;
        }
        if (g_lines[line].row == -1) {
            int group = g_lines[line].group;
            float top = L.rows.y + (line - g_lines[line].part) * L.rowH - g.scroll;
            if (g.settings.theme != ThemeMode::Foobar && GroupToggleRect(top).In(x, y)) {
                ToggleGroupCollapse(group);
                g_lastClick = 0;
                return;
            }
            ClickGroup(group, mod & SDL_KMOD_CTRL);  // a header selects its album
            PrepareTrackDrag(x, y, -1, false);
            return;
        }
        int row = g_lines[line].row;
        int column = ColumnAt(x);
        if (column >= 0 && ActiveColumnTypes()[column] == ui::kColRating && !(mod & (SDL_KMOD_CTRL | SDL_KMOD_SHIFT))) {
            float left = L.rows.x;
            for (int i = 0; i < column; ++i) left += ColumnWidth(ActiveColumnTypes()[i]);
            float width = std::max(TextWidth(Font::Normal, "\xE2\x98\x85"), 1.0f);
            double stars = (x - left - S(4)) / width;
            if (stars >= -0.2 && stars <= 5.4) {
                TrackId id = g.rows[row];
                uint8_t rating = (uint8_t)(std::clamp((int)std::ceil(stars * 2), 1, 10) * 10);
                if (g_lib[id].rating == rating) rating = 0;
                SelectOnly(row);
                SetRating({id}, rating);
                g_lastClick = 0;
                return;
            }
        }
        if (column >= 0 && ActiveColumnTypes()[column] == ui::kColMood && !(mod & (SDL_KMOD_CTRL | SDL_KMOD_SHIFT))) {
            float left = L.rows.x;
            for (int i = 0; i < column; ++i) left += ColumnWidth(ActiveColumnTypes()[i]);
            float cw = ColumnWidth(ui::kColMood);
            float x0 = left + S(4), x1 = left + cw - S(4);
            TrackId id = g.rows[row];
            double dur = g_lib[id].Duration();
            if (x1 > x0 && x >= x0 && x < x1 && dur > 0) {
                double target = std::clamp((double)(x - x0) / (double)(x1 - x0), 0.0, 1.0) * dur;
                SelectOnly(row);
                if (id == g.playing && !RadioPlaying()) SeekTo(target);
                else {
                    PlayRow(row);
                    SeekTo(target);
                }
                g_lastClick = 0;
                return;
            }
        }
        bool selected = g.selected[row];
        uint64_t now = SDL_GetTicks();
        if (now - g_lastClick < 400 && g_lastClickLine == line && !(mod & (SDL_KMOD_CTRL | SDL_KMOD_SHIFT))) {
            g_trackDrag = {};
            PlayRow(row);
            g_lastClick = 0;
            return;
        }
        g_lastClick = now;
        g_lastClickLine = line;
        if (mod & SDL_KMOD_SHIFT) {
            SelectRange(g.anchor >= 0 ? g.anchor : row, row);
            g.focus = row;
        } else if (mod & SDL_KMOD_CTRL) {
            g.selected[row] = !g.selected[row];
            g.focus = g.anchor = row;
        } else if (!selected || !Active().Editable()) {
            SelectOnly(row);
        }
        if (g.selected[row]) PrepareTrackDrag(x, y, row, selected && !(mod & (SDL_KMOD_CTRL | SDL_KMOD_SHIFT)));
    }
}

void MouseMove(const SDL_MouseMotionEvent& e) {
    float x = e.x * Density(), y = e.y * Density();
    g_mouseX = x;
    g_mouseY = y;
    SetListAtmospherePointer(x, y, true);
    g.redraw = true;
    if (g_folderDrag.pending || g_folderDrag.dragging) {
        if (g_folderDrag.pending && (e.state & SDL_BUTTON_LMASK) &&
            (std::fabs(x - g_folderDrag.x) >= S(4) || std::fabs(y - g_folderDrag.y) >= S(4))) {
            const int src = FolderIndexByIdentity(g_folderDrag.identity);
            if (src >= 0) {
                auto indices = SortedFolderSelection(src);
                if (indices.empty() && g_folderDrag.pressIndex >= 0) indices = {g_folderDrag.pressIndex};
                if (!indices.empty()) {
                    g_folderDrag.indices = std::move(indices);
                    g_folderDrag.dragging = true;
                    SDL_CaptureMouse(true);
                }
            }
            if (!g_folderDrag.dragging) CancelFolderItemDrag();
        }
        if (g_folderDrag.dragging) {
            UpdateFolderItemDrag(x, y);
            return;
        }
        if (g_folderDrag.pending) return;
    }
    if (g_trackDrag.pending && (e.state & SDL_BUTTON_LMASK) &&
        (std::fabs(x - g_trackDrag.x) >= S(4) || std::fabs(y - g_trackDrag.y) >= S(4))) {
        g_trackDrag.pending = false;
        g_drag = Drag::Tracks;
        g_lastClick = 0;
        g_lastClickLine = -1;
        SDL_CaptureMouse(true);
    }
    if (g_drag == Drag::Tracks) {
        // Over the queue editor the tracks would be queued; a list that can't be reordered only queues.
        g_trackDrag.target = QueueDropSlot(x, y) < 0 && !L.folderPane.In(x, y) && Active().Editable() ? TrackDropTarget(y) : -1;
        return;
    }
    if (QueueMouseMove(x, y)) return;
    if (PanelOpen()) {
        PanelMouseMove(x, y);
        static SDL_Cursor* arrow = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_DEFAULT);
        static SDL_Cursor* ibeam = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_TEXT);
        SDL_SetCursor(PanelWantsText(x, y) ? ibeam : arrow);
        return;
    }
    if (!g_popups.empty()) {
        int popup = -1, hit = MenuHit(x, y, &popup);
        if (popup >= 0) HoverMenu(popup, hit);
        else if (int bar = BarItemAt(x, y); bar >= 0 && g_barOpen >= 0 && bar != g_barOpen) OpenBarMenu(bar);
        return;
    }
    if (PresentationMouseMove(x, y, (e.state & SDL_BUTTON_LMASK) != 0)) return;
    switch (g_drag) {
        case Drag::Dock: break;
        case Drag::Volume: SetVolume(VolumeAt(x)); break;
        case Drag::Seek: g_seekPreview = SeekValueAt(x, y); break;
        case Drag::Scroll: {
            float thumbH = std::max(S(24), L.scrollbar.h * L.rows.h / std::max(1.0f, ContentHeight()));
            float room = std::max(1.0f, L.scrollbar.h - S(34) - thumbH);
            g.scroll = g_dragStartValue + (y - g_dragStart) / room * MaxScroll();
            ClampScroll();
            break;
        }
        case Drag::ColumnEdge: {
            // The dragged column keeps its new width; beside Apollo's Title (the room left) the next one does.
            const auto specs = ColumnSpecs();
            const int stretch = ColumnStretch();
            auto widths = ui::DragDivider(specs, g_columnStart, g_dragColumn, (int)std::lround(x - g_dragStart), stretch);
            int i = g_dragColumn == stretch ? g_dragColumn + 1 : g_dragColumn;
            if (i >= 0 && i < (int)widths.size() && !specs[i].fixed)
                ActiveColumnWidths()[specs[i].type] = std::max(1, (int)std::lround(widths[i] / g.scale));
            break;
        }
        case Drag::ColumnPress:
            if (std::fabs(x - g_dragStart) < S(4) || ColumnSpecs()[g_dragColumn].fixed) break;
            g_drag = Drag::ColumnMove;
            [[fallthrough]];
        case Drag::ColumnMove:
            g_columnSlot = ui::DropSlot(ColumnSpecs(), ColumnWidths(), (int)std::lround(x - L.header.x));
            break;
        case Drag::Tracks: break;
        case Drag::Splitter: SetBrowserHeight(g_dragStartValue + y - g_dragStart); break;
        case Drag::SideSplit: {
            float delta = (x - g_dragStart) / g.scale;
            if (!g.settings.layout.panelsLeft) delta = -delta;
            int nextW = std::clamp((int)std::lround(g_dragStartValue + delta), 180, 480);
            if (nextW != g.settings.layout.sideWidth) {
                g.settings.layout.sideWidth = nextW;
                g.redraw = true;
            }
            break;
        }
        case Drag::None: {
            if (L.sideSplit.w > 0 && L.sideSplit.In(x, y)) {
                static SDL_Cursor* sideCur = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_EW_RESIZE);
                SDL_SetCursor(sideCur);
                break;
            }
            if (L.splitter.h > 0 && L.splitter.In(x, y)) {
                static SDL_Cursor* rows = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_NS_RESIZE);
                SDL_SetCursor(rows);
                break;
            }
            if (CanvasActive() && L.list.In(x, y)) {
                static SDL_Cursor* hand = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_POINTER);
                static SDL_Cursor* plain = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_DEFAULT);
                SDL_SetCursor(CanvasWantsHand(L.list, x, y) ? hand : plain);
                break;
            }
            bool edge = ColumnEdgeAt(x, y) >= 0;
            static SDL_Cursor* resize = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_EW_RESIZE);
            static SDL_Cursor* arrow = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_DEFAULT);
            static SDL_Cursor* ibeam = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_TEXT);
            SDL_SetCursor(edge ? resize : L.search.In(x, y) ? ibeam : arrow);
            break;
        }
    }
}

void MouseUp(const SDL_MouseButtonEvent& e) {
    if (e.button == SDL_BUTTON_LEFT && (g_folderDrag.pending || g_folderDrag.dragging)) {
        const FolderDragState d = g_folderDrag;
        const bool wasDragging = d.dragging;
        g_folderDrag = {};
        if (wasDragging) SDL_CaptureMouse(false);
        if (!wasDragging) {
            if (!d.album && d.simpleClick && d.wasSelected && folderSel.size() > 1) {
                const int fi = FolderIndexByIdentity(d.identity);
                if (fi >= 0 && d.pressIndex >= 0 && d.pressIndex < (int)g.playlists[fi].items.size()) {
                    folderSelIdentity = d.identity;
                    folderSel = {d.pressIndex};
                    folderAnchor = d.pressIndex;
                    g.redraw = true;
                }
            }
            return;
        }
        const int src = FolderIndexByIdentity(d.identity);
        if (src >= 0) {
            std::vector<int> indices = folderSelIdentity == d.identity ? SortedFolderSelection(src) : d.indices;
            if (indices.empty()) indices = d.indices;
            if (!indices.empty()) {
                if (d.reorderFolder == src && d.reorderPos >= 0) {
                    MoveFolderBlock(src, indices, d.reorderPos);
                } else if (d.dropFolder >= 0 && d.dropFolder != src) {
                    MoveFolderItemsToFolder(src, indices, d.dropFolder);
                } else if (d.dropLibrary) {
                    RemoveFolderItems(src, indices);
                    RefreshNext();
                    ShowMessage(L"Moved back to Library.");
                }
            }
        }
        g.redraw = true;
        return;
    }
    if (e.button == SDL_BUTTON_LEFT && pressedFolder) {
        const auto identity = pressedFolder;
        pressedFolder = 0;
        SDL_CaptureMouse(false);
        int target = FolderAt(e.x * Density(), e.y * Density());
        if (target < 0) return;
        for (int i = 0; i < (int)g.playlists.size(); ++i) {
            if (g.playlists[i].identity != identity) continue;
            if (i == target && !CanvasActive()) {
                L.expandedFolder = L.expandedFolder == identity ? 0 : identity;
                BuildLines();
                ClampScroll();
                g.redraw = true;
            } else if (i == target) SetActiveTab(i);
            else if (MovePlaylist(g.playlists, i, target)) {
                g.active = RemapPlaylistIndex(g.active, i, target);
                BuildLines();
                g.libraryDirty = g.redraw = true;
            }
            break;
        }
        return;
    }
    if (PanelOpen()) {
        PanelMouseUp();
        return;
    }
    if (PresentationMouseUp(e.x * Density(), e.y * Density())) return;
    if (e.button == SDL_BUTTON_LEFT && QueueMouseUp()) return;
    if (e.button == SDL_BUTTON_LEFT && g_drag == Drag::Tracks) {
        float x = e.x * Density(), y = e.y * Density();
        if (FolderAt(x, y) >= 0 || L.folderPane.In(x, y)) {
            int i = FolderAt(x, y);
            if (i >= 0 && i != g.active) AddToPlaylist(i, g_trackDrag.ids);
        } else if (int slot = QueueDropSlot(x, y); slot >= 0) {
            InsertIntoQueue(g_trackDrag.ids, slot);
        } else {
            g_trackDrag.target = TrackDropTarget(e.y * Density());
            MoveDraggedTracks();
        }
        QueueDropEnd();
        SDL_CaptureMouse(false);
        g_trackDrag = {};
    } else if (e.button == SDL_BUTTON_LEFT && g_trackDrag.pending) {
        if (g_trackDrag.collapseOnClick && g_trackDrag.clicked >= 0) SelectOnly(g_trackDrag.clicked);
        g_trackDrag = {};
    }
    if (g_drag == Drag::Dock) {
        float x = e.x * Density(), y = e.y * Density();
        if (std::hypot(x - g_dragStart, y - g_dragStartValue) < S(4)) OpenLayout();
        else {
            int w, h; SDL_GetRenderOutputSize(g.renderer, &w, &h);
            double distances[] = {y / std::max(1, h), (h - y) / std::max(1, h),
                x * 1.6 / std::max(1, w), (w - x) * 1.6 / std::max(1, w)};
            g.settings.layout.dock = (int)(std::min_element(std::begin(distances), std::end(distances)) - distances);
            g.settings.defaultLayout.dock = g.settings.layout.dock;
            SaveSettings();
        }
        SDL_CaptureMouse(false);
    }
    if (g_drag == Drag::Seek && g_seekPreview >= 0) SeekTo(g_seekPreview);
    if (g_drag == Drag::ColumnPress && g_dragColumn < (int)ActiveColumnTypes().size()) SortBy(ActiveColumnTypes()[g_dragColumn]);
    if (g_drag == Drag::ColumnMove && ui::MoveColumn(ActiveColumnTypes(), g_dragColumn, g_columnSlot)) SaveSettings();
    if (g_drag == Drag::SideSplit) {
        SDL_CaptureMouse(false);
        g.settings.defaultLayout.sideWidth = g.settings.layout.sideWidth;
        SaveSettings();
    }
    if (g_drag == Drag::Volume || g_drag == Drag::ColumnEdge || g_drag == Drag::Splitter) SaveSettings();
    g_seekPreview = -1;
    g_drag = Drag::None;
    g.redraw = true;
}

void Wheel(const SDL_MouseWheelEvent& e) {
    if (g_exclude.open) return;
    if (g_recent.open) {
        RecentAdditionsWheel(e.y);
        return;
    }
    if (PanelOpen()) {
        PanelWheel(e.mouse_x * Density(), e.mouse_y * Density(), e.y);
        return;
    }
    if (g_web.open) { g_web.scroll = std::max(0, g_web.scroll - (int)e.y); g.redraw = true; return; }
    float x = e.mouse_x * Density(), y = e.mouse_y * Density();
    if (L.folderPane.In(x, y)) {
        const int page = std::max(1, (int)(L.folderPane.h / S(kFolderRowHeight)));
        L.folderScroll = std::clamp(L.folderScroll + (e.y > 0 ? -3 : 3), 0,
                                    std::max(0, (int)L.folderRows.size() - page));
        g.redraw = true;
        return;
    }
    if (QueueWheel(x, y, e.y)) return;
    if (Rect{L.speaker.x, L.volume.y, L.volume.R() - L.speaker.x, L.volume.h}.In(x, y)) {
        if (g.settings.softwareVolume) SetVolume(g.settings.volume + e.y * 0.05f);
        SaveSettings();
        return;
    }
    if (!g_popups.empty() || g_folders.open) return;
    if (SpotifyMode() && SpotifyWheel(x, y, e.y)) return;
    if (AlternateWheel(x, y, e.y)) return;
    if (InternetRadio().active && L.radioGrid.In(x, y)) {
        InternetRadio().scroll = std::clamp(InternetRadio().scroll - e.y * S(82), 0.0f, RadioMaxScroll());
        g.redraw = true; return;
    }
    if (L.lyrics.w > 0 && L.lyrics.In(x, y)) {
        LyricsWheel(e.y);
        return;
    }
    if (L.browser.In(x, y)) {
        BrowserWheel(L.browser, x, y, e.y);
        return;
    }
    if (OnlineBrowseActive() && OnlineBrowseWheel(x, y, e.y)) return;
    if (ShelfActive() && ShelfWheel(x, y, e.y)) return;
    if (!InternetRadio().active && !OnlineBrowseActive() && !ShelfActive() && OnlineSearchWheel(x, y, e.y)) return;
    if (CanvasActive() && L.list.In(x, y)) {
        CanvasWheel(L.list, e.y, SDL_GetModState() & SDL_KMOD_CTRL);
        return;
    }
    g.scroll -= e.y * L.rowH * 3;
    ClampScroll();
    NudgeListAtmosphereScroll(e.y * 0.045f);
    g.redraw = true;
}

// Keys while a menu is open: Up and Down move through the items, Right opens a submenu (or the next
// menu on the bar), Left closes one (or the previous menu), Enter chooses, Escape closes.
void MenuKey(SDL_Keycode key) {
    Popup& p = g_popups.back();
    int n = (int)p.items.size();
    auto step = [&](int dir) {
        int i = p.hover >= 0 ? p.hover : dir > 0 ? -1 : n;  // with nothing chosen, Up starts from the last item
        for (int k = 0; k < n; ++k) {
            i = (i + dir + n) % n;
            if (!p.items[i].separator && p.items[i].enabled) break;
        }
        p.hover = i;
    };
    if (key == SDLK_ESCAPE) {
        if (g_popups.size() > 1) g_popups.pop_back();
        else CloseMenus();
    } else if (key == SDLK_DOWN) step(1);
    else if (key == SDLK_UP) step(-1);
    else if (key == SDLK_RIGHT && p.hover >= 0 && !p.items[p.hover].sub.empty()) {
        int popup = (int)g_popups.size() - 1, item = p.hover;
        g_popups[popup].hover = -1;
        HoverMenu(popup, item);
        g_popups.back().hover = 0;
    } else if ((key == SDLK_RIGHT || key == SDLK_LEFT) && g_barOpen >= 0 && (g_popups.size() == 1 || key == SDLK_RIGHT)) {
        int count = (int)BarMenus().size();
        OpenBarMenu((g_barOpen + (key == SDLK_RIGHT ? 1 : count - 1)) % count);
    } else if (key == SDLK_LEFT && g_popups.size() > 1) g_popups.pop_back();
    else if ((key == SDLK_RETURN || key == SDLK_KP_ENTER || key == SDLK_SPACE) && p.hover >= 0) {
        const MenuItem& it = p.items[p.hover];
        if (!it.sub.empty()) MenuKey(SDLK_RIGHT);
        else if (it.enabled) {
            MenuItem item = it;
            CloseMenus();
            RunAction(item);
        }
    }
    g.redraw = true;
}

// The e2e test's way through the menus by name, so a menu change fails the step that meant the item
// instead of quietly choosing its neighbour (mpris.cpp, TestMenu). "Playback > Speed (pitch follows) >
// 0.5x" opens the bar menu named first, or with `open` starts in the menu that is open (a right-click's),
// then steps to each item with the keys a person uses (MenuKey) and chooses the last. A name ending in '*'
// is a label's start, for labels that carry a time ("Section starts here*"). Says "ok", or which item is
// missing or disabled, and closes the menus when it stops short.
std::string WalkMenu(std::string_view path, bool open) {
    std::vector<std::string> names;
    for (size_t at = 0; at <= path.size();) {
        size_t end = path.find(" > ", at);
        if (end == std::string_view::npos) end = path.size();
        names.emplace_back(path.substr(at, end - at));
        at = end + 3;
    }
    auto stop = [](std::string why) {
        CloseMenus();
        return why;
    };
    std::string where = "the open menu";
    if (open) {
        if (g_popups.empty()) return "no menu is open";
    } else {
        CloseMenus();
        const std::vector<int> menus = BarMenus();
        int found = -1;
        for (int i = 0; i < (int)menus.size() && found < 0; ++i)
            if (Plain(ui::kMenuBar[menus[i]]) == names.front()) found = i;
        if (found < 0) return "no \"" + names.front() + "\" on the menu bar";
        OpenBarMenu(found);
        where = names.front();
        names.erase(names.begin());
        if (names.empty()) return stop("nothing to choose in " + where);
    }
    for (size_t k = 0; k < names.size(); ++k) {
        const std::vector<MenuItem>& items = g_popups.back().items;
        int index = -1;
        const std::string& name = names[k];
        const bool prefix = !name.empty() && name.back() == '*';
        for (int i = 0; i < (int)items.size() && index < 0; ++i)
            if (!items[i].separator && (prefix ? items[i].label.starts_with(name.substr(0, name.size() - 1))
                                               : items[i].label == name))
                index = i;
        if (index < 0) return stop("no \"" + names[k] + "\" in " + where);
        if (!items[index].enabled) return stop("\"" + names[k] + "\" is disabled in " + where);
        const bool last = k + 1 == names.size();
        if (!last && items[index].sub.empty()) return stop("\"" + names[k] + "\" has no submenu in " + where);
        for (size_t step = 0; step < items.size() && g_popups.back().hover != index; ++step) MenuKey(SDLK_DOWN);
        if (g_popups.back().hover != index) return stop("Down never reaches \"" + names[k] + "\" in " + where);
        MenuKey(last ? SDLK_RETURN : SDLK_RIGHT);  // Return runs it and closes the menus; Right opens the next
        where = names[k];
    }
    return "ok";
}

void Key(const SDL_KeyboardEvent& e) {
    g.redraw = true;
    // While an input method composes, its field owns the keys: whatever the compositor still
    // forwards would edit the text under the composition, and the composition commits by itself.
    if (!g_preedit.empty()) return;
    SDL_Keymod mod = e.mod;
    bool ctrl = mod & SDL_KMOD_CTRL, shift = mod & SDL_KMOD_SHIFT;
    if (g_exclude.open) {
        if (e.key == SDLK_ESCAPE) ConfirmExclude(false);
        else if (e.key == SDLK_RETURN || e.key == SDLK_KP_ENTER) ConfirmExclude(true);
        return;
    }
    if (g_recent.open) {
        if (e.key == SDLK_ESCAPE) g_recent.open = false;
        return;
    }
    if (e.key == SDLK_ESCAPE && LyricsExpanded()) {
        ToggleLyricsExpanded();
        return;
    }
    if (e.key == SDLK_ESCAPE && g_drag == Drag::Tracks) {
        SDL_CaptureMouse(false);
        g_drag = Drag::None;
        g_trackDrag = {};
        return;
    }
    if (e.key == SDLK_ESCAPE && (g_folderDrag.pending || g_folderDrag.dragging)) {
        CancelFolderItemDrag();
        return;
    }
    if (g_renameIndex >= 0) {
        if (e.key == SDLK_RETURN || e.key == SDLK_KP_ENTER) EndRename(true);
        else if (e.key == SDLK_ESCAPE) EndRename(false);
        else if (ctrl && e.key == SDLK_A) g_renameSelected = true;
        else if (e.key == SDLK_BACKSPACE || e.key == SDLK_DELETE) {
            if (g_renameSelected) { g_renameText.clear(); g_renameCaret = 0; }
            else if (e.key == SDLK_BACKSPACE && g_renameCaret) g_renameText.erase(--g_renameCaret, 1);
            else if (e.key == SDLK_DELETE && g_renameCaret < g_renameText.size()) g_renameText.erase(g_renameCaret, 1);
            g_renameSelected = false;
        } else if (e.key == SDLK_LEFT || e.key == SDLK_HOME) {
            g_renameCaret = e.key == SDLK_HOME || g_renameSelected ? 0 : g_renameCaret ? g_renameCaret - 1 : 0;
            g_renameSelected = false;
        } else if (e.key == SDLK_RIGHT || e.key == SDLK_END) {
            g_renameCaret = e.key == SDLK_END || g_renameSelected ? g_renameText.size() : std::min(g_renameCaret + 1, g_renameText.size());
            g_renameSelected = false;
        }
        return;
    }
    g_altAlone = (e.key == SDLK_LALT || e.key == SDLK_RALT) && !e.repeat;
    if (PanelOpen()) {
        PanelKey(e);
        return;
    }
    if (g_web.open) {
        if (e.key == SDLK_ESCAPE) g_web.open = false;
        else if (e.key == SDLK_TAB) { g_web.focus = (g_web.focus + (shift ? kWebControls - 1 : 1)) % kWebControls; SDL_StartTextInput(g.window); }
        else if (e.key == SDLK_RETURN || (e.key == SDLK_SPACE && g_web.focus != 12)) WebAction(g_web.focus);
        else if (e.key == SDLK_UP) g_web.scroll = std::max(0, g_web.scroll - 1);
        else if (e.key == SDLK_DOWN) ++g_web.scroll;
        else if (e.key == SDLK_BACKSPACE && g_web.focus == 0 && !WebRunning() && !g_web.port.empty()) g_web.port.pop_back();
        else if (e.key == SDLK_BACKSPACE && g_web.focus == 12 && !g_web.fixed.empty()) g_web.fixed.pop_back();
        return;
    }
    if (g_aboutOpen) {
        g_aboutOpen = false;
        return;
    }
    if (g_dataCachesOpen) {
        if (e.key == SDLK_ESCAPE || e.key == SDLK_RETURN) g_dataCachesOpen = false;
        return;
    }
    if (g_relocateOpen) {
        if (e.key == SDLK_ESCAPE) g_relocateOpen = false;
        return;
    }
    if (g_folders.open) {
        if (e.key == SDLK_ESCAPE || e.key == SDLK_RETURN) g_folders.open = false;
        else if (!(mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI))) {
            if (e.key == SDLK_F) ChooseFolder();
            else if (e.key == SDLK_M) AddFolder(compat::Widen(MusicFolder().c_str()));
        }
        return;
    }
    if (!g_popups.empty()) {
        MenuKey(e.key);
        return;
    }
    if (UserKeyDown(e)) return;  // your own keys (keys.cpp) come before cordinal's
    if (SpotifyMode() && SpotifyKey(e)) return;
    if ((mod & SDL_KMOD_CTRL) && (e.key == SDLK_MINUS || e.key == SDLK_EQUALS)) {
        int next = (int)g.settings.size + (e.key == SDLK_EQUALS ? 1 : -1);
        if (next < 0) ToggleMini(); else SetViewSize((ViewSize)std::clamp(next, 0, 3));
        return;
    }
    if (AlternateKey(e)) return;
    if (PresentationKey(e)) return;
    if (PackKeyDown(e)) return;  // a pack's binding takes the key from cordinal's own
    if (e.key == SDLK_F10) {
        OpenBarMenu(0);
        return;
    }
    switch (e.scancode) {  // media keys, when the window has the focus (MPRIS covers the rest)
        case SDL_SCANCODE_MEDIA_PLAY_PAUSE: TogglePause(); return;
        case SDL_SCANCODE_MEDIA_NEXT_TRACK: Next(); return;
        case SDL_SCANCODE_MEDIA_PREVIOUS_TRACK: Previous(); return;
        case SDL_SCANCODE_MEDIA_STOP:
            HoldPendingOpens();
            Stop();
            return;
        default: break;
    }
    if (QueueKey(e)) return;
    if (ctrl) {  // the menus' shortcuts
        switch (e.key) {
            case SDLK_F:
                if (shift) { OpenLeanBack(); return; }
                if (InternetRadio().active) InternetRadio().filterFocus = 0;
                g.searchFocused = true;
                SDL_StartTextInput(g.window);
                return;
            case SDLK_Q:
                if (shift) ToggleQueue();
                else g.quit = true;
                return;
            case SDLK_O:
                if (shift) ChooseImportFolder();
                else ChooseFiles();
                return;
            case SDLK_S:
                if (shift) { ToggleShelf(); return; }
                ChoosePlaylistFile(true);
                return;
            case SDLK_M:
                if (shift) {
                    ToggleMini();
                    return;
                }
                ToggleMute();
                return;
            case SDLK_H:
                if (shift) { OpenReview(false); return; }
                ToggleShuffle();
                return;
            case SDLK_R:
                if (shift) OpenRadio(); else SetRepeat(Repeat::All);
                return;
            case SDLK_B:
                if (shift) { OpenOnlineBrowse(false); return; }
                break;
            case SDLK_TAB:
                if ((InternetRadio().active || OnlineBrowseActive()) && !g.playlists.empty())
                    SetActiveTab((g.active + (shift ? -1 : 1) + (int)g.playlists.size()) % (int)g.playlists.size());
                else break;
                return;
            case SDLK_J: RevealPlaying(); return;
            case SDLK_N: NewPlaylist(); return;
            case SDLK_W:
                if (InternetRadio().active) CloseRadio();
                else if (OnlineBrowseActive()) CloseOnlineBrowse();
                else ClosePlaylist(g.active, true);
                return;
            case SDLK_D:
                if (shift) DuplicatePlaylist();
                else RunAction(Item("Favorite", kFavorite));
                return;
            case SDLK_T: if (shift) { ReopenPlaylist(); return; } break;
            case SDLK_PAGEUP: if (shift) { ReorderPlaylist(-1); return; } break;
            case SDLK_PAGEDOWN: if (shift) { ReorderPlaylist(1); return; } break;
            case SDLK_L:
                if (shift) ToggleLightweight();
                else ToggleLyrics();
                return;
            case SDLK_P:
                if (shift) { OpenPalette(); return; }
                break;
            case SDLK_E: OpenEqualizer(); return;
            case SDLK_COMMA: OpenPreferences(); return;
            case SDLK_Z:
                if (!g.searchFocused) {
                    UndoLatest();
                    return;
                }
                break;
            case SDLK_Y:
                if (!g.searchFocused) {
                    StepPlaylistEdit(true);
                    return;
                }
                break;
            default: break;
        }
    }
    if ((mod & SDL_KMOD_ALT) && (e.key == SDLK_RETURN || e.key == SDLK_KP_ENTER) && !g.searchFocused) {
        OpenTagEditor(SelectedTracks());
        return;
    }
    if (InternetRadio().active && InternetRadio().filterFocus && !g.searchFocused) {
        auto& radio = InternetRadio();
        std::wstring* field = radio.filterFocus == 1 ? &radio.genre : radio.filterFocus == 2 ? &radio.country : &radio.region;
        if (e.key == SDLK_ESCAPE) { radio.filterFocus = 0; SDL_StopTextInput(g.window); }
        else if (e.key == SDLK_BACKSPACE && field) {
            if (ctrl || radio.editSelectAll) field->clear(); else if (!field->empty()) field->pop_back();
            radio.editSelectAll = false;
        } else if (ctrl && e.key == SDLK_A) radio.editSelectAll = true;
        else if (ctrl && e.key == SDLK_V && field) {
            char* pasted = SDL_GetClipboardText();
            if (pasted) {
                std::wstring text = FromUtf8(pasted); SDL_free(pasted);
                if (radio.editSelectAll) field->clear();
                size_t limit = 512;
                field->append(text.substr(0, limit > field->size() ? limit - field->size() : 0)); radio.editSelectAll = false;
            }
        } else if (e.key == SDLK_RETURN || e.key == SDLK_KP_ENTER) RadioSearch();
        else if (e.key == SDLK_TAB) {
            radio.filterFocus = (radio.filterFocus + (shift ? 3 : 1)) % 4;
            radio.editSelectAll = false;
        }
        g.redraw = true; return;
    }
    if (g.searchFocused && InternetRadio().active) {
        if (e.key == SDLK_ESCAPE) {
            if (!g.search.empty()) { g.search.clear(); InternetRadio().query.clear(); if (!InternetRadio().discover) RadioRebuild(); }
            else { g.searchFocused = false; SDL_StopTextInput(g.window); }
        } else if (e.key == SDLK_BACKSPACE && !g.search.empty()) {
            if (ctrl) g.search.clear(); else g.search.pop_back();
            InternetRadio().query = g.search; if (!InternetRadio().discover) RadioRebuild();
        } else if (e.key == SDLK_RETURN || e.key == SDLK_KP_ENTER) RadioSearch();
        else if (e.key == SDLK_DOWN) { g.searchFocused = false; SDL_StopTextInput(g.window); }
        g.redraw = true; return;
    }
    if (g.searchFocused && OnlineBrowseActive()) {
        if (e.key == SDLK_ESCAPE) {
            if (!g.search.empty()) { g.search.clear(); OnlineBrowseSearchChanged(); }
            else { g.searchFocused = false; SDL_StopTextInput(g.window); }
        } else if (e.key == SDLK_BACKSPACE && !g.search.empty()) {
            if (ctrl) g.search.clear(); else g.search.pop_back();
            OnlineBrowseSearchChanged();
        } else if (e.key == SDLK_RETURN || e.key == SDLK_KP_ENTER) {
            OnlineBrowseSearchNow();
        } else if (e.key == SDLK_DOWN) {
            g.searchFocused = false; SDL_StopTextInput(g.window);
        }
        g.redraw = true; return;
    }
    if (g.searchFocused && ShelfActive()) {
        if (e.key == SDLK_ESCAPE) {
            if (!g.search.empty()) { g.search.clear(); ShelfSearchChanged(); }
            else { g.searchFocused = false; SDL_StopTextInput(g.window); }
        } else if (e.key == SDLK_BACKSPACE && !g.search.empty()) {
            if (ctrl) g.search.clear(); else g.search.pop_back();
            ShelfSearchChanged();
        } else if (e.key == SDLK_DOWN || e.key == SDLK_RETURN || e.key == SDLK_KP_ENTER) {
            g.searchFocused = false; SDL_StopTextInput(g.window);
        }
        g.redraw = true; return;
    }
    if (g.searchFocused) {
        if (e.key == SDLK_ESCAPE) {
            if (!g_searchSuggest.empty()) {
                g_searchSuggest.clear();
                g_searchSuggestSel = -1;
            } else if (!g.search.empty()) {
                g.search.clear();
                RebuildRows();
                OnlineSearchQueryChanged(g.search);
            } else {
                g.searchFocused = false;
                SDL_StopTextInput(g.window);
            }
        } else if (e.key == SDLK_TAB && !g_searchSuggest.empty()) {
            int idx = g_searchSuggestSel >= 0 ? g_searchSuggestSel : 0;
            g.search = ApplySearchSuggestion(g.search, g_searchSuggest[idx].insert);
            RebuildRows();
            OnlineSearchQueryChanged(g.search);
            UpdateLinuxSearchSuggest();
        } else if (e.key == SDLK_UP && !g_searchSuggest.empty()) {
            g_searchSuggestSel = g_searchSuggestSel <= 0 ? (int)g_searchSuggest.size() - 1 : g_searchSuggestSel - 1;
        } else if (e.key == SDLK_DOWN && !g_searchSuggest.empty()) {
            g_searchSuggestSel = (g_searchSuggestSel + 1) % (int)g_searchSuggest.size();
        } else if (e.key == SDLK_BACKSPACE && !g.search.empty()) {
            if (ctrl) g.search.clear();
            else g.search.pop_back();
            RebuildRows();
            OnlineSearchQueryChanged(g.search);
            UpdateLinuxSearchSuggest();
        } else if (e.key == SDLK_RETURN || e.key == SDLK_KP_ENTER || e.key == SDLK_DOWN) {
            if ((e.key == SDLK_RETURN || e.key == SDLK_KP_ENTER) && !g_searchSuggest.empty() && g_searchSuggestSel >= 0) {
                g.search = ApplySearchSuggestion(g.search, g_searchSuggest[g_searchSuggestSel].insert);
                RebuildRows();
                OnlineSearchQueryChanged(g.search);
                UpdateLinuxSearchSuggest();
                g.redraw = true;
                return;
            }
            g.searchFocused = false;
            g_searchSuggest.clear();
            g_searchSuggestSel = -1;
            SDL_StopTextInput(g.window);
            if (!g.rows.empty()) {
                MoveFocus(0, false);
                if (e.key == SDLK_RETURN || e.key == SDLK_KP_ENTER) PlayRow(0);
            } else {
                OnlineSearchActivateDefault();
            }
        }
        g.redraw = true;
        return;
    }
    if (InternetRadio().active) {
        auto& radio = InternetRadio();
        if (e.key == SDLK_SPACE) TogglePause();
        else if (e.key == SDLK_RETURN || e.key == SDLK_KP_ENTER) RadioPlay(radio.selected);
        else if (e.key == SDLK_F) RadioToggleFavorite(radio.selected);
        else if (e.key == SDLK_TAB) { radio.filterFocus = 1; SDL_StartTextInput(g.window); }
        else if (e.key == SDLK_LEFT || e.key == SDLK_RIGHT || e.key == SDLK_UP || e.key == SDLK_DOWN) {
            int columns = RadioColumns();
            int delta = e.key == SDLK_LEFT ? -1 : e.key == SDLK_RIGHT ? 1 : e.key == SDLK_UP ? -columns : columns;
            radio.selected = std::clamp(radio.selected + delta, 0, std::max(0, (int)radio.rows.size() - 1));
            Rect r = RadioCard(radio.selected);
            if (r.y < L.radioGrid.y) radio.scroll -= L.radioGrid.y - r.y;
            if (r.B() > L.radioGrid.B()) radio.scroll += r.B() - L.radioGrid.B();
            radio.scroll = std::clamp(radio.scroll, 0.0f, RadioMaxScroll());
        }
        g.redraw = true; return;
    }
    if (OnlineBrowseActive() && OnlineBrowseKey(e)) return;
    if (ShelfActive() && ShelfKey(e)) return;
    if (BrowserKey(e)) return;
    if (OnlineSearchKey(e)) return;
    if (FolderSelectionActive() && !CanvasActive()) {
        if (e.key == SDLK_ESCAPE) {
            ClearFolderSelection();
            return;
        }
        if (e.key == SDLK_DELETE) {
            RemoveSelectedFolderItems();
            return;
        }
    }
    if (CanvasActive() && CanvasKey(e)) return;
    int page =std::max(1, (int)(L.rows.h / L.rowH) - 1);
    switch (e.key) {
        case SDLK_F2: BeginRename(g.active); break;
        case SDLK_SPACE: TogglePause(); break;
        case SDLK_RETURN: case SDLK_KP_ENTER:
            if (g.focus >= 0) {
                if (ctrl) QueueTracks(SelectedTracks(), true);
                else PlayRow(g.focus);
            }
            break;
        case SDLK_UP: MoveFocus(g.focus - 1, shift); break;
        case SDLK_DOWN: MoveFocus(g.focus + 1, shift); break;
        case SDLK_PAGEUP: MoveFocus(g.focus - page, shift); break;
        case SDLK_PAGEDOWN: MoveFocus(g.focus + page, shift); break;
        case SDLK_HOME: MoveFocus(0, shift); break;
        case SDLK_END: MoveFocus((int)g.rows.size() - 1, shift); break;
        case SDLK_A:
            if (ctrl) {
                if (FolderSelectionActive()) RunAction(Item("Select all", kSelectAll));
                else std::fill(g.selected.begin(), g.selected.end(), 1);
            }
            break;
        case SDLK_Q:
            if (!ctrl) {
                if (shift) InsertIntoNowPlaying(SelectedTracks(), false);
                else QueueTracks(SelectedTracks(), false);
            }
            break;
        case SDLK_DELETE:
            if (FolderSelectionActive()) RemoveSelectedFolderItems();
            else if (Active().kind == PlaylistKind::Library || Active().kind == PlaylistKind::Inbox) ExcludeFromLibrary(SelectedTracks());
            else RemoveFromPlaylist(false);
            break;
        case SDLK_RIGHT:
            if (ctrl) Next();
            else if (e.mod & SDL_KMOD_ALT) JumpChapter(1);
            else if (g.playing != kNone) SeekTo(g.engine.Position() + 5);
            break;
        case SDLK_LEFT:
            if (ctrl) Previous();
            else if (e.mod & SDL_KMOD_ALT) JumpChapter(-1);
            else if (g.playing != kNone) SeekTo(g.engine.Position() - 5);
            break;
        case SDLK_TAB:
            if (ctrl) SetActiveTab((g.active + (shift ? -1 : 1) + (int)g.playlists.size()) % (int)g.playlists.size());
            break;
        default: break;
    }
}

void KeyUp(const SDL_KeyboardEvent& e) {
    if (PanelOpen()) PanelKeyUp(e);
    // Alt pressed and released alone opens the menu bar, as on Windows.
    if ((e.key == SDLK_LALT || e.key == SDLK_RALT) && g_altAlone && g_popups.empty() && !g_web.open && !g_folders.open && !PanelOpen())
        OpenBarMenu(0);
    g_altAlone = false;
}

void TextInput(const SDL_TextInputEvent& e) {
    // Committed text takes the composition's place; the empty editing event that follows it
    // would clear g_preedit too, but the field below may already redraw with it gone.
    g_preedit.clear(), g_preeditCursor = g_preeditLen = 0;
    if (g_renameIndex >= 0 && e.text) {
        std::wstring text = compat::Widen(e.text);
        if (g_renameSelected) { g_renameText.clear(); g_renameCaret = 0; }
        g_renameSelected = false;
        if (g_renameText.size() + text.size() > 128) text.resize(128 - g_renameText.size());
        g_renameText.insert(g_renameCaret, text);
        g_renameCaret += text.size();
        g.redraw = true;
        return;
    }
    if (PanelOpen()) {
        PanelText(e.text);
        return;
    }
    if (g_web.open) {
        if (g_web.focus == 0 && !WebRunning() && e.text)
            for (const char* p = e.text; *p; ++p) if (*p >= '0' && *p <= '9' && g_web.port.size() < 5) g_web.port += *p;
        if (g_web.focus == 12 && e.text)
            for (const char* p = e.text; *p; ++p)
                if (((*p >= '0' && *p <= '9') || *p == ' ' || *p == '-') && g_web.fixed.size() < 24) g_web.fixed += *p;
        g.redraw = true; return;
    }
    if (AlternateText(e.text)) return;
    if (ShelfActive() && !g.searchFocused && ShelfTextInput(e.text)) return;
    if (InternetRadio().active && InternetRadio().filterFocus && !g.searchFocused && e.text) {
        auto& radio = InternetRadio();
        std::wstring* field = radio.filterFocus == 1 ? &radio.genre : radio.filterFocus == 2 ? &radio.country : &radio.region;
        if (radio.editSelectAll) field->clear();
        size_t limit = 512;
        std::wstring text = FromUtf8(e.text);
        field->append(text.substr(0, limit > field->size() ? limit - field->size() : 0)); radio.editSelectAll = false;
        g.redraw = true; return;
    }
    if (!g.searchFocused && BrowserFocused()) {
        BrowserText(e.text);
        return;
    }
    if (!g.searchFocused || !e.text) return;
    g.search += compat::Widen(e.text);
    if (InternetRadio().active) { InternetRadio().query = g.search; if (!InternetRadio().discover) RadioRebuild(); }
    else if (OnlineBrowseActive()) { OnlineBrowseSearchChanged(); }
    else if (ShelfActive()) { ShelfSearchChanged(); }
    else { RebuildRows(); OnlineSearchQueryChanged(g.search); UpdateLinuxSearchSuggest(); }
    g.redraw = true;
}

void TextEditing(const SDL_TextEditingEvent& e) {
    // An input method's composing text, shown at the focused field's caret until it commits.
    g_preedit = e.text ? e.text : "";
    g_preeditCursor = std::clamp(e.start, 0, (int)g_preedit.size());
    g_preeditLen = std::clamp(e.length, 0, (int)g_preedit.size() - g_preeditCursor);
    g.redraw = true;
}

}  // namespace lx
