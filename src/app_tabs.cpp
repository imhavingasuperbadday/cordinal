// The playlist model behind the tab strip: stable identities, the tab text, remembered selection /
// search / scroll per playlist, close / reopen / duplicate / reorder, and the inline tab rename.
// Every stored index into g.playlists (active, playing, shuffle, resume, token lookups) is kept
// consistent here whenever the vector changes.
#include "app.h"
#include "app_apollo.h"
#include "app_shelf.h"
#include "app_search_online.h"
#include "app_foobar.h"
#include "app_spotify.h"
#include "app_mystery.h"

namespace app {

void EnsurePlaylistIdentities() {
    for (auto& pl : g.playlists) if (!pl.identity) pl.identity = g.nextPlaylistIdentity++;
}

int PlaylistOfTab(int tab) {
    return tab >= 0 && tab < (int)g.tabSlots.size() ? g.tabSlots[tab] : -1;
}

int TabOfPlaylistIndex(int index) { return ::TabOfPlaylist(g.playlists, g.tabSlots, index); }

bool IsAutoTab(int tab) { return IsAutoGroupTab(g.playlists, g.tabSlots, tab); }

namespace {

// The auto-playlist the shared tab shows: the one last opened, found by identity since indices move.
int ShownAuto() {
    for (int i = 0; i < (int)g.playlists.size(); ++i)
        if (g.playlists[i].identity == g.autoTabShown && g.playlists[i].kind == PlaylistKind::Auto) return i;
    return -1;
}

Rgb BlendColor(Rgb a, Rgb b, double t) {
    auto mix = [&](int shift) -> Rgb {
        double ca = double((a >> shift) & 0xFF), cb = double((b >> shift) & 0xFF);
        return static_cast<Rgb>(std::clamp<int>(int(ca + (cb - ca) * t + 0.5), 0, 255)) << shift;
    };
    return mix(16) | mix(8) | mix(0);
}
}  // namespace

namespace {
HWND folderPane;
std::vector<int> folderRows;
int folderScroll, folderHot = -1, folderHotItem = -1, folderDropSlot = -1;
uint64_t pressedFolder, expandedFolder;
bool folderDragging;
POINT folderPress{};
uint64_t pressedItemFolder;
int pressedItemIndex = -1;
bool itemDragging, pressedItemWasSelected, pressedItemAlbum;
POINT itemPress{};
uint64_t folderSelIdentity;
std::unordered_set<int> folderSel;
int folderAnchor = -1;
struct FolderLine { int index, item, start, count; };
std::vector<FolderLine> lines;

int ListLine(POINT pt) {
    LVHITTESTINFO hit{};
    hit.pt = pt;
    int row = ListView_SubItemHitTest(g.list, &hit);
    return row >= 0 && row < (int)lines.size() ? row : -1;
}

int FolderPage() {
    RECT r{};
    GetClientRect(folderPane, &r);
    return std::max(1, int(r.bottom) / S(kFolderRowHeight));
}

int FolderHit(POINT pt) {
    if (!CanvasActive()) {
        int row = ListLine(pt);
        return row < 0 ? -1 : lines[row].index;
    }
    RECT rc{};
    GetClientRect(folderPane, &rc);
    if (!PtInRect(&rc, pt)) return -1;
    int row = pt.y / S(kFolderRowHeight) + folderScroll;
    return row < (int)folderRows.size() ? folderRows[row] : -1;
}

void SetFolderHot(int index, int itemRow = -1) {
    if (index == folderHot && itemRow == folderHotItem) return;
    folderHot = index;
    folderHotItem = itemRow;
    if (g.list) InvalidateRect(g.list, nullptr, FALSE);
    if (folderPane) InvalidateRect(folderPane, nullptr, FALSE);
}

int FolderDropSlotAt(HWND h, POINT pt, int& markRow, bool& after) {
    markRow = -1;
    after = false;
    if (h != g.list) {
        int hRow = S(kFolderRowHeight);
        return std::clamp<int>((pt.y + hRow / 2) / hRow + folderScroll, 0, (int)folderRows.size());
    }
    struct Block { int startRow, endRow; };
    std::vector<Block> blocks;
    for (int r = 0; r < (int)lines.size(); ++r) {
        if (lines[r].item == -1) blocks.push_back({r, r});
        else if (!blocks.empty()) blocks.back().endRow = r;
    }
    if (blocks.empty()) return -1;
    for (int k = 0; k < (int)blocks.size(); ++k) {
        RECT rTop{}, rBot{};
        if (!ListView_GetItemRect(g.list, blocks[k].startRow, &rTop, LVIR_BOUNDS) ||
            !ListView_GetItemRect(g.list, blocks[k].endRow, &rBot, LVIR_BOUNDS))
            continue;
        if (pt.y < (rTop.top + rBot.bottom) / 2) {
            markRow = blocks[k].startRow;
            return k;
        }
    }
    markRow = blocks.back().endRow;
    after = true;
    return (int)blocks.size();
}

void ClearFolderDrag(HWND h) {
    pressedFolder = 0;
    folderDragging = false;
    folderDropSlot = -1;
    pressedItemFolder = 0;
    pressedItemIndex = -1;
    itemDragging = false;
    pressedItemWasSelected = false;
    pressedItemAlbum = false;
    if (h == g.list && g.list) {
        LVINSERTMARK mark{sizeof(mark), 0, -1, 0};
        ListView_SetInsertMark(g.list, &mark);
    }
    if (folderPane) InvalidateRect(folderPane, nullptr, FALSE);
}

void ClearFolderSelection() {
    if (folderSel.empty() && !folderSelIdentity) return;
    folderSel.clear();
    folderSelIdentity = 0;
    folderAnchor = -1;
    if (g.list) InvalidateRect(g.list, nullptr, FALSE);
}

void PruneFolderSelection(int folderIdx) {
    if (folderIdx < 0 || folderIdx >= (int)g.playlists.size()) {
        ClearFolderSelection();
        return;
    }
    const auto& pl = g.playlists[folderIdx];
    if (pl.identity != folderSelIdentity) return;
    std::erase_if(folderSel, [&](int idx) { return idx < 0 || idx >= (int)pl.items.size(); });
    if (folderSel.empty()) folderSelIdentity = 0;
    if (folderAnchor >= (int)pl.items.size()) folderAnchor = -1;
}

std::vector<int> SortedFolderSelection(int folderIdx) {
    std::vector<int> out;
    if (folderIdx < 0 || folderIdx >= (int)g.playlists.size()) return out;
    const auto& pl = g.playlists[folderIdx];
    if (pl.identity != folderSelIdentity) return out;
    for (int idx : folderSel)
        if (idx >= 0 && idx < (int)pl.items.size()) out.push_back(idx);
    std::sort(out.begin(), out.end());
    return out;
}

std::vector<TrackId> TracksForIndices(int folderIdx, const std::vector<int>& indices) {
    std::vector<TrackId> ids;
    if (folderIdx < 0 || folderIdx >= (int)g.playlists.size()) return ids;
    const auto& pl = g.playlists[folderIdx];
    for (int idx : indices)
        if (idx >= 0 && idx < (int)pl.items.size() && g_lib.Contains(pl.items[idx])) ids.push_back(pl.items[idx]);
    return ids;
}

HMENU BuildFolderRatingMenu(const std::vector<TrackId>& ids, int baseCmd, int& commonRating) {
    commonRating = -1;
    for (TrackId id : ids) {
        int r = g_lib.Contains(id) ? g_lib[id].rating / 20 : 0;
        if (commonRating < 0) commonRating = r;
        else if (commonRating != r) { commonRating = -2; break; }
    }
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING | (commonRating == 0 ? MF_CHECKED : 0), baseCmd, L"&Clear rating");
    for (int star = 1; star <= 5; ++star) {
        std::wstring label(star, L'\x2605');
        AppendMenuW(m, MF_STRING | (commonRating == star ? MF_CHECKED : 0), baseCmd + star, label.c_str());
    }
    return m;
}

void ApplyFolderRating(const std::vector<TrackId>& ids, int rating) {
    SetRating(ids, (uint8_t)(rating * 20));
    if (g.list) InvalidateRect(g.list, nullptr, FALSE);
}

void RemoveFolderItems(int folderIdx, const std::vector<int>& indices, const wchar_t* label = L"remove") {
    if (folderIdx < 0 || folderIdx >= (int)g.playlists.size() || indices.empty()) return;
    auto& pl = g.playlists[folderIdx];
    auto before = pl.items;
    std::vector<char> remove(before.size(), 0);
    for (int idx : indices)
        if (idx >= 0 && idx < (int)remove.size()) remove[(size_t)idx] = 1;
    std::vector<uint32_t> mapping(before.size(), UINT32_MAX);
    std::vector<TrackId> kept;
    kept.reserve(before.size());
    for (size_t i = 0; i < before.size(); ++i) {
        if (remove[i]) continue;
        mapping[i] = (uint32_t)kept.size();
        kept.push_back(before[i]);
    }
    if (kept.size() == before.size()) {
        ClearFolderSelection();
        return;
    }
    pl.items = std::move(kept);
    RecordPlaylistEdit(pl, std::move(before), label);
    RemapOccurrences(folderIdx, mapping);
    g.dirty = true;
    ClearFolderSelection();
}

void MoveFolderBlock(int folderIdx, const std::vector<int>& indices, int targetPos) {
    if (folderIdx < 0 || folderIdx >= (int)g.playlists.size() || indices.empty()) return;
    auto& pl = g.playlists[folderIdx];
    std::vector<int> sorted = indices;
    std::sort(sorted.begin(), sorted.end());
    sorted.erase(std::unique(sorted.begin(), sorted.end()), sorted.end());
    targetPos = std::clamp(targetPos, 0, (int)pl.items.size());
    std::vector<uint8_t> picked(pl.items.size(), 0);
    std::vector<TrackId> block, rest;
    std::vector<int> blockOld, restOld;
    for (int idx : sorted)
        if (idx >= 0 && idx < (int)pl.items.size()) picked[idx] = 1;
    int beforeTarget = 0;
    for (int i = 0; i < (int)pl.items.size(); ++i) {
        if (picked[i]) {
            block.push_back(pl.items[i]);
            blockOld.push_back(i);
            if (i < targetPos) ++beforeTarget;
        } else {
            rest.push_back(pl.items[i]);
            restOld.push_back(i);
        }
    }
    if (block.empty()) return;
    int insertAt = std::clamp(targetPos - beforeTarget, 0, (int)rest.size());
    std::vector<TrackId> next = rest;
    std::vector<int> nextOld = restOld;
    next.insert(next.begin() + insertAt, block.begin(), block.end());
    nextOld.insert(nextOld.begin() + insertAt, blockOld.begin(), blockOld.end());
    if (next == pl.items) return;
    std::vector<uint32_t> mapping(pl.items.size(), UINT32_MAX);
    for (size_t i = 0; i < nextOld.size(); ++i) mapping[(size_t)nextOld[i]] = (uint32_t)i;
    auto before = std::move(pl.items);
    pl.items = std::move(next);
    RecordPlaylistEdit(pl, std::move(before), L"reorder");
    RemapOccurrences(folderIdx, mapping);
    folderSelIdentity = pl.identity;
    folderSel.clear();
    for (int k = 0; k < (int)block.size(); ++k) folderSel.insert(insertAt + k);
    folderAnchor = insertAt;
    g.dirty = true;
}

void ShowFolderItemMenu(int folderIdx, POINT pt) {
    if (folderIdx < 0 || folderIdx >= (int)g.playlists.size()) return;
    const auto& pl = g.playlists[folderIdx];
    std::vector<int> indices = SortedFolderSelection(folderIdx);
    std::vector<TrackId> ids = TracksForIndices(folderIdx, indices);
    if (ids.empty()) return;
    const auto identity = pl.identity;
    enum {
        kCmdPlay = 1, kCmdNext, kCmdQueue, kCmdUp, kCmdDown,
        kCmdRemove, kCmdFav, kCmdReveal, kCmdProps,
        kCmdRateBase = 20
    };
    int commonRating = -1;
    HMENU ratingMenu = BuildFolderRatingMenu(ids, kCmdRateBase, commonRating);
    bool allFav = std::all_of(ids.begin(), ids.end(), [](TrackId id) { return g_lib.Favorite(id); });
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, kCmdPlay, L"&Play");
    SetMenuDefaultItem(m, kCmdPlay, FALSE);
    AppendMenuW(m, MF_STRING, kCmdNext, L"Play ne&xt");
    AppendMenuW(m, MF_STRING, kCmdQueue, L"Add to &queue");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (indices.front() > 0 ? MF_ENABLED : MF_GRAYED), kCmdUp, L"Move &up");
    AppendMenuW(m, MF_STRING | (indices.back() + 1 < (int)pl.items.size() ? MF_ENABLED : MF_GRAYED), kCmdDown, L"Move &down");
    AppendMenuW(m, MF_STRING, kCmdRemove, L"&Remove from folder");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (allFav ? MF_CHECKED : 0), kCmdFav, L"&Favorite");
    AppendMenuW(m, MF_POPUP, (UINT_PTR)ratingMenu, L"Rat&ing");
    AppendMenuW(m, MF_STRING, kCmdReveal, L"Show in &Explorer");
    AppendMenuW(m, MF_STRING, kCmdProps, L"&Edit tags / info...");
    ClientToScreen(g.list, &pt);
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, g.hwnd, nullptr);
    DestroyMenu(m);
    if (!cmd || folderIdx >= (int)g.playlists.size() || g.playlists[folderIdx].identity != identity) return;
    if (cmd == kCmdPlay) PlayTrack(folderIdx, indices.front(), true);
    else if (cmd == kCmdNext) QueueTracks(ids, true);
    else if (cmd == kCmdQueue) QueueTracks(ids, false);
    else if (cmd == kCmdUp) {
        MoveFolderBlock(folderIdx, indices, indices.front() - 1);
        RebuildView(true);
    } else if (cmd == kCmdDown) {
        MoveFolderBlock(folderIdx, indices, indices.back() + 2);
        RebuildView(true);
    } else if (cmd == kCmdRemove) {
        std::wstring name = g.playlists[folderIdx].name;
        RemoveFolderItems(folderIdx, indices);
        RebuildView(true);
        RefreshNext();
        ShowMessage(L"Removed from " + name + L".");
    } else if (cmd == kCmdFav) {
        ToggleFavorites(ids);
    } else if (cmd >= kCmdRateBase && cmd <= kCmdRateBase + 5) {
        ApplyFolderRating(ids, cmd - kCmdRateBase);
    } else if (cmd == kCmdReveal) {
        if (PIDLIST_ABSOLUTE pidl = ILCreateFromPathW(AudioFileOf(g_lib.Path(ids.front())).c_str())) {
            SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0);
            ILFree(pidl);
        }
    } else if (cmd == kCmdProps) {
        ShowTagEditor(ids);
    }
}

void PaintFolders(HWND h) {
    PAINTSTRUCT ps{};
    HDC dc = BeginPaint(h, &ps);
    RECT rc{};
    GetClientRect(h, &rc);
    int saved = SaveDC(dc);
    SelectObject(dc, g.font);
    SetBkMode(dc, TRANSPARENT);
    const auto& p = P();
    FillSolid(dc, rc, Ref(p.surface));
    int height = S(kFolderRowHeight);
    const Rgb colors[] = {p.accent, p.amber, p.error, p.ok, p.accent2};
    for (int row = folderScroll, top = 0; row < (int)folderRows.size() && top < rc.bottom; ++row, top += height) {
        int index = folderRows[row];
        if (index >= (int)g.playlists.size() || !g.playlists[index].Folder()) continue;
        const auto& pl = g.playlists[index];
        RECT r{0, top, rc.right, top + height};
        Rgb bg = index == folderHot ? p.hover : index == g.active ? p.select : p.surface;
        FillSolid(dc, r, Ref(bg));
        auto ink = Ref(colors[pl.rules[7] - '0']);
        int y = top + height / 2;
        FillSolid(dc, {S(9), y - S(5), S(15), y}, ink);
        FillSolid(dc, {S(9), y - S(3), S(23), y + S(5)}, ink);
        r.left += S(30);
        r.right -= S(5);
        SetTextColor(dc, index == g.active || index == folderHot ? Ref(TextOn(bg)) : Ref(p.text));
        DrawTextW(dc, pl.name.c_str(), -1, &r, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
    }
    if (folderDragging && folderDropSlot >= 0) {
        int lineY = (folderDropSlot - folderScroll) * height;
        if (lineY >= 0 && lineY <= rc.bottom) {
            int y = std::clamp(lineY, 0, (int)rc.bottom - S(2));
            FillSolid(dc, {0, y, rc.right, y + S(2)}, Ref(p.accent));
        }
    }
    FillSolid(dc, {rc.right - S(1), 0, rc.right, rc.bottom}, Ref(p.border));
    RestoreDC(dc, saved);
    EndPaint(h, &ps);
}

LRESULT CALLBACK FolderProc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
    POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    switch (msg) {
    case WM_PAINT: PaintFolders(h); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_SIZE:
    case WM_MOUSEWHEEL:
        if (msg == WM_MOUSEWHEEL) folderScroll += GET_WHEEL_DELTA_WPARAM(wp) > 0 ? -3 : 3;
        folderScroll = std::clamp(folderScroll, 0, std::max(0, (int)folderRows.size() - FolderPage()));
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK: {
        int i = FolderHit(pt);
        if (i >= 0 && (h == g.list ? pt.x >= S(24) && pt.x < S(52) : pt.x < S(28))) {
            g.playlists[i].CycleColor();
            g.dirty = true;
            RefreshTabs();
        } else if (i >= 0 && msg == WM_LBUTTONDOWN) {
            pressedFolder = g.playlists[i].identity;
            folderDragging = false;
            folderPress = pt;
            folderDropSlot = -1;
            SetCapture(h);
        }
        return 0;
    }
    case WM_MOUSEMOVE: {
        if (pressedFolder) {
            if (!folderDragging &&
                (std::abs(pt.x - folderPress.x) >= GetSystemMetrics(SM_CXDRAG) ||
                 std::abs(pt.y - folderPress.y) >= GetSystemMetrics(SM_CYDRAG))) {
                folderDragging = true;
                SetFolderHot(-1);
            }
            if (folderDragging) {
                SetCursor(LoadCursorW(nullptr, IDC_SIZEALL));
                int markRow = -1;
                bool after = false;
                int slot = FolderDropSlotAt(h, pt, markRow, after);
                if (h == g.list) {
                    LVINSERTMARK mark{sizeof(mark), (DWORD)(after ? LVIM_AFTER : 0), markRow, 0};
                    ListView_SetInsertMark(g.list, &mark);
                } else if (slot != folderDropSlot) {
                    folderDropSlot = slot;
                    InvalidateRect(h, nullptr, FALSE);
                }
                return 0;
            }
        }
        TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, h, 0};
        TrackMouseEvent(&track);
        SetFolderHot(FolderHit(pt));
        return 0;
    }
    case WM_MOUSELEAVE: SetFolderHot(-1); return 0;
    case WM_LBUTTONUP: {
        auto identity = pressedFolder;
        bool wasDragging = folderDragging;
        int markRow = -1;
        bool after = false;
        int slot = wasDragging ? FolderDropSlotAt(h, pt, markRow, after) : -1;
        if (GetCapture() == h) ReleaseCapture();
        ClearFolderDrag(h);
        if (!identity) return 0;
        if (wasDragging) {
            std::vector<int> visible;
            if (h == g.list) {
                for (const auto& line : lines)
                    if (line.item == -1) visible.push_back(line.index);
            } else {
                visible = folderRows;
            }
            int mySlot = -1;
            for (int k = 0; k < (int)visible.size(); ++k)
                if (g.playlists[visible[k]].identity == identity) { mySlot = k; break; }
            if (mySlot >= 0 && slot >= 0 && slot <= (int)visible.size() && slot != mySlot && slot != mySlot + 1) {
                int to = slot > mySlot + 1 ? visible[slot - 1] : visible[slot];
                ReorderPlaylist(visible[mySlot], to);
            }
            return 0;
        }
        int target = FolderHit(pt);
        if (target < 0) return 0;
        for (int i : folderRows) {
            if (g.playlists[i].identity != identity) continue;
            if (target == i && h == g.list) {
                expandedFolder = expandedFolder == identity ? 0 : identity;
                RebuildView(true);
            } else if (target == i) {
                ActivatePlaylist(i);
            }
            break;
        }
        return 0;
    }
    case WM_CAPTURECHANGED: ClearFolderDrag(h); return 0;
    case WM_RBUTTONUP: {
        int i = FolderHit(pt);
        if (i < 0) return 0;
        const auto identity = g.playlists[i].identity;
        int row = (int)(std::find(folderRows.begin(), folderRows.end(), i) - folderRows.begin());
        // Local IDs avoid WM_INITMENUPOPUP disabling items based on g.active instead of `i`.
        enum { kCmdPin = 1, kCmdRename, kCmdColor, kCmdUp, kCmdDown, kCmdTags, kCmdFav, kCmdDelete, kCmdRateBase = 20 };
        std::vector<TrackId> folderIds;
        for (TrackId id : g.playlists[i].items)
            if (g_lib.Contains(id)) folderIds.push_back(id);
        HMENU menu = CreatePopupMenu();
        bool pin = g.playlists[i].FolderShortcut();
        AppendMenuW(menu, MF_STRING, kCmdPin, pin ? L"Open as &Tab" : L"&Close tab");
        AppendMenuW(menu, MF_STRING, kCmdRename, L"&Rename");
        AppendMenuW(menu, MF_STRING, kCmdColor, L"Change co&lor");
        AppendMenuW(menu, MF_STRING | (row > 0 ? MF_ENABLED : MF_GRAYED), kCmdUp, L"Move &up");
        AppendMenuW(menu, MF_STRING | (row + 1 < (int)folderRows.size() ? MF_ENABLED : MF_GRAYED), kCmdDown, L"Move &down");
        if (!folderIds.empty()) {
            int commonRating = -1;
            HMENU ratingMenu = BuildFolderRatingMenu(folderIds, kCmdRateBase, commonRating);
            bool allFav = std::all_of(folderIds.begin(), folderIds.end(), [](TrackId id) { return g_lib.Favorite(id); });
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, MF_STRING, kCmdTags, L"&Edit tags / info...");
            AppendMenuW(menu, MF_STRING | (allFav ? MF_CHECKED : 0), kCmdFav, L"&Favorite");
            AppendMenuW(menu, MF_POPUP, (UINT_PTR)ratingMenu, L"Rat&ing");
        }
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, kCmdDelete, L"D&elete folder");
        ClientToScreen(h, &pt);
        int cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, g.hwnd, nullptr);
        DestroyMenu(menu);
        if (!cmd || i >= (int)g.playlists.size() || g.playlists[i].identity != identity) return 0;
        if (cmd == kCmdRename) BeginRename(i);
        else if (cmd == kCmdPin && !pin) RemovePlaylist(i, true);
        else if (cmd == kCmdDelete) RemovePlaylist(i);
        else if (cmd == kCmdTags) ShowTagEditor(folderIds);
        else if (cmd == kCmdFav) ToggleFavorites(folderIds);
        else if (cmd >= kCmdRateBase && cmd <= kCmdRateBase + 5) ApplyFolderRating(folderIds, cmd - kCmdRateBase);
        else if (cmd == kCmdColor) {
            g.playlists[i].CycleColor();
            g.dirty = true;
            RefreshTabs();
        } else if (cmd == kCmdPin) {
            ActivatePlaylist(i);
            OnCommand(IDM_PIN_FOLDER, 0, nullptr);
        } else {
            int nextRow = row + (cmd == kCmdUp ? -1 : 1);
            if (nextRow >= 0 && nextRow < (int)folderRows.size()) ReorderPlaylist(i, folderRows[nextRow]);
        }
        return 0;
    }
    case WM_NCDESTROY:
        folderPane = nullptr;
        pressedFolder = 0;
        RemoveWindowSubclass(h, FolderProc, 0);
        break;
    }
    return DefSubclassProc(h, msg, wp, lp);
}
}  // namespace

int BuildFolderLines() {
    lines.clear();
    if (g.playlists.empty() || CanvasActive() || FoobarMode() || ApolloMode() || SpotifyMode()) return 0;
    EnsurePlaylistIdentities();
    if (folderSelIdentity && folderSelIdentity != expandedFolder) ClearFolderSelection();
    bool expandedStillVisible = false;
    for (int i : FolderRows(g.playlists)) {
        if (i == g.active) continue;
        const auto& pl = g.playlists[i];
        lines.push_back({i, -1, 0, 0});
        if (pl.identity != expandedFolder) continue;
        expandedStillVisible = true;
        PruneFolderSelection(i);
        int n = (int)pl.items.size();
        for (int j = 0; j < n;) {
            if (!g_lib.Contains(pl.items[j])) {
                lines.push_back({i, j, 0, 0});
                ++j;
                continue;
            }
            const Track& first = g_lib[pl.items[j]];
            int k = j + 1;
            if (first.album)
                while (k < n && g_lib.Contains(pl.items[k]) && SameAlbum(first, g_lib[pl.items[k]])) ++k;
            int run = k - j;
            if (first.album && run >= 2) {
                lines.push_back({i, -2, j, run});
                for (int m = j; m < k; ++m) lines.push_back({i, m, j, run});
                j = k;
            } else {
                lines.push_back({i, j, 0, 0});
                ++j;
            }
        }
    }
    if (!expandedStillVisible) ClearFolderSelection();
    return (int)lines.size();
}

bool DrawFolderLine(HDC dc, int row, RECT r) {
    if (row < 0 || row >= (int)lines.size()) return false;
    auto [i, item, runStart, runCount] = lines[row];
    if (i >= (int)g.playlists.size() || !g.playlists[i].Folder()) return false;
    const auto& pl = g.playlists[i];
    int saved = SaveDC(dc);
    const auto& p = P();
    const Rgb colors[] = {p.accent, p.amber, p.error, p.ok, p.accent2};
    Rgb folderRgb = colors[pl.rules[7] - '0'];
    auto ink = Ref(folderRgb);
    bool hot = item == -1 && i == folderHot;
    bool sel = false;
    if (pl.identity == folderSelIdentity && !folderSel.empty()) {
        if (item >= 0) sel = folderSel.count(item) != 0;
        else if (item == -2) {
            sel = runCount > 0;
            for (int k = runStart; k < runStart + runCount && sel; ++k)
                if (!folderSel.count(k)) sel = false;
        }
    }
    Rgb baseBg = item == -1 ? p.surface : BlendColor(p.surface, p.bg, 0.35);
    Rgb bg = hot ? p.hover
                 : sel ? p.select
                       : (item != -1 && row == folderHotItem) ? BlendColor(p.hover, baseBg, 0.45) : baseBg;
    FillSolid(dc, r, Ref(bg));
    SelectObject(dc, g.font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, Ref((hot || sel) ? TextOn(bg) : p.text));
    constexpr UINT flags = DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS;
    if (item == -1) {
        int y = (r.top + r.bottom) / 2;
        if (hot) {
            r.left = S(8);
            DrawTextW(dc, pl.identity == expandedFolder ? L"\x25BE" : L"\x25B8", 1, &r, flags);
        }
        FillSolid(dc, {S(29), y - S(5), S(35), y}, ink);
        FillSolid(dc, {S(29), y - S(3), S(43), y + S(5)}, ink);
        r.left = S(54);
        DrawTextW(dc, pl.name.c_str(), -1, &r, flags);
        r.right -= S(22);
        SetTextColor(dc, Ref(p.sub));
        auto count = std::to_wstring(pl.items.size());
        DrawTextW(dc, count.c_str(), -1, &r, flags | DT_RIGHT);
    } else if (item == -2 && runStart < (int)pl.items.size() && g_lib.Contains(pl.items[runStart])) {
        int y = (r.top + r.bottom) / 2;
        FillSolid(dc, {S(35), r.top, S(37), r.bottom}, Ref(BlendColor(folderRgb, bg, 0.25)));
        FillSolid(dc, {S(37), y, S(45), y + S(1)}, Ref(BlendColor(folderRgb, bg, 0.55)));
        const Track& first = g_lib[pl.items[runStart]];
        if (g.fontBold) SelectObject(dc, g.fontBold);
        std::wstring album = g_lib.Str(first.album);
        RECT textRc = r;
        textRc.left = S(54);
        textRc.right -= S(68);
        SIZE sz{};
        GetTextExtentPoint32W(dc, album.c_str(), (int)album.size(), &sz);
        DrawTextW(dc, album.c_str(), -1, &textRc, flags);
        int metaLeft = textRc.left + sz.cx;
        if (metaLeft < textRc.right) {
            SelectObject(dc, g.font);
            SetTextColor(dc, Ref(sel ? TextOn(bg) : p.sub));
            std::wstring meta;
            auto artist = first.albumArtist ? first.albumArtist : first.artist;
            if (artist) meta += L"   \x00B7   " + g_lib.Str(artist);
            if (first.date) meta += L"  (" + std::to_wstring(first.date) + L")";
            RECT metaRc = textRc;
            metaRc.left = metaLeft;
            DrawTextW(dc, meta.c_str(), -1, &metaRc, flags);
        }
        SelectObject(dc, g.font);
        SetTextColor(dc, Ref(sel ? TextOn(bg) : p.sub));
        RECT countRc = r;
        countRc.right -= S(22);
        DrawTextW(dc, std::to_wstring(runCount).c_str(), -1, &countRc, flags | DT_RIGHT);
    } else if (item >= 0 && item < (int)pl.items.size() && g_lib.Contains(pl.items[item])) {
        int y = (r.top + r.bottom) / 2;
        FillSolid(dc, {S(35), r.top, S(37), r.bottom}, Ref(BlendColor(folderRgb, bg, 0.25)));
        if (runCount == 0) FillSolid(dc, {S(37), y, S(45), y + S(1)}, Ref(BlendColor(folderRgb, bg, 0.55)));
        TrackId id = pl.items[item];
        bool playing = id == g.playing && g.playingPl == i;
        if (playing) {
            if (g.fontBold) SelectObject(dc, g.fontBold);
            SetTextColor(dc, Ref(sel ? TextOn(bg) : p.playing));
        }
        const auto& track = g_lib[id];
        if (runCount >= 2) {
            if (track.trackNo > 0) {
                RECT numRc{S(44), r.top, S(68), r.bottom};
                if (!playing) SetTextColor(dc, Ref(sel ? TextOn(bg) : p.sub));
                DrawTextW(dc, std::to_wstring(track.trackNo).c_str(), -1, &numRc, flags | DT_RIGHT);
                SetTextColor(dc, Ref(playing ? (sel ? TextOn(bg) : p.playing) : (sel ? TextOn(bg) : p.text)));
            }
            auto title = track.title ? g_lib.Str(track.title) : StemOf(g_lib.Str(track.file));
            auto albumArtist = track.albumArtist ? track.albumArtist : g_lib[pl.items[runStart]].artist;
            if (track.artist && track.artist != albumArtist) title += L"   \x00B7   " + g_lib.Str(track.artist);
            RECT textRc = r;
            textRc.left = S(76);
            DrawTextW(dc, title.c_str(), -1, &textRc, flags);
        } else {
            auto title = track.title ? g_lib.Str(track.title) : StemOf(g_lib.Str(track.file));
            if (track.artist) title += L"   \x00B7   " + g_lib.Str(track.artist);
            RECT textRc = r;
            textRc.left = S(54);
            DrawTextW(dc, title.c_str(), -1, &textRc, flags);
        }
        if (row + 1 == (int)lines.size() || lines[row + 1].index != i)
            FillSolid(dc, {r.left, r.bottom - S(1), r.right, r.bottom}, Ref(p.border));
    }
    RestoreDC(dc, saved);
    return true;
}

bool FolderDragging() { return folderDragging || itemDragging; }

bool FolderMouse(UINT msg, WPARAM wp, LPARAM lp) {
    if (lines.empty()) return false;
    if ((folderDragging || itemDragging) && msg == WM_SETCURSOR) {
        SetCursor(LoadCursorW(nullptr, IDC_SIZEALL));
        return true;
    }
    if ((pressedFolder || pressedItemFolder) && msg == WM_KEYDOWN && wp == VK_ESCAPE) {
        if (GetCapture() == g.list) ReleaseCapture();
        ClearFolderDrag(g.list);
        return true;
    }
    if (msg == WM_KEYDOWN && !pressedFolder && !pressedItemFolder && !folderSel.empty() && folderSelIdentity) {
        int selFolder = -1;
        for (int k = 0; k < (int)g.playlists.size(); ++k)
            if (g.playlists[k].identity == folderSelIdentity) { selFolder = k; break; }
        if (selFolder < 0 || g.playlists[selFolder].identity != expandedFolder) {
            ClearFolderSelection();
            if (wp == VK_ESCAPE || wp == VK_DELETE) return true;
        }
        if (selFolder >= 0 && wp == VK_DELETE) {
            auto indices = SortedFolderSelection(selFolder);
            if (!indices.empty()) {
                std::wstring name = g.playlists[selFolder].name;
                RemoveFolderItems(selFolder, indices);
                RebuildView(true);
                RefreshNext();
                ShowMessage(L"Removed from " + name + L".");
                return true;
            }
        } else if (wp == VK_ESCAPE) {
            ClearFolderSelection();
            return true;
        }
    }
    if (msg == WM_CAPTURECHANGED) { ClearFolderDrag(g.list); return false; }
    if (msg != WM_LBUTTONDOWN && msg != WM_LBUTTONUP && msg != WM_LBUTTONDBLCLK &&
        msg != WM_RBUTTONDOWN && msg != WM_RBUTTONUP && msg != WM_MOUSEMOVE && msg != WM_MOUSELEAVE) return false;
    if (msg == WM_MOUSELEAVE) { SetFolderHot(-1); return false; }
    POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    int row = ListLine(pt);
    auto folderIndexOf = [](uint64_t id) {
        for (int k = 0; k < (int)g.playlists.size(); ++k)
            if (g.playlists[k].identity == id) return k;
        return -1;
    };
    auto lineRange = [](const FolderLine& ln, int& lo, int& hi) {
        if (ln.item == -2) { lo = ln.start; hi = ln.start + ln.count - 1; }
        else { lo = ln.item; hi = ln.item; }
    };
    if (pressedItemFolder) {
        if (msg == WM_MOUSEMOVE) {
            if (!itemDragging &&
                (std::abs(pt.x - itemPress.x) >= GetSystemMetrics(SM_CXDRAG) ||
                 std::abs(pt.y - itemPress.y) >= GetSystemMetrics(SM_CYDRAG))) {
                itemDragging = true;
                SetFolderHot(-1);
            }
            if (itemDragging) {
                SetCursor(LoadCursorW(nullptr, IDC_SIZEALL));
                RECT client{}, hdr{};
                GetClientRect(g.list, &client);
                LONG topEdge = 0;
                if (HWND hHdr = ListView_GetHeader(g.list)) {
                    GetWindowRect(hHdr, &hdr);
                    topEdge = hdr.bottom - hdr.top;
                }
                if (pt.y >= topEdge && pt.y < topEdge + S(24)) ListView_Scroll(g.list, 0, -S(kFolderRowHeight));
                else if (pt.y <= client.bottom && pt.y > client.bottom - S(24)) ListView_Scroll(g.list, 0, S(kFolderRowHeight));
                row = ListLine(pt);
                LVINSERTMARK mark{sizeof(mark), 0, -1, 0};
                if (row >= 0 && g.playlists[lines[row].index].identity == pressedItemFolder && lines[row].item != -1) {
                    RECT ir{};
                    ListView_GetItemRect(g.list, row, &ir, LVIR_BOUNDS);
                    mark.iItem = row;
                    mark.dwFlags = pt.y > (ir.top + ir.bottom) / 2 ? LVIM_AFTER : 0;
                    SetFolderHot(-1);
                } else if (row >= 0 && g.playlists[lines[row].index].identity != pressedItemFolder) {
                    SetFolderHot(lines[row].index);
                } else if (row < 0 && g.active == 0 && !lines.empty()) {
                    if (pt.y < topEdge) {
                        mark.iItem = 0;
                        mark.dwFlags = 0;
                    } else {
                        mark.iItem = (int)lines.size() - 1;
                        mark.dwFlags = LVIM_AFTER;
                    }
                    SetFolderHot(-1);
                } else {
                    SetFolderHot(-1);
                }
                ListView_SetInsertMark(g.list, &mark);
            }
            return true;
        }
        if (msg == WM_LBUTTONUP) {
            uint64_t identity = pressedItemFolder;
            int srcItem = pressedItemIndex;
            bool wasDragging = itemDragging;
            bool wasSelected = pressedItemWasSelected;
            bool wasAlbum = pressedItemAlbum;
            if (GetCapture() == g.list) ReleaseCapture();
            ClearFolderDrag(g.list);
            SetFolderHot(-1);
            int srcFolder = folderIndexOf(identity);
            if (srcFolder < 0) return true;
            if (!wasDragging) {
                if (!wasAlbum && !(GetKeyState(VK_CONTROL) < 0) && !(GetKeyState(VK_SHIFT) < 0) && wasSelected &&
                    folderSel.size() > 1) {
                    folderSelIdentity = identity;
                    folderSel = {srcItem};
                    folderAnchor = srcItem;
                    InvalidateRect(g.list, nullptr, FALSE);
                }
                return true;
            }
            auto indices = SortedFolderSelection(srcFolder);
            if (indices.empty() && srcItem >= 0 && srcItem < (int)g.playlists[srcFolder].items.size())
                indices = {srcItem};
            if (indices.empty()) return true;
            if (row >= 0 && g.playlists[lines[row].index].identity == identity && lines[row].item != -1) {
                RECT ir{};
                ListView_GetItemRect(g.list, row, &ir, LVIR_BOUNDS);
                bool after = pt.y > (ir.top + ir.bottom) / 2;
                int targetPos = lines[row].item == -2
                    ? (after ? lines[row].start + lines[row].count : lines[row].start)
                    : (lines[row].item + (after ? 1 : 0));
                MoveFolderBlock(srcFolder, indices, targetPos);
                RebuildView(true);
            } else if (row >= 0 && lines[row].index != srcFolder) {
                std::vector<TrackId> ids = TracksForIndices(srcFolder, indices);
                const uint64_t sourceIdentity = g.playlists[srcFolder].identity;
                RemoveFolderItems(srcFolder, indices, L"move");
                AppendToList(lines[row].index, ids, sourceIdentity);
            } else if (row < 0 && g.active == 0) {
                RemoveFolderItems(srcFolder, indices);
                RebuildView(true);
                RefreshNext();
                ShowMessage(L"Moved back to Library.");
            }
            return true;
        }
        return true;
    }
    if (row < 0 && !pressedFolder) {
        if (msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN) ClearFolderSelection();
        SetFolderHot(-1);
        return false;
    }
    if (row >= 0 && lines[row].item != -1 && !pressedFolder) {
        const FolderLine ln = lines[row];
        const auto& pl = g.playlists[ln.index];
        int lo = 0, hi = 0;
        lineRange(ln, lo, hi);
        if (msg == WM_MOUSEMOVE) {
            SetFolderHot(-1, row);
            return false;
        }
        if (msg == WM_LBUTTONDOWN) {
            bool ctrl = (wp & MK_CONTROL) != 0, shift = (wp & MK_SHIFT) != 0;
            bool alreadySel = pl.identity == folderSelIdentity && folderSel.count(lo) != 0;
            if (pl.identity != folderSelIdentity) {
                folderSel.clear();
                folderAnchor = -1;
            }
            folderSelIdentity = pl.identity;
            if (shift && folderAnchor >= 0) {
                if (!ctrl) folderSel.clear();
                int a = std::min(folderAnchor, lo), b = std::max(folderAnchor, hi);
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
            InvalidateRect(g.list, nullptr, FALSE);
            pressedItemFolder = pl.identity;
            pressedItemIndex = lo;
            pressedItemWasSelected = alreadySel;
            pressedItemAlbum = ln.item == -2;
            itemDragging = false;
            itemPress = pt;
            SetCapture(g.list);
        } else if (msg == WM_LBUTTONDBLCLK) {
            PlayTrack(ln.index, lo, true);
        } else if (msg == WM_RBUTTONUP) {
            bool alreadySel = pl.identity == folderSelIdentity && folderSel.count(lo) != 0;
            if (!alreadySel) {
                folderSelIdentity = pl.identity;
                folderSel.clear();
                for (int k = lo; k <= hi; ++k) folderSel.insert(k);
                folderAnchor = lo;
                InvalidateRect(g.list, nullptr, FALSE);
            }
            ShowFolderItemMenu(ln.index, pt);
        }
        return true;
    }
    if (msg != WM_RBUTTONDOWN) FolderProc(g.list, msg, wp, lp, 0, 0);
    return true;
}

namespace {
HWND libPlPane = nullptr;
int libPlScroll = 0, libPlContentW = 0, libPlHot = -1;
bool libPlHotPlay = false;

struct LibPlChip {
    RECT rc{}, playRc{};
    int playlistIndex = -1;  // -1 = "+ New"
};
std::vector<LibPlChip> libPlChips;

std::vector<int> LibraryPlaylistIndices() {
    std::vector<int> out;
    for (int i = 1; i < (int)g.playlists.size(); ++i) {
        const Playlist& pl = g.playlists[i];
        if (pl.kind == PlaylistKind::Library || pl.kind == PlaylistKind::Inbox ||
            pl.kind == PlaylistKind::NowPlaying || pl.Folder())
            continue;
        out.push_back(i);
    }
    return out;
}

void PlayLibraryPlaylist(int plIdx, bool shuffle) {
    if (plIdx < 0 || plIdx >= (int)g.playlists.size()) return;
    const Playlist& pl = g.playlists[plIdx];
    std::vector<TrackId> items = pl.items;
    if (pl.kind == PlaylistKind::Auto && !pl.rules.empty()) {
        AutoPlaylist ap;
        if (ParseAutoPlaylist(pl.rules, ap)) EvaluateAutoPlaylist(ap, items, 1);
    }
    if (items.empty()) {
        ActivatePlaylist(plIdx);
        return;
    }
    if (shuffle && items.size() > 1) {
        for (size_t i = items.size() - 1; i > 0; --i)
            std::swap(items[i], items[g.rng() % (i + 1)]);
    }
    PlayList(items, 0);
}

void PaintLibraryPlaylists(HDC dc, RECT rc) {
    const auto& p = P();
    FillSolid(dc, rc, Ref(p.surface));
    FillSolid(dc, {rc.left, rc.bottom - 1, rc.right, rc.bottom}, Ref(p.border));
    SetBkMode(dc, TRANSPARENT);
    libPlChips.clear();

    const int pad = S(8), h = rc.bottom - rc.top;
    const int chipH = std::max(S(22), h - S(10));
    const int chipY = (h - chipH) / 2;
    HGDIOBJ oldF = SelectObject(dc, g.fontBold ? g.fontBold : g.font);
    const wchar_t* heading = L"Playlists";
    SIZE hsz{};
    GetTextExtentPoint32W(dc, heading, (int)wcslen(heading), &hsz);
    RECT hr{pad, 0, pad + hsz.cx + S(4), h};
    SetTextColor(dc, Ref(p.sub));
    DrawTextW(dc, heading, -1, &hr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(dc, g.font);

    const int startX = hr.right + S(8);
    const int saved = SaveDC(dc);
    IntersectClipRect(dc, startX, 0, rc.right - S(4), h);

    int x = startX - libPlScroll;
    const auto indices = LibraryPlaylistIndices();
    for (int idx : indices) {
        const Playlist& pl = g.playlists[idx];
        size_t count = pl.items.size();
        if (pl.kind == PlaylistKind::Auto && count == 0 && !pl.rules.empty()) {
            AutoPlaylist ap;
            std::vector<TrackId> tmp;
            if (ParseAutoPlaylist(pl.rules, ap)) { EvaluateAutoPlaylist(ap, tmp, 1); count = tmp.size(); }
        }
        std::wstring label = (pl.name == L"Favorites" ? L"\x2665 " : pl.kind == PlaylistKind::Auto ? L"\x25C7 " : L"") +
                             pl.name;
        if (count > 0) label += L" \x00B7 " + std::to_wstring(count);
        SIZE tsz{};
        GetTextExtentPoint32W(dc, label.c_str(), (int)label.size(), &tsz);
        const int chipIdx = (int)libPlChips.size();
        const bool hot = chipIdx == libPlHot;
        const int playW = S(18);
        const int chipW = std::min(S(240), (int)tsz.cx + S(20) + (hot ? playW : 0));
        RECT cr{x, chipY, x + chipW, chipY + chipH};
        RECT pr{cr.right - playW - S(4), chipY + S(2), cr.right - S(4), chipY + chipH - S(2)};
        if (cr.right >= startX && cr.left <= rc.right) {
            const bool active = idx == g.active;
            const Rgb bg = active ? p.select : hot ? p.hover : p.surface2;
            SetDCBrushColor(dc, Ref(bg));
            SetDCPenColor(dc, Ref(active ? p.accent : p.border));
            HGDIOBJ ob = SelectObject(dc, GetStockObject(DC_BRUSH)), op = SelectObject(dc, GetStockObject(DC_PEN));
            RoundRect(dc, cr.left, cr.top, cr.right, cr.bottom, chipH, chipH);
            SelectObject(dc, ob); SelectObject(dc, op);

            RECT tr{cr.left + S(10), cr.top, (hot ? pr.left : cr.right) - S(6), cr.bottom};
            SetTextColor(dc, Ref(active ? p.selectText : p.text));
            DrawTextW(dc, label.c_str(), -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
            if (hot) {
                SetTextColor(dc, Ref(libPlHotPlay ? p.accent : p.sub));
                DrawTextW(dc, L"\x25B6", 1, &pr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            }
        }
        libPlChips.push_back({cr, hot ? pr : RECT{}, idx});
        x += chipW + S(6);
    }

    // "+ New" button at the end of the strip
    {
        const int chipIdx = (int)libPlChips.size();
        const bool hot = chipIdx == libPlHot;
        const int addW = S(28);
        RECT cr{x, chipY, x + addW, chipY + chipH};
        if (cr.right >= startX && cr.left <= rc.right) {
            SetDCBrushColor(dc, Ref(hot ? p.hover : p.surface2));
            SetDCPenColor(dc, Ref(p.border));
            HGDIOBJ ob = SelectObject(dc, GetStockObject(DC_BRUSH)), op = SelectObject(dc, GetStockObject(DC_PEN));
            RoundRect(dc, cr.left, cr.top, cr.right, cr.bottom, chipH, chipH);
            SelectObject(dc, ob); SelectObject(dc, op);
            SetTextColor(dc, Ref(hot ? p.text : p.sub));
            DrawTextW(dc, L"+", 1, &cr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        }
        libPlChips.push_back({cr, {}, -1});
        x += addW + S(8);
    }

    RestoreDC(dc, saved);
    SelectObject(dc, oldF);
    libPlContentW = std::max(0, (x + libPlScroll) - startX);
    const int availW = std::max(1, (int)rc.right - startX - S(4));
    libPlScroll = std::clamp(libPlScroll, 0, std::max(0, libPlContentW - availW));
}

LRESULT CALLBACK LibPlProc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
    switch (msg) {
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: DoubleBufferedPaint(h, PaintLibraryPlaylists); return 0;
        case WM_MOUSEMOVE: {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            int hit = -1;
            bool onPlay = false;
            for (int i = 0; i < (int)libPlChips.size(); ++i) {
                if (PtInRect(&libPlChips[i].rc, pt)) {
                    hit = i;
                    onPlay = !IsRectEmpty(&libPlChips[i].playRc) && PtInRect(&libPlChips[i].playRc, pt) != FALSE;
                    break;
                }
            }
            if (hit != libPlHot || onPlay != libPlHotPlay) {
                libPlHot = hit;
                libPlHotPlay = onPlay;
                InvalidateRect(h, nullptr, FALSE);
            }
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, h, 0};
            TrackMouseEvent(&tme);
            return 0;
        }
        case WM_MOUSELEAVE:
            if (libPlHot != -1 || libPlHotPlay) {
                libPlHot = -1;
                libPlHotPlay = false;
                InvalidateRect(h, nullptr, FALSE);
            }
            return 0;
        case WM_MOUSEWHEEL: {
            RECT rc{};
            GetClientRect(h, &rc);
            int maxS = std::max(0, libPlContentW - std::max(1, (int)rc.right - S(80)));
            libPlScroll = std::clamp(libPlScroll - GET_WHEEL_DELTA_WPARAM(wp) / 2, 0, maxS);
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT && libPlHot >= 0) {
                SetCursor(LoadCursorW(nullptr, IDC_HAND));
                return TRUE;
            }
            break;
        case WM_LBUTTONUP: {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            for (const auto& ch : libPlChips) {
                if (!PtInRect(&ch.rc, pt)) continue;
                if (ch.playlistIndex < 0) {
                    OnCommand(IDM_NEW_PL, 0, nullptr);
                } else if (!IsRectEmpty(&ch.playRc) && PtInRect(&ch.playRc, pt)) {
                    PlayLibraryPlaylist(ch.playlistIndex, false);
                } else {
                    ActivatePlaylist(ch.playlistIndex);
                }
                return 0;
            }
            return 0;
        }
        case WM_RBUTTONUP: {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            for (const auto& ch : libPlChips) {
                if (ch.playlistIndex < 0 || !PtInRect(&ch.rc, pt)) continue;
                const int idx = ch.playlistIndex;
                const uint64_t identity = g.playlists[idx].identity;
                enum { kPlay = 1, kShuffle, kQueue, kOpen, kRename };
                HMENU m = CreatePopupMenu();
                AppendMenuW(m, MF_STRING, kPlay, L"&Play");
                AppendMenuW(m, MF_STRING, kShuffle, L"&Shuffle play");
                AppendMenuW(m, MF_STRING, kQueue, L"Add to &queue");
                AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
                AppendMenuW(m, MF_STRING, kOpen, L"&Open playlist");
                if (g.playlists[idx].kind == PlaylistKind::Static)
                    AppendMenuW(m, MF_STRING, kRename, L"&Rename");
                ClientToScreen(h, &pt);
                int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, g.hwnd, nullptr);
                DestroyMenu(m);
                if (!cmd || idx >= (int)g.playlists.size() || g.playlists[idx].identity != identity) return 0;
                if (cmd == kPlay) PlayLibraryPlaylist(idx, false);
                else if (cmd == kShuffle) PlayLibraryPlaylist(idx, true);
                else if (cmd == kQueue) {
                    std::vector<TrackId> items = g.playlists[idx].items;
                    if (g.playlists[idx].kind == PlaylistKind::Auto && !g.playlists[idx].rules.empty()) {
                        AutoPlaylist ap;
                        if (ParseAutoPlaylist(g.playlists[idx].rules, ap)) EvaluateAutoPlaylist(ap, items, 1);
                    }
                    QueueTracks(items, false);
                } else if (cmd == kOpen) ActivatePlaylist(idx);
                else if (cmd == kRename) { ActivatePlaylist(idx); BeginRename(idx); }
                return 0;
            }
            return 0;
        }
        case WM_NCDESTROY:
            libPlPane = nullptr;
            libPlChips.clear();
            RemoveWindowSubclass(h, LibPlProc, 0);
            break;
    }
    return DefSubclassProc(h, msg, wp, lp);
}
}  // namespace

HWND LibraryPlaylistsPane(bool create) {
    if (!libPlPane && create) {
        libPlPane = CreateWindowExW(0, L"STATIC", nullptr, WS_CHILD | SS_NOTIFY, 0, 0, 0, 0,
                                    g.hwnd, nullptr, g.inst, nullptr);
        SetWindowSubclass(libPlPane, LibPlProc, 0, 0);
    }
    return libPlPane;
}

HWND FolderPane(bool create) {
    if (!folderPane && create) {
        folderPane = CreateWindowExW(0, L"STATIC", nullptr, WS_CHILD | SS_NOTIFY, 0, 0, 0, 0,
                                     g.hwnd, nullptr, g.inst, nullptr);
        SetWindowSubclass(folderPane, FolderProc, 0, 0);
    }
    return folderPane;
}

bool FolderDragOver(const POINT* screen) {
    POINT pt = screen ? *screen : POINT{};
    HWND target = CanvasActive() ? folderPane : g.list;
    if (!screen || !target || !(GetWindowLongW(target, GWL_STYLE) & WS_VISIBLE)) {
        SetFolderHot(-1);
        return false;
    }
    ScreenToClient(target, &pt);
    SetFolderHot(FolderHit(pt));
    if (target == g.list) return folderHot >= 0;
    RECT rc{};
    GetClientRect(folderPane, &rc);
    return PtInRect(&rc, pt);
}

void AppendToList(int index, const std::vector<TrackId>& ids, uint64_t sourceIdentity) {
    if (index < 0 || index >= (int)g.playlists.size() || ids.empty()) return;
    auto& pl = g.playlists[index];
    if (pl.kind != PlaylistKind::Static) return;
    std::vector<TrackId> toAdd = ids;
    if (pl.Folder()) {
        std::unordered_set<TrackId> seen(pl.items.begin(), pl.items.end());
        std::erase_if(toAdd, [&](TrackId id) { return !seen.insert(id).second; });
        if (toAdd.empty()) {
            ShowMessage(L"Already in " + pl.name + L".");
            return;
        }
    }
    auto before = pl.items;
    pl.items.insert(pl.items.end(), toAdd.begin(), toAdd.end());
    RecordPlaylistEdit(pl, std::move(before), L"add");
    if (pl.Folder() && Active().Folder() && g.active != index) {
        std::unordered_set<TrackId> moved(toAdd.begin(), toAdd.end());
        auto srcBefore = Active().items;
        std::vector<uint32_t> mapping(srcBefore.size(), UINT32_MAX);
        std::vector<TrackId> kept;
        kept.reserve(srcBefore.size());
        for (size_t i = 0; i < srcBefore.size(); ++i) {
            if (moved.count(srcBefore[i])) continue;
            mapping[i] = (uint32_t)kept.size();
            kept.push_back(srcBefore[i]);
        }
        if (kept.size() != srcBefore.size()) {
            Active().items = std::move(kept);
            RecordPlaylistEdit(Active(), std::move(srcBefore), L"move");
            RemapOccurrences(g.active, mapping);
        }
    }
    g.dirty = true;
    if (index == g.active || pl.identity == expandedFolder || sourceIdentity == expandedFolder ||
        (pl.Folder() && (g.active == 0 || Active().Folder())))
        RefreshViewKeepingSelection();
    else RefreshTabs();
    RefreshNext();
    ShowMessage((pl.Folder() ? L"Moved to " : L"Added to ") + pl.name + L".");
}

bool DropInFolder(POINT screen, const std::vector<TrackId>& ids) {
    if (!FolderDragOver(&screen)) return false;
    int index = folderHot;
    SetFolderHot(-1);
    if (index >= 0 && index != g.active) AppendToList(index, ids);
    return true;
}

void ShowAutoTabMenu(int tab) {
    RECT r{};
    if (!IsAutoTab(tab) || !TabCtrl_GetItemRect(g.tabs, tab, &r)) return;
    MapWindowPoints(g.tabs, nullptr, reinterpret_cast<POINT*>(&r), 2);
    HMENU m = CreatePopupMenu();
    constexpr int kFirst = 1;  // + playlist index; returned, not posted
    for (int i = 0; i < (int)g.playlists.size(); ++i) {
        if (g.playlists[i].kind != PlaylistKind::Auto) continue;
        std::wstring name;
        for (wchar_t c : g.playlists[i].name) name += c == L'&' ? L"&&" : std::wstring(1, c);  // no mnemonics
        if (g.layout.tabCounts) name += L"\t" + std::to_wstring(g.playlists[i].items.size());
        AppendMenuW(m, MF_STRING | (i == g.active ? MF_CHECKED : 0), kFirst + i, name.c_str());
    }
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, IDM_NEW_AUTO, L"&New auto-playlist...");
    if (g.playlists[PlaylistOfTab(tab)].kind == PlaylistKind::Auto && PlaylistOfTab(tab) == g.active)
        AppendMenuW(m, MF_STRING, IDM_EDIT_AUTO, L"&Edit rules...");
    TPMPARAMS avoid{sizeof(avoid), r};
    int picked = (int)TrackPopupMenuEx(m, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN | TPM_VERTICAL, r.left, r.bottom,
                                       g.hwnd, &avoid);
    DestroyMenu(m);
    if (picked == IDM_NEW_AUTO || picked == IDM_EDIT_AUTO) PostMessageW(g.hwnd, WM_COMMAND, picked, 0);
    else if (picked >= kFirst && picked - kFirst < (int)g.playlists.size()) ActivatePlaylist(picked - kFirst);
}

// Repaints the tab captions from g.playlists: name, an auto-playlist marker and, when the layout
// asks for it, the item count. The auto-playlists share one tab (TabSlots) that names the one it
// shows, with a ▾ for its menu.
// WM_SETREDRAW brackets the updates so the control does not flicker while the count changes.
void RefreshTabs() {
    EnsurePlaylistIdentities();
    if (!g.playlists.empty() && g.active < (int)g.playlists.size() && Active().kind == PlaylistKind::Auto)
        g.autoTabShown = Active().identity;
    folderRows = FolderRows(g.playlists);
    if (g.list) InvalidateRect(g.list, nullptr, FALSE);
    if (folderPane) {
        folderScroll = std::min(folderScroll, std::max(0, (int)folderRows.size() - FolderPage()));
        InvalidateRect(folderPane, nullptr, FALSE);
    }
    if (libPlPane) InvalidateRect(libPlPane, nullptr, FALSE);
    g.tabSlots = TabSlots(g.playlists, g.groupAutoTabs, ShownAuto());
    if (!g.tabs) return;
    SendMessageW(g.tabs, WM_SETREDRAW, FALSE, 0);
    const int count = (int)g.tabSlots.size();
    while (TabCtrl_GetItemCount(g.tabs) > count) TabCtrl_DeleteItem(g.tabs, TabCtrl_GetItemCount(g.tabs) - 1);
    for (int tab = 0; tab < count; ++tab) {
        const Playlist& pl = g.playlists[g.tabSlots[tab]];
        std::wstring name = (pl.kind == PlaylistKind::Auto ? L"\x25C7 " : L"") + pl.name;
        if (pl.Folder()) name = L"     " + name;
        if (IsAutoTab(tab)) name += L" \x25BE";
        if (g.layout.tabCounts) name += L" (" + std::to_wstring(pl.items.size()) + L")";
        TCITEMW item{};
        item.mask = TCIF_TEXT;
        item.pszText = name.data();
        if (tab < TabCtrl_GetItemCount(g.tabs)) TabCtrl_SetItem(g.tabs, tab, &item);
        else TabCtrl_InsertItem(g.tabs, tab, &item);
    }
    TabCtrl_SetCurSel(g.tabs, (RadioActive() || OnlineBrowseActive() || ShelfActive()) ? -1 : TabOfPlaylistIndex(g.active));
    if (!RadioActive() && !OnlineBrowseActive() && !ShelfActive()) TabCtrl_SetCurFocus(g.tabs, TabOfPlaylistIndex(g.active));
    SendMessageW(g.tabs, WM_SETREDRAW, TRUE, 0);
    FitTabs();
}

void UpdateSearchCue() {
    if (!g.search || g.playlists.empty()) return;
    if (RadioActive()) { SendMessageW(g.search, EM_SETCUEBANNER, TRUE, (LPARAM)L"Name, call sign or FM/AM number"); return; }
    if (OnlineBrowseActive()) {
        SendMessageW(g.search, EM_SETCUEBANNER, TRUE, (LPARAM)L"Search songs, genres or decades (e.g. 80s rock)");
        return;
    }
    if (ShelfActive()) {
        SendMessageW(g.search, EM_SETCUEBANNER, TRUE, (LPARAM)L"Filter bookshelf & crate (Ctrl+F)");
        return;
    }
    const Playlist& pl = Active();
    std::wstring cue = (pl.kind == PlaylistKind::Library ? L"Search library" : L"Search " + pl.name) + L" (Ctrl+F)";
    SendMessageW(g.search, EM_SETCUEBANNER, TRUE, (LPARAM)cue.c_str());
}

// Captures the current selection, focus, top row and search text so a playlist switch can restore
// it. Editable playlists remember occurrence indices; views (Library / Inbox / Auto) remember
// stable TrackIds. The album canvas keeps its own scroll / selection state.
PlaylistPosition RememberPosition() {
    PlaylistPosition position;
    position.search = g.filter;
    if (CanvasActive()) {
        position.selected = SelectedTracks();
        LibViewRememberPosition(position);
    } else {
        for (int index : SelectedIndices())
            position.selected.push_back(Active().Editable() ? (uint32_t)index : Active().items[index]);
        auto trackAt = [](int row) {
            int pos = ViewPosNear(row);
            if (pos < 0) return kNone;
            return Active().Editable() ? g.view[pos] : Active().items[g.view[pos]];
        };
        position.focus = trackAt(ListView_GetNextItem(g.list, -1, LVNI_FOCUSED));
        position.top = trackAt(ListView_GetTopIndex(g.list));
    }
    return position;
}

// Reapplies a remembered PlaylistPosition: selection, focus and scroll. Selection keys are stable
// occurrence indices for editable playlists; the top row drops back one header row when it lands on an album's
// first track so the group header stays in view.
void RestorePosition(const PlaylistPosition& position) {
    if (CanvasActive()) {
        LibViewRestorePosition(position);
        return;
    }
    ClearSelection();
    std::unordered_set<TrackId> selected(position.selected.begin(), position.selected.end());
    int top = 0;
    for (int pos = 0; pos < (int)g.view.size(); ++pos) {
        uint32_t key = Active().Editable() ? g.view[pos] : Active().items[g.view[pos]];
        int row = RowOfViewPos(pos);
        UINT state = (selected.count(key) ? LVIS_SELECTED : 0) | (key == position.focus ? LVIS_FOCUSED : 0);
        if (state) ListView_SetItemState(g.list, row, state, state);
        // An album's first track brings its header along.
        if (key == position.top) top = HeaderGroupOfRow(row - 1) >= 0 ? row - 2 : row;
    }
    RECT r{};
    if (!g.view.empty() && ListView_GetItemRect(g.list, 0, &r, LVIR_BOUNDS))
        ListView_Scroll(g.list, 0, (top - ListView_GetTopIndex(g.list)) * (r.bottom - r.top));
}

// Switches the active playlist: persists the outgoing position, restores the incoming one, and
// rebuilds the view and sort arrow. restoringView guards the search box so the programmatic text
// change is not treated as typing.
void ActivatePlaylist(int index) {
    if (index < 0 || index >= (int)g.playlists.size()) return;
    bool wasSpecial = RadioActive() || OnlineBrowseActive() || ShelfActive();
    LeaveRadio();
    LeaveOnlineBrowse();
    LeaveShelf();
    EndRename(true);
    FlushSearch();
    bool contentFocused = GetFocus() == g.list || GetFocus() == g.libView;
    const bool switched = index != g.active;
    if (switched && !wasSpecial) Active().position = RememberPosition();
    g.active = index;
    // RebuildView refreshes the slots, including the Library's folder shortcuts.
    TabCtrl_SetCurSel(g.tabs, TabOfPlaylistIndex(index));
    const Playlist& pl = g.playlists[index];
    UpdateSearchCue();
    g.sortColumn = pl.sortColumn;
    g.sortAscending = pl.sortAscending;
    SetSortArrow(g.sortColumn, g.sortAscending);
    g.restoringView = true;
    SetTextIfChanged(g.search, g.filter);
    g.restoringView = false;
    ClearSelection();
    RebuildView();
    InvalidateRect(g.tabs, nullptr, TRUE);
    Layout();  // the Library tab has its own browser and view buttons
    RestorePosition(pl.position);
    if (contentFocused) SetFocus(CanvasActive() ? g.libView : g.list);
    if (switched) OnMysteryHallwayStep();
}

std::wstring UniquePlaylistName(const std::wstring& base) {
    return ::UniquePlaylistName(g.playlists, base);
}

void CapturePlaylistPosition() {
    if (RadioActive() || ShelfActive()) return;
    FlushSearch();
    if (!g.playlists.empty()) Active().position = RememberPosition();
}

void RestorePlaylistPosition() {
    if (g.playlists.empty()) return;
    g.filter = Active().position.search;
    g.sortColumn = Active().sortColumn;
    g.sortAscending = Active().sortAscending;
    g.restoringView = true;
    SetTextIfChanged(g.search, g.filter);
    g.restoringView = false;
    SetSortArrow(g.sortColumn, g.sortAscending);
    RebuildView();
    RestorePosition(Active().position);
}

void NewPlaylist(const std::wstring& name) {
    EndRename(true);
    g.playlists.push_back(Playlist{UniquePlaylistName(name), {}});
    RefreshTabs();
    ActivatePlaylist((int)g.playlists.size() - 1);
    g.dirty = true;
}

// Inserts a playlist at `at`, keeping every stored playlist index pointing at the same list.
void InsertPlaylist(int at, Playlist pl) {
    EndRename(true);
    if (!pl.identity) pl.identity = g.nextPlaylistIdentity++;
    g.playlists.insert(g.playlists.begin() + at, std::move(pl));
    for (int* v : {&g.active, &g.playingPl, &g.shufflePl, &g.resumePl, &g.picksPl})
        if (*v >= at) ++*v;
    for (auto& [token, info] : g.tokens)
        if (info.pl >= at) ++info.pl;
    RefreshTabs();
    g.dirty = true;
}

// Rebuilds a view after the library changed, keeping the selection, focus and scroll position.
void RefreshViewKeepingSelection() {
    PlaylistPosition position = RememberPosition();
    RebuildView();
    RestorePosition(position);
}

// Removes a playlist without asking, keeping stored playlist indices pointing at the same lists.
void ErasePlaylist(int index) {
    EndRename(true);
    // Stop any in-flight import for this playlist and drop its queued requests; importMx guards
    // these fields, which are shared with the importer thread.
    {
        std::lock_guard<std::mutex> lock(g.importMx);
        uint64_t identity = g.playlists[index].identity;
        if (g.importTarget == identity) g.importCancel = true;
        std::erase_if(g.importQueue, [&](const ImportRequest& request) { return request.playlistIdentity == identity; });
    }
    g.playlists.erase(g.playlists.begin() + index);
    auto shift = [&](int& v) {
        if (v == index) v = -1;
        else if (v > index) --v;
    };
    shift(g.playingPl);
    shift(g.shufflePl);
    shift(g.resumePl);
    shift(g.picksPl);
    for (auto& [token, info] : g.tokens) shift(info.pl);
    if (g.active > index || g.active >= (int)g.playlists.size()) --g.active;
    RefreshTabs();
    g.dirty = true;
}

// Closes a tab into the reopen stack, which is bounded by count (8) and total items (~200k) so
// closed playlists cannot grow memory without limit. Index 0 (the Library) and the Inbox cannot close.
void RemovePlaylist(int index, bool closeTab) {
    if (index <= 0 || index >= (int)g.playlists.size() || g.playlists[index].kind == PlaylistKind::Inbox) return;
    EndRename(true);
    CapturePlaylistPosition();
    if (closeTab && g.playlists[index].Folder()) {
        g.playlists[index].rules[8] = '-';
        g.dirty = true;
        if (index == g.active) ActivatePlaylist(0);
        else RefreshTabs();
        return;
    }
    g.closedPlaylists.push_back({std::move(g.playlists[index]), index});
    size_t retained = 0;
    for (const auto& closed : g.closedPlaylists) retained += closed.playlist.items.size();
    while (g.closedPlaylists.size() > 8 || (retained > 200000 && g.closedPlaylists.size() > 1)) {
        retained -= g.closedPlaylists.front().playlist.items.size();
        g.closedPlaylists.pop_front();
    }
    // Keep the identity until ErasePlaylist has cancelled its pending imports.
    g.playlists[index].identity = g.closedPlaylists.back().playlist.identity;
    ErasePlaylist(index);
    RestorePlaylistPosition();
    Layout();
    RefreshNext();
    g.compactPending = true;
    ShowMessage(L"Playlist closed. Ctrl+Shift+T reopens it.");
}

// Moves a tab left or right. The Library (index 0) never moves, and every stored playlist index is
// remapped so playback and the queue keep pointing at the same lists.
void ReorderPlaylist(int from, int to) {
    if (from <= 0 || to <= 0) return;  // the Library remains the first tab
    EndRename(true);
    CapturePlaylistPosition();
    if (!MovePlaylist(g.playlists, from, to)) return;
    for (int* index : {&g.active, &g.playingPl, &g.shufflePl, &g.resumePl, &g.picksPl})
        *index = RemapPlaylistIndex(*index, from, to);
    for (auto& [token, info] : g.tokens) info.pl = RemapPlaylistIndex(info.pl, from, to);
    RebuildView(true);
    g.dirty = true;
}

// Moves the active playlist one tab over. Past the shared auto-playlist tab means past all of its
// playlists; one of those stays where it is, since the shared tab keeps its place.
void MoveActiveTab(int direction) {
    if (Active().FolderShortcut()) {
        int row = (int)(std::find(folderRows.begin(), folderRows.end(), g.active) - folderRows.begin()) + direction;
        if (row >= 0 && row < (int)folderRows.size()) ReorderPlaylist(g.active, folderRows[row]);
        return;
    }
    int tab = TabOfPlaylistIndex(g.active);
    if (IsAutoTab(tab)) return;
    int to = PlaylistOfTab(tab + direction);
    if (to < 0) return;
    if (IsAutoTab(tab + direction))
        for (int i = 0; i < (int)g.playlists.size(); ++i)
            if (g.playlists[i].kind == PlaylistKind::Auto && (direction > 0 || to > i)) to = i;
    ReorderPlaylist(g.active, to);
}

// Copies the active playlist into a new static playlist named "... copy", inserted after it. Auto
// playlists become static copies: their rules cannot be duplicated verbatim, so they are dropped.
void DuplicatePlaylist() {
    EndRename(true);
    CapturePlaylistPosition();
    Playlist copy = Active();
    if (copy.IsView()) {
        std::unordered_map<TrackId, uint32_t> positions;
        positions.reserve(copy.items.size());
        for (uint32_t i = 0; i < copy.items.size(); ++i) positions.emplace(copy.items[i], i);
        auto remap = [&](TrackId& id) {
            auto it = positions.find(id);
            id = it == positions.end() ? kNone : it->second;
        };
        for (auto& id : copy.position.selected) remap(id);
        for (TrackId* id : {&copy.position.focus, &copy.position.top, &copy.position.expanded}) remap(*id);
    }
    copy.name = UniquePlaylistName(copy.name + L" copy");
    copy.kind = PlaylistKind::Static;
    SanitizePlaylistPosition(copy);
    copy.rules.clear();
    copy.history = {};  // a new list starts with nothing to undo
    copy.identity = g.nextPlaylistIdentity++;
    int target = g.active + 1;
    InsertPlaylist(target, std::move(copy));
    ActivatePlaylist(target);
}

// Reopens the most recently closed playlist at its old index. Its stored identity is kept so any
// token or pending import still referring to it reattaches to the restored tab.
void ReopenPlaylist() {
    if (g.closedPlaylists.empty()) return;
    EndRename(true);
    CapturePlaylistPosition();
    auto closed = std::move(g.closedPlaylists.back());
    g.closedPlaylists.pop_back();
    int target = std::clamp(closed.index, 1, (int)g.playlists.size());
    closed.playlist.name = UniquePlaylistName(closed.playlist.name);
    uint64_t identity = closed.playlist.identity;
    InsertPlaylist(target, std::move(closed.playlist));
    for (auto& [token, info] : g.tokens) if (info.playlistIdentity == identity) info.pl = target;
    if (auto playing = g.tokens.find(g.playingToken); playing != g.tokens.end()) g.playingPl = playing->second.pl;
    ActivatePlaylist(target);
    RefreshNext();
}

// Inline rename:
// Inline rename: an edit box over the tab.
int g_renameIndex = -1;

// Closes the rename edit. On commit it trims surrounding whitespace, de-duplicates the name
// case-insensitively (a unique suffix is appended if needed) and marks the library dirty, then
// rebuilds the tabs.
void EndRename(bool commit) {
    if (!g.rename) return;
    HWND edit = g.rename;
    g.rename = nullptr;
    if (commit && g_renameIndex >= 0 && g_renameIndex < (int)g.playlists.size()) {
        wchar_t buf[129];
        GetWindowTextW(edit, buf, (int)std::size(buf));
        std::wstring name = buf;
        size_t b = name.find_first_not_of(L" \t"), e = name.find_last_not_of(L" \t");
        if (b != std::wstring::npos) {
            std::wstring clean = CleanPlaylistName(name.substr(b, e - b + 1));
            bool duplicate = false;
            for (int i = 0; i < (int)g.playlists.size(); ++i)
                if (i != g_renameIndex && CompareStringOrdinal(g.playlists[i].name.c_str(), -1, clean.c_str(), -1, TRUE) == CSTR_EQUAL)
                    duplicate = true;
            g.playlists[g_renameIndex].name = duplicate ? UniquePlaylistName(clean) : clean;
            g.dirty = true;
        }
    }
    DestroyWindow(edit);
    RefreshTabs();
    UpdateSearchCue();
    SetFocus(g.list);
}

// Keyboard handling for the rename box: swallows the keys so they do not beep, commits on Enter and
// cancels on Escape. Losing focus commits too, by posting the same command the main loop handles.
LRESULT CALLBACK RenameSubclass(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
    if (msg == WM_KEYDOWN && wp == 'A' && GetKeyState(VK_CONTROL) < 0) {
        SendMessageW(h, EM_SETSEL, 0, -1);
        return 0;
    }
    if (msg == WM_KEYDOWN && (wp == VK_RETURN || wp == VK_ESCAPE)) {
        EndRename(wp == VK_RETURN);
        return 0;
    }
    if (msg == WM_CHAR && (wp == L'\r' || wp == 27 || wp == 1)) return 0;
    if (msg == WM_KILLFOCUS) PostMessageW(g.hwnd, WM_COMMAND, MAKEWPARAM(IDC_RENAME, EN_KILLFOCUS), 0);
    if (msg == WM_NCDESTROY) RemoveWindowSubclass(h, RenameSubclass, 0);
    return DefSubclassProc(h, msg, wp, lp);
}

// Edits the name in place, preselecting it. Library and Inbox tabs cannot be renamed.
void BeginRename(int index) {
    if (index < 0 || index >= (int)g.playlists.size()) return;
    PlaylistKind kind = g.playlists[index].kind;
    if (kind == PlaylistKind::Library || kind == PlaylistKind::Inbox) return;
    EndRename(true);
    RECT r{};
    bool inlineListFolder = g.playlists[index].Folder() && !CanvasActive() && index != g.active;
    bool inlinePaneFolder = g.playlists[index].Folder() && !inlineListFolder &&
                            folderPane && (GetWindowLongW(folderPane, GWL_STYLE) & WS_VISIBLE);
    bool inlineFolder = inlineListFolder || inlinePaneFolder;
    if (inlineListFolder) {
        auto line = std::find_if(lines.begin(), lines.end(), [&](FolderLine l) { return l.index == index && l.item == -1; });
        if (line == lines.end()) return;
        int row = (int)(line - lines.begin());
        ListView_EnsureVisible(g.list, row, FALSE);
        if (!ListView_GetItemRect(g.list, row, &r, LVIR_BOUNDS)) return;
        r.left = S(54);
        r.right = std::min<LONG>(r.right, S(340));
        MapWindowPoints(g.list, g.hwnd, reinterpret_cast<POINT*>(&r), 2);
    } else if (inlinePaneFolder) {
        int row = (int)(std::find(folderRows.begin(), folderRows.end(), index) - folderRows.begin());
        folderScroll = std::clamp(folderScroll, row - FolderPage() + 1, row);
        GetClientRect(folderPane, &r);
        r.top = (row - folderScroll) * S(kFolderRowHeight);
        r.bottom = r.top + S(kFolderRowHeight);
        r.left = S(30);
        r.right = std::max<LONG>(r.left + S(60), r.right - S(6));
        MapWindowPoints(folderPane, g.hwnd, reinterpret_cast<POINT*>(&r), 2);
        InvalidateRect(folderPane, nullptr, FALSE);
    } else {
        if (!TabCtrl_GetItemRect(g.tabs, TabOfPlaylistIndex(index), &r)) return;
        MapWindowPoints(g.tabs, g.hwnd, reinterpret_cast<POINT*>(&r), 2);
        r.left += S(6);
        r.right -= S(index > 0 ? 24 : 6);
        r.bottom -= S(3);  // leave the tab's accent underline visible
    }
    if (inlineFolder) {
        int editH = S(20);
        int mid = (r.top + r.bottom) / 2;
        r.top = mid - editH / 2;
        r.bottom = r.top + editH;
    }
    g_renameIndex = index;
    int width = std::max<int>(1, r.right - r.left);
    DWORD style = WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | ES_AUTOHSCROLL | ES_NOHIDESEL |
                  (inlineFolder ? (WS_BORDER | ES_LEFT) : ES_CENTER);
    g.rename = CreateWindowExW(0, WC_EDITW, g.playlists[index].name.c_str(), style,
                               r.left, r.top, width, r.bottom - r.top, g.hwnd,
                               (HMENU)(INT_PTR)IDC_RENAME, g.inst, nullptr);
    SendMessageW(g.rename, EM_SETLIMITTEXT, 128, 0);
    SendMessageW(g.rename, WM_SETFONT, (WPARAM)g.font, TRUE);
    SetWindowPos(g.rename, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    SetWindowSubclass(g.rename, RenameSubclass, 0, 0);
    SetFocus(g.rename);
    SendMessageW(g.rename, EM_SETSEL, 0, -1);
    InvalidateRect(g.rename, nullptr, TRUE);
}


}  // namespace app
