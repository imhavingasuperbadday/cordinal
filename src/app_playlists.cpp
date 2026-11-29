// Playlist tabs, the playlist list view, filtering, sorting and editing.
//
// g.view is the visible rows: indices into the active playlist's items after the search filter.
// The list is owner-data, so only visible cells are formatted, on demand and cached. View
// playlists (Library/Inbox/Auto) are computed from the library; static ones own their items.
// Album grouping adds two header rows per album, so a list row is not a view position.
#include "app.h"
#include "sort.h"
#include "archive.h"
#include "column_layout.h"
#include "peaks.h"
#include "wind.h"

#include <algorithm>
#include <deque>
#include <unordered_map>

namespace app {

void ClearSelection() { ListView_SetItemState(g.list, -1, 0, LVIS_SELECTED | LVIS_FOCUSED); }

bool MatchesFilter(TrackId id, const std::vector<std::wstring>& words) {
    return MatchesTrack(g_lib, id, words);
}

PlaylistPosition RememberPosition();
void RestorePosition(const PlaylistPosition& position);

namespace {

// One formatted cell. The characters live in g_cellChars; the index stores slot + 1, and 0 is empty.
struct CellSlot {
    uint64_t key = 0;
    uint32_t begin = 0;
    uint32_t length = 0;
};

std::vector<uint32_t> g_cellIndex;
std::vector<CellSlot> g_cellSlots;
std::vector<wchar_t> g_cellChars;

uint32_t CellHash(uint64_t key) {
    key *= 0x9E3779B97F4A7C15ull;
    return (uint32_t)(key ^ (key >> 32));
}

bool FindCachedCell(uint64_t key, uint32_t& slot) {
    if (g_cellIndex.empty()) return false;
    const uint32_t mask = (uint32_t)g_cellIndex.size() - 1;
    uint32_t h = CellHash(key) & mask;
    for (size_t n = 0; n < g_cellIndex.size(); ++n) {
        const uint32_t stored = g_cellIndex[h];
        if (!stored) return false;
        if (g_cellSlots[stored - 1].key == key) {
            slot = stored - 1;
            return true;
        }
        h = (h + 1) & mask;
    }
    return false;
}

// Grows the index so the next insert stays under about 70% full. Starts at 16 slots.
void RehashCells(size_t count) {
    size_t n = 16;
    while ((n * 7) / 10 < count) n *= 2;
    if (g_cellIndex.size() == n) return;
    std::vector<uint32_t> index(n, 0);
    const uint32_t mask = (uint32_t)n - 1;
    for (uint32_t i = 0; i < (uint32_t)g_cellSlots.size(); ++i) {
        uint32_t h = CellHash(g_cellSlots[i].key) & mask;
        while (index[h]) h = (h + 1) & mask;
        index[h] = i + 1;
    }
    g_cellIndex.swap(index);
}

}  // namespace

// Drops every formatted cell. The buffers stay, so the next scroll does not allocate them again.
void ClearCellCache() {
    std::fill(g_cellIndex.begin(), g_cellIndex.end(), 0u);
    g_cellSlots.clear();
    g_cellChars.clear();
}

void ShrinkCellCache() {
    ClearCellCache();
    std::vector<uint32_t>().swap(g_cellIndex);
    std::vector<CellSlot>().swap(g_cellSlots);
    std::vector<wchar_t>().swap(g_cellChars);
}

size_t CellCacheCount() { return g_cellSlots.size(); }

size_t CellCacheBytes() { return g_cellChars.size() * sizeof(wchar_t); }

bool LookupCachedCell(uint64_t key, std::wstring& out) {
    uint32_t slot = 0;
    if (!FindCachedCell(key, slot)) return false;
    const CellSlot& found = g_cellSlots[slot];
    if (found.length) out.assign(g_cellChars.data() + found.begin, found.length);
    else out.clear();
    return true;
}

// Keeps the first string stored for a key. A repeat does not add another copy.
void RememberCachedCell(uint64_t key, std::wstring_view text) {
    uint32_t existing = 0;
    if (FindCachedCell(key, existing)) return;
    const size_t next = g_cellSlots.size() + 1;
    size_t need = 16;
    while ((need * 7) / 10 < next) need *= 2;
    if (g_cellIndex.size() < need) RehashCells(next);
    CellSlot slot;
    slot.key = key;
    slot.begin = (uint32_t)g_cellChars.size();
    slot.length = (uint32_t)text.size();
    g_cellChars.insert(g_cellChars.end(), text.begin(), text.end());
    g_cellSlots.push_back(slot);
    const uint32_t mask = (uint32_t)g_cellIndex.size() - 1;
    uint32_t h = CellHash(key) & mask;
    while (g_cellIndex[h]) h = (h + 1) & mask;
    g_cellIndex[h] = (uint32_t)g_cellSlots.size();
}

void FlushSearch() {
    if (!g.searchPending) return;
    KillTimer(g.hwnd, kSearchTimer);
    g.searchPending = false;
    RebuildView(true);
}

// ---------------------------------------------------------------------------
// ---------------------------------------------------------------------------
// View playlists (Library, Inbox, Auto): computed from the library, rebuilt lazily when the
// library's revision moves on.

StringRanks::StringRanks(std::vector<StringPool::Handle> handles) {
    SortRecords(handles.begin(), handles.end());
    handles.erase(std::unique(handles.begin(), handles.end()), handles.end());
    // One contiguous UTF-16 blob with an offset per value replaces a std::wstring (and its
    // heap block) per value; sorting compares pointers into the blob, so the order is the
    // same: empty values last, otherwise natural, case-insensitive order.
    std::wstring blob;
    std::vector<uint32_t> offsets(handles.size());
    size_t characters = 0;
    for (size_t i = 0; i < handles.size(); ++i) {
        offsets[i] = (uint32_t)characters;
        auto text = g_lib.View(handles[i]);
        characters += text.empty() ? 1 :
            (size_t)MultiByteToWideChar(CP_UTF8, 0, text.data(), (int)text.size(), nullptr, 0) + 1;
    }
    // Size the blob once and convert directly into it, avoiding a temporary string per tag and
    // the old/new allocations that overlapped whenever the blob grew.
    blob.resize(characters, L'\0');
    for (size_t i = 0; i < handles.size(); ++i) {
        auto text = g_lib.View(handles[i]);
        const size_t end = i + 1 < offsets.size() ? offsets[i + 1] : characters;
        if (!text.empty()) MultiByteToWideChar(CP_UTF8, 0, text.data(), (int)text.size(),
            blob.data() + offsets[i], (int)(end - offsets[i] - 1));
    }
    std::vector<uint32_t> order(handles.size());
    for (uint32_t i = 0; i < (uint32_t)order.size(); ++i) order[i] = i;
    const wchar_t* base = blob.c_str();
    auto length = [&](uint32_t i) {
        return ((i + 1 < offsets.size() ? offsets[i + 1] : (uint32_t)blob.size()) - offsets[i]) - 1;
    };
    SortRecords(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
        const wchar_t* sa = base + offsets[a], *sb = base + offsets[b];
        bool emptyA = length(a) == 0, emptyB = length(b) == 0;
        if (emptyA != emptyB) return emptyB;  // empty values sort last
        return StrCmpLogicalW(sa, sb) < 0;
    });
    // Handles are already sorted: scatter the ranks back to those slots instead of sorting
    // another permutation of all the handle/rank pairs.
    rank_.resize(handles.size());
    for (size_t i = 0; i < handles.size(); ++i) rank_[i].first = handles[i];
    for (uint32_t i = 0; i < (uint32_t)order.size(); ++i) rank_[order[i]].second = i;
}

uint32_t StringRanks::operator()(StringPool::Handle h) const {
    auto it = std::lower_bound(rank_.begin(), rank_.end(), h, [](const auto& entry, auto handle) {
        return entry.first < handle;
    });
    return it == rank_.end() || it->first != h ? UINT32_MAX : it->second;
}

// Album artist, year, album, disc, track, file name: the order MusicBee and foobar2000 browse in.
void SortLibraryOrder(std::vector<TrackId>& items) {
    std::vector<StringPool::Handle> strings;
    size_t sorted = 0;
    auto compact = [&] {
        if (strings.size() <= sorted) return;
        SortRecords(strings.begin() + (ptrdiff_t)sorted, strings.end());
        strings.erase(std::unique(strings.begin() + (ptrdiff_t)sorted, strings.end()), strings.end());
        std::inplace_merge(strings.begin(), strings.begin() + (ptrdiff_t)sorted, strings.end());
        strings.erase(std::unique(strings.begin(), strings.end()), strings.end());
        sorted = strings.size();
    };
    for (TrackId id : items) {
        const Track& t = g_lib[id];
        for (auto h : {t.albumArtist ? t.albumArtist : t.artist, t.date, t.album}) strings.push_back(h);
        if (strings.size() - sorted >= 8192) compact();
    }
    compact();
    StringRanks rank(std::move(strings));
    struct Key {
        uint32_t artist, date, album, discTrack;
        TrackId id;
    };
    std::vector<Key> keys;
    keys.reserve(items.size());
    for (TrackId id : items) {
        const Track& t = g_lib[id];
        keys.push_back({rank(t.albumArtist ? t.albumArtist : t.artist), rank(t.date), rank(t.album),
                        ((uint32_t)t.disc << 16) | t.trackNo, id});
    }
    SortRecords(keys.begin(), keys.end(), [](const Key& a, const Key& b) {
        return std::tie(a.artist, a.date, a.album, a.discTrack, a.id) <
               std::tie(b.artist, b.date, b.album, b.discTrack, b.id);
    });
    // File names only break ties when artist, date, album, disc and track number are all equal.
    for (size_t i = 0; i < keys.size();) {
        size_t j = i + 1;
        while (j < keys.size() &&
               std::tie(keys[j].artist, keys[j].date, keys[j].album, keys[j].discTrack) ==
                   std::tie(keys[i].artist, keys[i].date, keys[i].album, keys[i].discTrack))
            ++j;
        if (j - i > 1) {
            SortRecords(keys.begin() + (ptrdiff_t)i, keys.begin() + (ptrdiff_t)j, [](const Key& a, const Key& b) {
                std::wstring fa = g_lib.Str(g_lib[a.id].file), fb = g_lib.Str(g_lib[b.id].file);
                if (fa.empty() != fb.empty()) return fb.empty();
                int c = StrCmpLogicalW(fa.c_str(), fb.c_str());
                return c != 0 ? c < 0 : a.id < b.id;
            });
        }
        i = j;
    }
    for (size_t i = 0; i < items.size(); ++i) items[i] = keys[i].id;
}

// Sorts playlist items by a visible column. The key of a row is the column's formatted text
// (numeric columns are compared as numbers instead), so equal keys keep their previous order.
// `mapping`, when given, maps each old position to its new one so stored positions can be remapped.
void SortItems(std::vector<TrackId>& items, int column, bool ascending, std::vector<uint32_t>* mapping) {
    struct Entry {
        uint32_t offset, order;
        TrackId id;
    };
    const bool numeric = column == 1 || column == 6 || column == 13;
    std::vector<wchar_t> chars;
    if (!numeric) chars.reserve(items.size() * 16);
    std::vector<Entry> keyed;
    keyed.reserve(items.size());
    for (size_t i = 0; i < items.size(); ++i) {
        TrackId id = items[i];
        uint32_t off = (uint32_t)chars.size();
        if (!numeric) {
            std::wstring s = FormatTitle(ColumnAt(column).sort, Lookup(id, false));
            chars.insert(chars.end(), s.c_str(), s.c_str() + s.size() + 1);
        }
        keyed.push_back({off, (uint32_t)i, id});
    }
    SortRecords(keyed.begin(), keyed.end(), [&](const Entry& a, const Entry& b) {
        int c;
        if (numeric) {
            const Track& at = g_lib[a.id];
            const Track& bt = g_lib[b.id];
            uint32_t av = column == 1 ? at.trackNo ? ((uint32_t)at.disc << 16) | at.trackNo : 0 : column == 6 ? at.durationMs : at.disc;
            uint32_t bv = column == 1 ? bt.trackNo ? ((uint32_t)bt.disc << 16) | bt.trackNo : 0 : column == 6 ? bt.durationMs : bt.disc;
            if (!av != !bv) return av != 0;
            c = av < bv ? -1 : av > bv ? 1 : 0;
        } else c = StrCmpLogicalW(chars.data() + a.offset, chars.data() + b.offset);
        if (c != 0) return ascending ? c < 0 : c > 0;
        return a.order < b.order;
    });
    if (mapping) mapping->resize(items.size());
    for (size_t i = 0; i < items.size(); ++i) {
        items[i] = keyed[i].id;
        if (mapping) (*mapping)[keyed[i].order] = (uint32_t)i;
    }
}

// Fills a view playlist's items from the library, at most once per library revision (tracked by
// builtRevision). Static playlists keep their own items and are skipped; an auto-playlist is
// evaluated here.
void RebuildViewItems(Playlist& pl) {
    if (!pl.IsView() || pl.builtRevision == g_lib.Revision()) return;
    pl.builtRevision = g_lib.Revision();
    // Keep a manually arranged view in that order as its membership changes. New matches go
    // at the end in the view's normal order; its rules and limits still determine membership.
    bool manual = pl.sortColumn == -2;
    std::vector<TrackId> previous;
    if (manual) previous = std::move(pl.items);
    pl.items.clear();
    for (TrackId id = 0; id < (TrackId)g_lib.Count(); ++id) {
        const Track& t = g_lib[id];
        bool in = pl.kind == PlaylistKind::Library ? t.InLibrary()
                  : pl.kind == PlaylistKind::Inbox ? (t.flags & (Track::kInbox | Track::kMissing)) == Track::kInbox
                                                   : false;
        if (in) pl.items.push_back(id);
    }
    bool ordered = false;
    if (pl.kind == PlaylistKind::Auto) {
        // Random picks stay put for the session (a fresh shuffle per start), per playlist.
        static const uint32_t session = GetTickCount();
        AutoPlaylist a;
        if (ParseAutoPlaylist(pl.rules, a)) EvaluateAutoPlaylist(a, pl.items, session ^ (uint32_t)std::hash<std::wstring>()(pl.name));
        ordered = a.ordered;
    }
    if (manual) {
        std::unordered_set<TrackId> remaining(pl.items.begin(), pl.items.end());
        std::vector<TrackId> userOrder, added;
        userOrder.reserve(pl.items.size());
        for (TrackId id : previous)
            if (remaining.erase(id)) userOrder.push_back(id);
        for (TrackId id : pl.items)
            if (remaining.count(id)) added.push_back(id);
        if (!ordered) SortLibraryOrder(added);
        userOrder.insert(userOrder.end(), added.begin(), added.end());
        pl.items = std::move(userOrder);
    } else if (pl.sortColumn > 0) {
        SortItems(pl.items, pl.sortColumn, pl.sortAscending);
    } else if (!ordered) {
        SortLibraryOrder(pl.items);
    }
    if (pl.kind == PlaylistKind::Library) FilterLibrary(pl.items);
    pl.items.shrink_to_fit();
}

// Exactly one Library playlist, always the first tab; at most one Inbox and Now Playing.
void EnsureSpecialPlaylists() {
    auto& pls = g.playlists;
    for (PlaylistKind kind : {PlaylistKind::Library, PlaylistKind::Inbox, PlaylistKind::NowPlaying}) {
        bool seen = false;
        for (size_t i = 0; i < pls.size();)
            if (pls[i].kind == kind && seen) pls.erase(pls.begin() + i);
            else seen |= pls[i++].kind == kind;
    }
    auto lib = std::find_if(pls.begin(), pls.end(), [](const Playlist& p) { return p.kind == PlaylistKind::Library; });
    Playlist library = lib != pls.end() ? std::move(*lib) : Playlist{L"Library", {}, PlaylistKind::Library};
    if (lib != pls.end()) pls.erase(lib);
    pls.insert(pls.begin(), std::move(library));
}

int FindPlaylist(PlaylistKind kind) {
    for (int i = 0; i < (int)g.playlists.size(); ++i)
        if (g.playlists[i].kind == kind) return i;
    return -1;
}

// The playing track, when Now Playing lists only its album: Now Playing is open and holds what
// plays, the track has an album tag shared with another track, no search is typed and Preferences
// leaves it on. Otherwise kNone, and the whole list shows.
TrackId NowPlayingAlbumTrack() {
    if (!g.npAlbumOnly || ApolloMode() || g.playing == kNone || g.playing >= g_lib.Count() || g.playlists.empty())
        return kNone;
    if (Active().kind != PlaylistKind::NowPlaying || g.active != g.playingPl || !g.filter.empty()) return kNone;
    return AlbumHasCompany(g.playing, Active().items) ? g.playing : kNone;
}

// Playback moved to another album, stopped, or started: Now Playing's list follows.
void FollowNowPlayingAlbum() {
    TrackId want = NowPlayingAlbumTrack(), shown = g.npAlbumTrack;
    bool same = want == shown ||
        (want != kNone && shown != kNone && shown < g_lib.Count() && SameAlbum(g_lib[want], g_lib[shown]));
    if (!same) RebuildView(true);
    else g.npAlbumTrack = want;
}

// Now Playing is about to list the playing album: a list playback started from (Top rated, say) holds
// only some of its tracks, so the rest of the album joins it, right behind the playing track so it plays
// next. Done once per album (npCompleted), or a track removed from the album would come straight back.
// The stored and `live` positions are item indices, so they follow the insertion.
static void CompleteNowPlayingAlbum(PlaylistPosition* live) {
    TrackId playing = NowPlayingAlbumTrack();
    if (playing == kNone) return;
    if (g.npCompleted != kNone && g.npCompleted < g_lib.Count() && SameAlbum(g_lib[g.npCompleted], g_lib[playing])) return;
    g.npCompleted = playing;
    Playlist& pl = Active();
    std::vector<uint32_t> mapping;
    if (CompleteAlbumInList(pl.items, playing, PlayingIndex(g.playingToken, g.active), mapping) == 0) return;
    RemapOccurrences(g.active, mapping);
    auto remap = [&](uint32_t& i) { i = i < mapping.size() ? mapping[i] : i; };
    for (PlaylistPosition* position : {&pl.position, live})
        if (position) {
            for (uint32_t& i : position->selected) remap(i);
            remap(position->focus);
            remap(position->top);
        }
    g.dirty = true;
    RefreshNext();
}

// Rebuilds the visible rows for the active playlist and hands them to the list. Redraw is
// suppressed so the view doesn't flash; when preserveSelection is set, the selection, focus and
// scroll are remembered and restored around the rebuild.
void RebuildView(bool preserveSelection) {
    PlaylistPosition position;
    if (preserveSelection) position = RememberPosition();
    SendMessageW(g.list, WM_SETREDRAW, FALSE, 0);
    ClearSelection();
    ClearCellCache();
    g.view.clear();
    RebuildViewItems(Active());
    CompleteNowPlayingAlbum(preserveSelection ? &position : nullptr);
    g.viewRevision = g_lib.Revision();
    g.viewBuilt = GetTickCount64();
    auto& items = Active().items;
    auto words = FilterWords(g.filter);
    TrackMatcher matcher(g_lib, words);
    // Dense ids need one byte each, rather than a hash node and buckets per song. For a
    // small playlist in a huge library, direct matching avoids allocating for unseen tracks.
    std::vector<uint8_t> matches;
    if (!words.empty() && items.size() >= g_lib.Count() / 8) matches.resize(g_lib.Count());
    if (words.empty()) g.view.reserve(items.size());
    g.npAlbumTrack = NowPlayingAlbumTrack();
    const Track* album = g.npAlbumTrack != kNone ? &g_lib[g.npAlbumTrack] : nullptr;
    for (uint32_t i = 0; i < (uint32_t)items.size(); ++i) {
        bool match = !album || (items[i] < g_lib.Count() && SameAlbum(g_lib[items[i]], *album));
        if (!match) continue;
        if (!words.empty()) {
            TrackId id = items[i];
            if (id >= g_lib.Count()) match = false;
            else if (matches.empty()) match = matcher.Matches(id);
            else {
                uint8_t& cached = matches[id];
                if (!cached) cached = matcher.Matches(id) ? 2 : 1;
                match = cached == 2;
            }
        }
        if (match) g.view.push_back(i);
    }
    BuildRows();
    RefreshTabs();
    ListView_SetItemCountEx(g.list, RowCount(), LVSICF_NOSCROLL);
    SendMessageW(g.list, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(g.list, nullptr, FALSE);
    if (CanvasActive()) LibViewRebuild();
    if (preserveSelection) RestorePosition(position);
    if (g.playing == kNone && g.npSub) UpdateNowPlaying();  // the hint depends on what's shown
    g.statsDirty = true;
    OnlineSearchViewUpdated();
}

// Selected indices into the active playlist's items (not list rows).
std::vector<int> SelectedIndices() {
    std::vector<int> result;
    // The menu bar is built before the window and its list view exist. A message to a missing list
    // answers 0 rather than -1, which reads as row 0 for ever, so stop before asking it anything.
    if (!g.list) return result;
    for (int row = -1; (row = ListView_GetNextItem(g.list, row, LVNI_SELECTED)) >= 0;)
        if (int pos = ViewPosOfRow(row); pos >= 0) result.push_back((int)g.view[pos]);
    return result;
}

// The selected tracks; the canvas library view has its own selection model.
std::vector<TrackId> SelectedTracks() {
    if (CanvasActive()) return LibViewSelection();
    std::vector<TrackId> r;
    for (int i : SelectedIndices()) r.push_back(Active().items[i]);
    return r;
}

int IndexIn(int pl, TrackId id) {
    if (pl < 0 || pl >= (int)g.playlists.size() || id == kNone) return -1;
    auto& items = g.playlists[pl].items;
    auto it = std::find(items.begin(), items.end(), id);
    return it == items.end() ? -1 : (int)(it - items.begin());
}

void SetSortArrow(int type, bool ascending) {
    int column = SubitemOf(type);
    for (int i = 0; i < Header_GetItemCount(g.header); ++i) {
        HDITEMW item{};
        item.mask = HDI_FORMAT;
        Header_GetItem(g.header, i, &item);
        item.fmt &= ~(HDF_SORTUP | HDF_SORTDOWN);
        if (i == column) item.fmt |= ascending ? HDF_SORTUP : HDF_SORTDOWN;
        Header_SetItem(g.header, i, &item);
    }
}

// Puts `items` back in the order of `wanted`: what was in the list before its first column sort. Tracks
// added since come after, in their current order; tracks removed since are skipped. `mapping` is old
// slot -> new slot, as SortItems makes it.
static void RestoreOrder(std::vector<TrackId>& items, const std::vector<TrackId>& wanted, std::vector<uint32_t>& mapping) {
    // Each track's slots in order, as (track, slot) pairs sorted by both; a used slot is crossed out.
    // Sorted pairs rather than a hash map of queues: the same work in a fraction of the code.
    std::vector<std::pair<TrackId, uint32_t>> slots(items.size());
    for (uint32_t i = 0; i < items.size(); ++i) slots[i] = {items[i], i};
    SortRecords(slots.begin(), slots.end());
    mapping.assign(items.size(), UINT32_MAX);
    std::vector<TrackId> out;
    out.reserve(items.size());
    for (TrackId id : wanted) {
        auto it = std::lower_bound(slots.begin(), slots.end(), std::pair<TrackId, uint32_t>{id, 0});
        while (it != slots.end() && it->first == id && it->second == UINT32_MAX) ++it;
        if (it == slots.end() || it->first != id) continue;
        mapping[it->second] = (uint32_t)out.size();
        it->second = UINT32_MAX;
        out.push_back(id);
    }
    for (uint32_t i = 0; i < items.size(); ++i)
        if (mapping[i] == UINT32_MAX) {
            mapping[i] = (uint32_t)out.size();
            out.push_back(items[i]);
        }
    items.swap(out);
}

void SortByColumn(int subitem) {
    int column = ColumnType(subitem);
    // The playing indicator and # are not sort keys. A track number only means something inside
    // its album, so sorting a whole list by it scatters the albums and hides their headers.
    if (!ui::SortsBy(column)) return;
    // Capture the live position before the sort. Views restored their last saved position below,
    // so a search box the user had cleared came back with the query saved earlier.
    CapturePlaylistPosition();
    Playlist& pl = Active();
    // A third click on the same header goes back to the original order: the library's own for a view,
    // the order before the first sort for a playlist (when that is still known).
    const ui::SortState next = ui::NextSort({g.sortColumn, g.sortAscending}, column, pl.IsView() || !pl.presort.empty());
    const bool clear = next.column < 0;
    g.sortAscending = next.ascending;
    column = next.column;
    g.sortColumn = column;
    pl.sortColumn = column;
    pl.sortAscending = g.sortAscending;
    if (pl.IsView()) {
        // A view keeps its sort and re-applies it whenever it is rebuilt.
        pl.builtRevision = 0;
    } else {
        std::vector<uint32_t> mapping;
        std::vector<TrackId> before = pl.items;
        if (clear) {
            RestoreOrder(pl.items, pl.presort, mapping);
            pl.presort.clear();
            pl.presort.shrink_to_fit();
        } else {
            if (pl.presort.empty()) pl.presort = before;
            SortItems(pl.items, column, g.sortAscending, &mapping);
        }
        RecordPlaylistEdit(pl, std::move(before), L"sort");
        RemapOccurrences(g.active, mapping);
        auto remap = [&](uint32_t& i) { i = i < mapping.size() ? mapping[i] : UINT32_MAX; };
        for (auto& i : pl.position.selected) remap(i);
        remap(pl.position.focus);
        remap(pl.position.top);
    }
    g.dirty = true;
    SetSortArrow(column, g.sortAscending);
    RestorePlaylistPosition();
    RefreshNext();
}

// ---------------------------------------------------------------------------
// Playlists

// Removes the selection from the active list. keepSelected is "Keep only selected tracks", so the
// unselected rows go instead. On the Library tab removing means excluding from the library rather
// than editing a list.
void RemoveTracks(bool keepSelected) {
    if (Active().kind == PlaylistKind::Library && !keepSelected) {
        ExcludeFromLibrary(SelectedTracks());
        return;
    }
    auto selected = SelectedIndices();
    if (selected.empty()) return;
    if (!Active().Editable()) return;
    auto& items = Active().items;
    std::vector<TrackId> before = items;
    std::vector<char> sel(items.size(), 0);
    for (int i : selected) sel[i] = 1;
    std::vector<TrackId> kept;
    kept.reserve(keepSelected ? selected.size() : items.size() - selected.size());
    std::vector<uint32_t> mapping(items.size(), UINT32_MAX);
    for (size_t i = 0; i < items.size(); ++i)
        if ((sel[i] != 0) == keepSelected) { mapping[i] = (uint32_t)kept.size(); kept.push_back(items[i]); }
    RemapOccurrences(g.active, mapping);
    items.swap(kept);
    RecordPlaylistEdit(Active(), std::move(before), keepSelected ? L"keep only selected" : L"remove");
    g.compactPending = true;
    int focus = ViewPosNear(ListView_GetNextItem(g.list, -1, LVNI_FOCUSED));
    ClearSelection();
    RebuildView();
    if (!keepSelected && !g.view.empty()) {
        int row = RowOfViewPos(std::clamp(focus, 0, (int)g.view.size() - 1));
        ListView_SetItemState(g.list, row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    }
    RefreshNext();
    g.dirty = true;
}

void RemoveDuplicates() {
    if (!Active().Editable()) return;
    auto& items = Active().items;
    std::vector<TrackId> previous = items;
    std::unordered_set<TrackId> seen;  // the library already maps equal paths to one id
    size_t before = items.size();
    std::vector<uint32_t> mapping(before, UINT32_MAX);
    size_t write = 0;
    for (size_t i = 0; i < before; ++i)
        if (seen.insert(items[i]).second) { mapping[i] = (uint32_t)write; items[write++] = items[i]; }
    items.resize(write);
    RemapOccurrences(g.active, mapping);
    RecordPlaylistEdit(Active(), std::move(previous), L"remove duplicates");
    g.compactPending = true;
    ClearSelection();
    RebuildView();
    RefreshNext();
    g.dirty = true;
    ShowMessage(L"Removed " + std::to_wstring(before - items.size()) + L" duplicate(s).");
}

// Drops items whose file no longer exists. Only "file not found"/"path not found" counts: a
// permission or share error must not lose tracks that are still on disk.
void RemoveDeadItems() {
    if (!Active().Editable()) return;
    auto& items = Active().items;
    std::vector<TrackId> previous = items;
    size_t before = items.size();
    std::vector<uint32_t> mapping(before, UINT32_MAX);
    // Per library track: 0 not looked at yet, 1 there, 2 gone. Each file is checked once.
    std::vector<uint8_t> state(g_lib.Count(), 0);
    size_t write = 0;
    for (size_t i = 0; i < before; ++i) {
        TrackId id = items[i];
        if (id >= state.size()) continue;  // not a library track: nothing to keep it by
        if (!state[id]) {
            state[id] = 1;
            if (GetFileAttributesW(ContainerOf(AudioFileOf(g_lib.Path(id))).c_str()) == INVALID_FILE_ATTRIBUTES) {
                DWORD error = GetLastError();
                if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) state[id] = 2;
            }
        }
        if (state[id] == 1) { mapping[i] = (uint32_t)write; items[write++] = id; }
    }
    items.resize(write);
    RemapOccurrences(g.active, mapping);
    RecordPlaylistEdit(Active(), std::move(previous), L"remove dead items");
    g.compactPending = true;
    ClearSelection();
    RebuildView();
    RefreshNext();
    g.dirty = true;
    ShowMessage(L"Removed " + std::to_wstring(before - items.size()) + L" dead item(s).");
}

bool CanStepPlaylistEdit(bool redo, std::wstring* description) {
    const auto& stack = redo ? Active().history.redo : Active().history.undo;
    if (!Active().Editable() || stack.empty()) return false;
    if (description) *description = (redo ? L"Redo " : L"Undo ") + stack.back().what;
    return true;
}

// Puts the active playlist back as it was before (or after) its last change. Playback keeps its
// place: the playing occurrence follows its track to wherever it is in the restored list.
void StepPlaylistEdit(bool redo) {
    std::wstring description;
    if (!CanStepPlaylistEdit(redo, &description)) return;
    std::vector<uint32_t> mapping;
    if (!(redo ? ::RedoPlaylistEdit(Active(), mapping) : ::UndoPlaylistEdit(Active(), mapping))) return;
    RemapOccurrences(g.active, mapping);
    g.compactPending = true;
    ClearSelection();
    RebuildView();
    RefreshNext();
    g.dirty = true;
    ShowMessage(description + L".");
}

// Takes tracks out of the library without touching the files. They stay out on later scans.
void ExcludeFromLibrary(const std::vector<TrackId>& ids) {
    if (ids.empty()) return;
    std::wstring q = L"Remove " + std::to_wstring(ids.size()) + (ids.size() == 1 ? L" track" : L" tracks") +
                     L" from the library?\n\nThe files stay on disk and won't be added back by folder scans.";
    if (MessageBoxW(g.hwnd, q.c_str(), kAppName, MB_YESNO | MB_ICONQUESTION) != IDYES) return;
    ExcludeTracks(ids);
    g.dirty = true;
    ClearSelection();
    RebuildView();
}

// The search box is the list of gaps: the tracks stay in the Library tab, ready to select and fill in
// with Edit tags (or Edit album tags), and the list shrinks as they are filled.
void ShowMissingInformation(size_t field) {
    if (field >= std::size(kMissingFields)) return;
    int library = -1;
    for (int i = 0; i < (int)g.playlists.size() && library < 0; ++i)
        if (g.playlists[i].kind == PlaylistKind::Library) library = i;
    if (library < 0) return;
    if (g.active != library || RadioActive()) ActivatePlaylist(library);
    SetWindowTextW(g.search, kMissingFields[field].term);
    FlushSearch();
    SetFocus(CanvasActive() ? g.libView : g.list);
    std::wstring what = field ? FromUtf8(kMissingFields[field].label) : L"some basic information";
    if (field) for (wchar_t& c : what) c = (wchar_t)towlower(c);
    const size_t n = g.view.size();
    ShowMessage(!n ? L"No library track is missing " + what + L"."
                   : std::to_wstring(n) + (n == 1 ? L" track is missing " : L" tracks are missing ") + what +
                         L". Select them and press Alt+Enter to fill it in; clear the search to see everything.");
}

void ShowListContextMenu(POINT pt) {
    if (pt.x == -1 && pt.y == -1) {
        int row = ListView_GetNextItem(g.list, -1, LVNI_FOCUSED);
        RECT r{};
        if (row >= 0 && ListView_GetItemRect(g.list, row, &r, LVIR_LABEL)) pt = {r.left, r.bottom};
        else pt = {0, 0};
        ClientToScreen(g.list, &pt);
    }
    if (pt.x == -1 && pt.y == -1 && CanvasActive()) GetCursorPos(&pt);
    HMENU m = BuildListContextMenu();
    TrackPopupMenu(m, TPM_RIGHTBUTTON, pt.x, pt.y, 0, g.hwnd, nullptr);
    DestroyMenu(m);
}

// Always play after (Preferences > Playback) pairs two tracks: with two selected, the second always
// plays after the first; with one, it always plays after the track playing now.
FollowUpPair FollowUpPairFor(const std::vector<TrackId>& selected) {
    if (!g.followUps) return {};
    if (selected.size() == 2 && selected[0] != selected[1]) return {selected[0], selected[1]};
    if (selected.size() == 1 && g.playing != kNone && g.playing != selected[0] && !RadioPlaying())
        return {g.playing, selected[0]};
    return {};
}

namespace {

// A title for a menu label (`menu`: & doubled so it isn't read as an access key) or a message:
// quoted and kept short.
std::wstring MenuTitle(TrackId id, bool menu = true) {
    if (!g_lib.Contains(id)) return {};
    const Track& t = g_lib[id];
    std::wstring s = t.title ? g_lib.Str(t.title) : StemOf(g_lib.Str(t.file));
    if (s.size() > 40) s = s.substr(0, 39) + L"\x2026";
    if (menu)
        for (size_t i = s.find(L'&'); i != std::wstring::npos; i = s.find(L'&', i + 2)) s.insert(i, 1, L'&');
    return L"\x201C" + s + L"\x201D";
}

}  // namespace

// The row menu's Always play after items: pair the selection, and undo the one selected track's
// pairing. Nothing shows while the preference is off.
void AppendFollowUpItems(HMENU m, const std::vector<TrackId>& selected) {
    const FollowUpPair pair = FollowUpPairFor(selected);
    if (pair.from != kNone) {
        const bool on = g_lib.FollowUp(pair.from) == pair.to;
        std::wstring label = selected.size() == 2 ? L"Al&ways play the second after the first"
                                                  : L"Al&ways play after " + MenuTitle(pair.from);
        AppendMenuW(m, MF_STRING | (on ? MF_CHECKED : 0), IDM_FOLLOW_UP, label.c_str());
    }
    if (g.followUps && selected.size() == 1) {
        const TrackId after = g_lib.FollowUp(selected[0]);
        if (g_lib.Contains(after) && !(pair.from == selected[0] && pair.to == after))
            AppendMenuW(m, MF_STRING, IDM_FOLLOW_UP_CLEAR,
                        (L"Do&n't always play " + MenuTitle(after) + L" after this").c_str());
    }
}

// IDM_FOLLOW_UP pairs the selection (or unpairs it when it already is); IDM_FOLLOW_UP_CLEAR drops the
// one selected track's follow-up. The library saves the pairing beside ratings and play counts.
void ApplyFollowUp(bool clear) {
    const std::vector<TrackId> selected = SelectedTracks();
    FollowUpPair pair = FollowUpPairFor(selected);
    if (clear) pair = selected.size() == 1 ? FollowUpPair{selected[0], g_lib.FollowUp(selected[0])} : FollowUpPair{};
    if (pair.from == kNone || !g_lib.Contains(pair.to)) return;
    const bool on = clear || g_lib.FollowUp(pair.from) == pair.to;
    g_lib.SetFollowUp(pair.from, on ? kNone : pair.to);
    g.dirty = true;
    RefreshNext();
    ShowMessage(MenuTitle(pair.to, false) + (on ? L" no longer always plays after " : L" will always play after ") +
                MenuTitle(pair.from, false) + L".");
}

// A row's right-click menu for the selection. Every item has its own access key, so one letter runs
// it (the self-test checks), and the same command keeps the same name it has in the menu bar.
HMENU BuildListContextMenu() {
    const std::vector<TrackId> selected = SelectedTracks();
    const UINT en = !selected.empty() ? MF_ENABLED : MF_GRAYED;
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING | en, IDM_PLAY_SEL, L"&Play");
    SetMenuDefaultItem(m, IDM_PLAY_SEL, FALSE);
    AppendMenuW(m, MF_STRING | en, IDM_QUEUE_NEXT, L"Play ne&xt\tCtrl+Enter");
    AppendMenuW(m, MF_STRING | en, IDM_QUEUE_ADD, L"Add to &queue\tCtrl+Q");
    AppendFollowUpItems(m, selected);
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    PlaylistKind kind = Active().kind;
    bool addedListOps = false;
    if (kind == PlaylistKind::Inbox) {
        AppendMenuW(m, MF_STRING | en, IDM_INBOX_ACCEPT, L"Add to &library");
        AppendMenuW(m, MF_STRING | en, IDM_EXCLUDE, L"&Remove from library...");
        addedListOps = true;
    } else if (kind == PlaylistKind::Library) {
        AppendMenuW(m, MF_STRING | en, IDM_EXCLUDE, L"&Remove from library...\tDel");
        addedListOps = true;
    } else if (Active().Editable()) {
        AppendMenuW(m, MF_STRING | en, IDM_REMOVE, L"&Remove\tDel");
        AppendMenuW(m, MF_STRING | en, IDM_CROP, L"&Keep only selected tracks");
        addedListOps = true;
    }
    if (addedListOps) AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    const bool allFavorites = !selected.empty() &&
        std::all_of(selected.begin(), selected.end(), [](TrackId id) { return g_lib.Favorite(id); });
    AppendMenuW(m, MF_STRING | en | (allFavorites ? MF_CHECKED : 0), IDM_FAVORITE, L"&Favorite\tCtrl+D");
    AppendMenuW(m, MF_POPUP | en, (UINT_PTR)RatingMenu(), L"Rat&ing");
    // ReplayGain for the selection, named as in Playback > ReplayGain.
    HMENU gain = CreatePopupMenu();
    const UINT rg = g.rgRunning && !g.rgAuto ? MF_GRAYED : 0;
    AppendMenuW(gain, MF_STRING | rg, IDM_RG_SCAN_SEL, L"&Scan selection");
    AppendMenuW(gain, MF_STRING | rg, IDM_RG_CLEAR, L"&Clear ReplayGain");
    AppendMenuW(gain, MF_STRING | rg, IDM_RG_WRITE_TAGS, L"&Write ReplayGain tags");
    AppendMenuW(m, MF_POPUP | en, (UINT_PTR)gain, L"Replay&Gain");
    AppendMenuW(m, MF_STRING | en, IDM_SHOW_IN_EXPLORER, L"S&how in Explorer");
    AppendMenuW(m, MF_STRING | (en == MF_ENABLED && !OrganizeBusy() ? MF_ENABLED : MF_GRAYED), IDM_ORGANIZE, L"&Organize files...");
    AppendMenuW(m, MF_STRING | (en == MF_ENABLED && !ConvertBusy() ? MF_ENABLED : MF_GRAYED), IDM_CONVERT, L"Con&vert...");
    AppendMenuW(m, MF_STRING | (en == MF_ENABLED && !CopyBusy() ? MF_ENABLED : MF_GRAYED), IDM_COPY_TO, L"Cop&y to folder or device...");
    AppendMenuW(m, MF_STRING | en, IDM_PROPERTIES, L"Edit &tags...\tAlt+Enter");
    AppendMenuW(m, MF_STRING | en, IDM_EDIT_ALBUM_TAGS, L"Edit al&bum tags...");
    AppendMenuW(m, MF_STRING | en, IDM_MAKE_ALBUM, L"&Make album...");
    AppendMenuW(m, MF_STRING | en, IDM_TAG_ALBUM_MB, L"Tag album from MusicBrain&z...");
    // The cover as a submenu: a file or the clipboard's picture becomes the album's cover at once;
    // only an online search needs the picker window. Dropping an image on a row does the same.
    HMENU cover = CreatePopupMenu();
    AppendMenuW(cover, MF_STRING, IDM_COVER_FILE, L"Choose &image file...");
    AppendMenuW(cover, MF_STRING | (ClipboardMayHoldCover() ? MF_ENABLED : MF_GRAYED), IDM_COVER_PASTE,
                L"&Paste image from clipboard");
    AppendMenuW(cover, MF_STRING, IDM_FIND_COVER, L"&Search online...");
    if (en == MF_ENABLED && HasCustomCover(selected)) {
        AppendMenuW(cover, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(cover, MF_STRING, IDM_RESTORE_COVER, L"Restore origi&nal cover");
    }
    AppendMenuW(m, MF_POPUP | en, (UINT_PTR)cover, L"&Cover");
    AppendMenuW(m, MF_STRING | en, IDM_ARTIST_INFO, L"Arti&st info...");
    AppendHelperTools(m, en == MF_ENABLED);
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendEditionMenu(m);
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, IDM_ADD_FILES, L"&Add files...");
    AppendMenuW(m, MF_STRING, IDM_ADD_FOLDER, L"Import fol&der once...");
    ApplyShortcutLabels(m);
    return m;
}

void ShowTabContextMenu(POINT pt) {
    TCHITTESTINFO hit{};
    hit.pt = pt;
    ScreenToClient(g.tabs, &hit.pt);
    int index = PlaylistOfTab(TabCtrl_HitTest(g.tabs, &hit));
    if (index >= 0 && index != g.active) ActivatePlaylist(index);
    HMENU m = BuildTabContextMenu(index);
    TrackPopupMenu(m, TPM_RIGHTBUTTON, pt.x, pt.y, 0, g.hwnd, nullptr);
    DestroyMenu(m);
}

// A playlist tab's right-click menu, for g.playlists[index] (-1: the strip past the last tab).
HMENU BuildTabContextMenu(int index) {
    HMENU m = CreatePopupMenu();
    UINT en = index >= 0 && g.playlists[index].kind != PlaylistKind::Library &&
              g.playlists[index].kind != PlaylistKind::Inbox ? MF_ENABLED : MF_GRAYED;
    AppendMenuW(m, MF_STRING, IDM_NEW_PL, L"&New playlist");
    AppendMenuW(m, MF_STRING, IDM_NEW_AUTO, L"New &auto-playlist...");
    if (index >= 0 && g.playlists[index].kind == PlaylistKind::Auto) AppendMenuW(m, MF_STRING, IDM_EDIT_AUTO, L"&Edit rules...");
    AppendMenuW(m, MF_STRING | en, IDM_RENAME_PL, L"&Rename");
    AppendMenuW(m, MF_STRING | en, IDM_REMOVE_PL, L"&Close\tCtrl+W");
    AppendMenuW(m, MF_STRING, IDM_DUPLICATE_PL, L"&Duplicate\tCtrl+Shift+D");
    AppendMenuW(m, MF_STRING | (g.closedPlaylists.empty() ? MF_GRAYED : MF_ENABLED), IDM_REOPEN_PL, L"Re&open closed\tCtrl+Shift+T");
    AppendMenuW(m, MF_STRING | (index > 1 ? MF_ENABLED : MF_GRAYED), IDM_MOVE_PL_LEFT, L"Move &left");
    AppendMenuW(m, MF_STRING | (index > 0 && index + 1 < (int)g.playlists.size() ? MF_ENABLED : MF_GRAYED), IDM_MOVE_PL_RIGHT, L"Move ri&ght");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, IDM_EXPORT_M3U, L"&Save as...");
    AppendMenuW(m, MF_STRING | (index >= 0 && !CopyBusy() ? MF_ENABLED : MF_GRAYED), IDM_COPY_PL, L"Cop&y to folder or device...");
    ApplyShortcutLabels(m);
    return m;
}

namespace {

// Fills `out` with a track row's cell text: the playing / queue / problem mark in column 0, otherwise
// the column's format, left out where the album header already says it. Formatted on demand and
// cached; `out` keeps its buffer, so painting a list allocates nothing for a cached cell.
void CellText(int row, int col, std::wstring& out) {
    out.clear();
    int pos = ViewPosOfRow(row);
    if (pos < 0 || ColumnType(col) < 0) return;
    TrackId id = Active().items[g.view[pos]];
    if (col == 0 && ApolloMode()) {
        out = std::to_wstring(g.view[pos] + 1) + L".";  // Apollo numbers its playlist rows
    } else if (col == 0) {
        int heard = PlayingIndex(g.playingToken, g.playingPl);
        if (id == g.playing && g.active == g.playingPl &&
            (!Active().Editable() || (int)g.view[pos] == (heard >= 0 ? heard : IndexIn(g.playingPl, g.playing))))
            out = g.engine.Paused() ? L"❙❙" : ThemeInfo(g.themeMode).playingMark;
        else if (int q = QueuePosition(id)) out = L"[" + std::to_wstring(q) + L"]";
        else if (g_lib[id].Failed() || (g_lib[id].flags & Track::kTagFailed)) out = L"⚠";
    } else if (!GroupHidesCell(pos, ColumnType(col), id)) {
        // Away from the normal rate, Duration and BPM say what is heard (library.h HeardCell). They
        // skip the cache, which would hold them past the next rate change.
        if (HeardCell(ColumnType(col), g_lib[id], g.speed * g.tempo, out)) return;
        static uint32_t revision = 0;
        if (revision != g_lib.Revision()) { ClearCellCache(); revision = g_lib.Revision(); }
        uint64_t key = (uint64_t)id * kMaxColumnTypes + ColumnType(col);
        if (!LookupCachedCell(key, out)) {
            out = FormatTitle(ColumnAt(ColumnType(col)).display, Lookup(id, false));
            if (out.size() > 4096) out.resize(4096);
            size_t bytes = out.size() * sizeof(wchar_t);
            if (CellCacheCount() >= ViewMemoryBudget(2048) ||
                CellCacheBytes() + bytes > ViewMemoryBudget(2u << 20)) ClearCellCache();
            RememberCachedCell(key, out);
        }
    }
}

// Where the playing row was last painted and how wide its underline was.
RECT g_playedRow{};
int g_playedWidth = -1;

// Paints a whole track row: its background (selection, hover or the list's own), then every
// column. The visual style would otherwise paint its own blue hover and a line at each column
// edge; the list keeps the style for its scroll bars.
// Wind behind the track list (wind.h). A timer on the list steps the ribbons about 30 times a second
// while the preference is on and music is heard, and repaints only the list's right part; the rows
// draw the ribbons over their backgrounds and under their text (DrawListWind), each one's colour
// mixed by hand from the row's own background toward the accent, since GDI fills have no alpha.
// Apollo's Windows 2000 list has none, and turning off Windows' animations turns it off too.
constexpr UINT_PTR kWindTimer = 0x57D1;
constexpr UINT_PTR kFitTimer = 0x57D2;  // refits Apollo's columns after the list is resized
Wind g_wind;
bool g_windRunning = false;
ULONGLONG g_windLast = 0;

bool WindAllowed() {
    BOOL animations = TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animations, 0);
    return g.listWind && g.list && IsWindowVisible(g.list) && !ApolloMode() && animations;
}
bool WindHeard() { return (g.playing != kNone || RadioPlaying()) && !g.engine.Paused(); }

// The right part of the list below its header, where the streaks live.
RECT WindArea() {
    RECT r{};
    GetClientRect(g.list, &r);
    if (HWND header = ListView_GetHeader(g.list)) {
        RECT hr;
        GetWindowRect(header, &hr);
        r.top = std::min(r.bottom, r.top + (int)(hr.bottom - hr.top));
    }
    r.left += (r.right - r.left) * 55 / 100;
    return r;
}

void StopWind() {
    if (g_windRunning && g.list) KillTimer(g.list, kWindTimer);
    g_windRunning = false;
}

void WindTimer() {
    if (!WindAllowed()) {
        StopWind();
        if (g_wind.Active()) {
            g_wind.Clear();
            if (g.list) InvalidateRect(g.list, nullptr, FALSE);
        }
        return;
    }
    ULONGLONG now = GetTickCount64();
    float bands[2 * kMoodBands] = {};
    bool heard = WindHeard() && g.engine.WaveformBands(bands, 2);
    g_wind.Step(bands + kMoodBands, heard, (float)(now - g_windLast) / 1000);  // the newer half
    g_windLast = now;
    RECT area = WindArea();
    InvalidateRect(g.list, &area, FALSE);
    if (!heard && !g_wind.Active()) StopWind();
}

COLORREF WindColor(Rgb bg, float alpha) {
    Rgb accent = P().accent, out = 0;
    float t = std::clamp(alpha, 0.0f, 1.0f) * Wind::kBrightest;
    for (int shift : {16, 8, 0}) {
        float x = (float)(bg >> shift & 0xFF), y = (float)(accent >> shift & 0xFF);
        out |= (Rgb)std::lround(x + (y - x) * t) << shift;
    }
    return Ref(out);
}

// The ribbons crossing `clip` (a row, or the empty space under the last one), over its background.
// Each is a filled lens per pass, a few where it melts into an edge, so a row costs a shape or two
// instead of a line per segment; the dim halos go down for every ribbon first, then the bright cores,
// so a ribbon crossing another's glow stays bright instead of cutting into it.
void DrawListWind(HDC dc, const RECT& clip, COLORREF background) {
    if (!g_wind.Active() || !g.listWind) return;
    RECT area = WindArea();
    RECT part;
    if (!IntersectRect(&part, &area, &clip)) return;
    Rgb bg = (Rgb)GetRValue(background) << 16 | (Rgb)GetGValue(background) << 8 | GetBValue(background);
    float width = (float)(area.right - area.left), height = (float)(area.bottom - area.top), scale = (float)S(100) / 100;
    float swell = g_wind.Swell();  // the music widens every ribbon on a loud moment or a beat
    constexpr int kPoints = Wind::kPoints;
    float lx[kPoints], ly[kPoints], rx[kPoints], ry[kPoints];
    POINT poly[2 * kPoints];
    // Edge brightness in four steps: enough for a fade to look smooth, few enough that a ribbon away
    // from the edges still fills as one polygon.
    auto band = [](float a) { return (int)std::lround(std::clamp(a, 0.0f, 1.0f) * 4); };
    int saved = SaveDC(dc);
    IntersectClipRect(dc, part.left, part.top, part.right, part.bottom);
    SelectObject(dc, GetStockObject(NULL_PEN));
    SelectObject(dc, GetStockObject(DC_BRUSH));
    for (int pass = 0; pass < 2; ++pass) {
        float pad = (pass ? 0.0f : 1.1f * scale + 0.5f) * swell;
        for (const WindStreak& s : g_wind.Streaks()) {
            float fade = Wind::Fade(s);
            if (fade <= 0.02f) continue;
            if (area.top + s.maxY * height + pad + 2 < part.top || area.top + s.minY * height - pad - 2 > part.bottom)
                continue;
            int n = Wind::Ribbon(s, width, height, scale * swell, pad, lx, ly, rx, ry);
            if (n < 2) continue;
            if (!pass) {
                // The halo's extra width tapers away at the edges (Ribbon), so one fill always does.
                POINT* p = poly;
                for (int i = 0; i < n; ++i) *p++ = {area.left + std::lround(lx[i]), area.top + std::lround(ly[i])};
                for (int i = n - 1; i >= 0; --i) *p++ = {area.left + std::lround(rx[i]), area.top + std::lround(ry[i])};
                SetDCBrushColor(dc, WindColor(bg, fade * s.weight * Wind::kHalo));
                Polygon(dc, poly, 2 * n);
                continue;
            }
            // The core melts into an edge in runs of segments that share a brightness: a ribbon clear of
            // the edges is one fill, and one leaving the right edge becomes a few fading steps.
            for (int first = 0; first + 1 < n;) {
                int last = first + 1;
                int step = band(Wind::EdgeFade(s.x[first], s.y[first]));
                while (last + 1 < n && band(Wind::EdgeFade(s.x[last], s.y[last])) == step) ++last;
                float edge = (Wind::EdgeFade(s.x[first], s.y[first]) + Wind::EdgeFade(s.x[last], s.y[last])) / 2;
                if (edge > 0.01f) {
                    POINT* p = poly;
                    for (int i = first; i <= last; ++i)
                        *p++ = {area.left + std::lround(lx[i]), area.top + std::lround(ly[i])};
                    for (int i = last; i >= first; --i)
                        *p++ = {area.left + std::lround(rx[i]), area.top + std::lround(ry[i])};
                    SetDCBrushColor(dc, WindColor(bg, fade * s.weight * edge));
                    Polygon(dc, poly, 2 * (last - first + 1));
                }
                first = last;
            }
        }
    }
    RestoreDC(dc, saved);
}

void DrawTrackRow(NMLVCUSTOMDRAW* cd, int row, TrackId id, bool playing) {
    HDC dc = cd->nmcd.hdc;
    const RECT& rc = cd->nmcd.rc;
    bool selected = ListView_GetItemState(g.list, row, LVIS_SELECTED) != 0;
    bool apollo = ApolloMode();
    bool hot = !selected && !apollo && ListView_GetHotItem(g.list) == row;
    // Apollo's list is a Windows 2000 one: no hover, the selection the face color while the list
    // isn't focused, and the playing row only in bold.
    bool faded = apollo && selected && GetFocus() != g.list;
    // Every other row is a shade off the background (RowStripe), so the eye keeps to a row across.
    COLORREF bg = faded ? SurfaceColor() : selected ? Ref(P().select) : hot ? Ref(P().hover) : row % 2 ? Ref(RowStripe(P())) : WindowBg();
    COLORREF text = faded ? TextColor() : selected ? Ref(P().selectText) : playing && !apollo ? Ref(P().playing)
                    : g_lib[id].Failed() ? Ref(P().faint) : TextColor();
    if (FoobarMode() && playing) {
        bg = Ref(P().playing);
        text = Ref(TextOn(P().playing));
    }
    HFONT font = playing && !FoobarMode() ? g.fontBold : g.font;
    // A wind frame repaints only the list's right part: fill just that part of the row and draw the
    // ribbons, rather than filling the whole row to put the same background back.
    RECT dirty{};
    bool clipped = GetClipBox(dc, &dirty) != ERROR;
    RECT fill = rc;
    if (clipped) {
        IntersectRect(&fill, &rc, &dirty);
        if (fill.right <= fill.left || fill.bottom <= fill.top) return;
    }
    FillSolid(dc, fill, bg);
    DrawListWind(dc, rc, bg);
    SetBkMode(dc, TRANSPARENT);
    int columns = Header_GetItemCount(g.header);
    // One buffer for every cell of every row: a scroll repaints hundreds of cells, and each one used
    // to allocate its own string. Cells outside the dirty part are left alone.
    static std::wstring cell;
    for (int sub = 0; sub < columns; ++sub) {
        RECT r{};
        if (!ListView_GetSubItemRect(g.list, row, sub, sub == 0 ? LVIR_LABEL : LVIR_BOUNDS, &r)) continue;
        if (r.right <= rc.left || r.left >= rc.right) continue;
        if (clipped && (r.right <= dirty.left || r.left >= dirty.right)) continue;
        int type = ColumnType(sub);
        if (HasBadge(type, id)) {
            DrawBadgeCell(dc, row, sub, id, text, bg, font, selected);
            continue;
        }
        if (type == kColRating) {
            DrawStars(dc, r, g_lib[id].rating, selected, hot);
            continue;
        }
        if (type == kColMood) {
            DrawMoodCell(dc, r, id, bg);
            continue;
        }
        CellText(row, sub, cell);
        const std::wstring& s = cell;
        if (apollo && type == kColApolloTitle) {
            ApolloDrawTrackIcon(dc, r);
            r.left += S(18);
        }
        if (s.empty()) continue;
        int align = type >= 0 ? ColumnAt(type).align & LVCFMT_JUSTIFYMASK : LVCFMT_LEFT;
        if (apollo && type == 0) align = LVCFMT_RIGHT;
        if (align == LVCFMT_LEFT && sub > 0) r.right = CellTextRight(row, sub, r.right);
        RECT tr{r.left + S(6), r.top, r.right - S(6), r.bottom};
        HGDIOBJ old = SelectObject(dc, font);
        SetTextColor(dc, text);
        DrawTextW(dc, s.c_str(), (int)s.size(), &tr,
                  (align == LVCFMT_RIGHT ? DT_RIGHT : align == LVCFMT_CENTER ? DT_CENTER : DT_LEFT) | DT_VCENTER | DT_SINGLELINE |
                      DT_NOPREFIX | DT_END_ELLIPSIS);
        SelectObject(dc, old);
    }
    if (playing && !apollo && !FoobarMode()) {
        // The playing row underlines how far the track has got, so the list shows it without a
        // look up at the seek bar. PlayingRowTick grows it.
        g_playedRow = rc;
        g_playedWidth = ui::PlayedWidth(rc.right - rc.left, g.engine.Position(), CurrentDuration());
        FillSolid(dc, {rc.left, rc.bottom - S(2), rc.left + g_playedWidth, rc.bottom}, Ref(P().playing));
    } else if (!apollo && !FoobarMode() && g.resumeOn) {
        // A song left partway underlines, at half strength, how far it had got. Choosing it carries
        // on from there (app_spots.cpp), which the row never showed; on a list of long mixes it also
        // shows at a glance which ones you are partway through and how far.
        for (const auto& [spot, at] : g.spots) {
            if (spot != id) continue;
            int width = ui::PlayedWidth(rc.right - rc.left, at, g_lib[id].Duration());
            COLORREF line = Ref(P().playing);
            COLORREF dim = RGB((GetRValue(bg) + GetRValue(line)) / 2, (GetGValue(bg) + GetGValue(line)) / 2,
                               (GetBValue(bg) + GetBValue(line)) / 2);
            FillSolid(dc, {rc.left, rc.bottom - S(2), rc.left + width, rc.bottom}, dim);
            break;
        }
    }
    if (g.showFocusBoxes && (cd->nmcd.uItemState & CDIS_FOCUS) && GetFocus() == g.list &&
        !(SendMessageW(g.list, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS)) {
        SetTextColor(dc, text);
        SetBkColor(dc, bg);
        DrawFocusRect(dc, &rc);
    }
}

// Dragging rows to reorder a playlist. A press on an album header (or any selected
// track) starts a drag; the insertion mark shows where the block would land, and releasing moves
// the underlying items. View playlists keep this order as their computed membership changes.
struct TrackDrag {
    bool active = false;
    int markRow = -1;
    bool markAfter = false;
    std::vector<int> sources;  // item positions in the active playlist, ascending
};

TrackDrag g_trackDrag;

// Some list-view styles do not send LVN_BEGINDRAG until the parent creates a drag image, so a
// plain press-and-move also starts the drag from the list's own mouse messages.
struct PendingDrag {
    bool on = false;
    int row = -1;
    POINT at{};
};
PendingDrag g_pendingDrag;

struct DropSpot {
    int item = 0;     // insert before this item position
    int markRow = -1; // row carrying the insertion mark
    bool after = false;
};

DropSpot DropSpotAt(POINT pt) {
    DropSpot spot;
    int rows = RowCount();
    auto atEnd = [&] {
        spot.item = g.view.empty() ? 0 : (int)g.view.back() + 1;
        spot.markRow = rows - 1;
        spot.after = true;
    };
    LVHITTESTINFO hit{};
    hit.pt = pt;
    ListView_SubItemHitTest(g.list, &hit);
    if (hit.iItem < 0 || hit.iItem >= rows) {
        atEnd();
        return spot;
    }
    if (int group = HeaderGroupOfRow(hit.iItem); group >= 0) {
        spot.item = (int)g.view[g.groups[group].firstView];
        spot.markRow = hit.iItem;
        return spot;
    }
    int pos = ViewPosOfRow(hit.iItem);
    if (pos < 0) pos = ViewPosNear(hit.iItem);  // a foobar2000 pad row beside the cover
    if (pos < 0 || pos >= (int)g.view.size()) {
        atEnd();
        return spot;
    }
    RECT r{};
    ListView_GetItemRect(g.list, hit.iItem, &r, LVIR_BOUNDS);
    spot.after = pt.y > (r.top + r.bottom) / 2;
    int next = spot.after ? pos + 1 : pos;
    spot.item = next < (int)g.view.size() ? (int)g.view[next] : (g.view.empty() ? 0 : (int)g.view.back() + 1);
    spot.markRow = hit.iItem;
    return spot;
}

// Moves the dragged item positions to `target` (an item position before which they land).
void MoveTrackBlockImpl(const std::vector<int>& sources, int target) {
    if (sources.empty()) return;
    int first = sources.front(), last = sources.back();
    if (last - first + 1 == (int)sources.size() && target >= first && target <= last + 1) return;
    auto& items = Active().items;
    Active().presort.clear();  // a hand-made order is the new original
    std::vector<TrackId> before = Active().Editable() ? items : std::vector<TrackId>();
    int insert = target;
    for (int s : sources) insert -= s < target ? 1 : 0;
    insert = std::clamp(insert, 0, (int)items.size() - (int)sources.size());
    std::vector<TrackId> moved;
    moved.reserve(sources.size());
    for (int s : sources) moved.push_back(items[s]);
    std::vector<TrackId> kept;
    kept.reserve(items.size());
    std::vector<uint32_t> mapping(items.size(), UINT32_MAX);
    size_t next = 0;
    for (int i = 0; i < (int)items.size(); ++i) {
        if (next < sources.size() && sources[next] == i) {
            ++next;
            continue;
        }
        mapping[i] = (uint32_t)kept.size();
        kept.push_back(items[i]);
    }
    kept.insert(kept.begin() + insert, moved.begin(), moved.end());
    // Kept entries at or after the insertion point shift right by the moved block. The mapping
    // is old slot -> final slot, so adjust those before assigning the moved slots themselves.
    for (auto& slot : mapping)
        if (slot != UINT32_MAX && slot >= (uint32_t)insert) slot += (uint32_t)moved.size();
    for (size_t j = 0; j < moved.size(); ++j) mapping[sources[j]] = (uint32_t)(insert + j);
    if (Active().IsView()) {
        // The view keeps the user's order until a column sort replaces it.
        Active().sortColumn = g.sortColumn = -2;
        Active().sortAscending = g.sortAscending = true;
        SetSortArrow(g.sortColumn, g.sortAscending);
    }
    items.swap(kept);
    if (Active().Editable()) RecordPlaylistEdit(Active(), std::move(before), L"move");
    RemapOccurrences(g.active, mapping);
    ClearSelection();
    RebuildView();
    g.dirty = true;
    // Select what moved, by occurrence so duplicate tracks keep their identity.
    int firstRow = -1;
    for (int pos = 0; pos < (int)g.view.size(); ++pos) {
        int index = (int)g.view[pos];
        if (index < insert || index >= insert + (int)moved.size()) continue;
        int row = RowOfViewPos(pos);
        ListView_SetItemState(g.list, row, LVIS_SELECTED, LVIS_SELECTED);
        if (firstRow < 0) firstRow = row;
    }
    if (firstRow >= 0) {
        ListView_SetItemState(g.list, firstRow, LVIS_FOCUSED, LVIS_FOCUSED);
        ListView_EnsureVisible(g.list, firstRow, FALSE);
    }
    RefreshNext();
}

void UpdateTrackDrag(POINT pt) {
    // Over the queue editor the tracks would be queued, so the list's mark goes.
    POINT screen = pt;
    ClientToScreen(g.list, &screen);
    DropSpot spot = QueueDragOver(&screen) ? DropSpot{0, -1, false} : DropSpotAt(pt);
    if (spot.markRow == g_trackDrag.markRow && spot.after == g_trackDrag.markAfter) return;
    g_trackDrag.markRow = spot.markRow;
    g_trackDrag.markAfter = spot.after;
    LVINSERTMARK mark{sizeof(mark), (DWORD)(spot.after ? LVIM_AFTER : 0), spot.markRow, 0};
    ListView_SetInsertMark(g.list, &mark);
}

void EndTrackDrag(bool drop, POINT pt) {
    if (!g_trackDrag.active) return;
    g_trackDrag.active = false;
    LVINSERTMARK mark{sizeof(mark), 0, -1, 0};
    ListView_SetInsertMark(g.list, &mark);
    if (GetCapture() == g.list) ReleaseCapture();
    std::vector<TrackId> ids;
    for (int s : g_trackDrag.sources)
        if (s >= 0 && s < (int)Active().items.size()) ids.push_back(Active().items[s]);
    if (!drop) QueueDragOver(nullptr);
    else if (!QueueDrop(ids)) MoveTrackBlockImpl(g_trackDrag.sources, DropSpotAt(pt).item);
    g_trackDrag.sources.clear();
    g_trackDrag.markRow = -1;
}

void BeginTrackDrag(int row, POINT pt) {
    if (g_trackDrag.active) return;
    if (row < 0 || row >= RowCount()) return;
    g_pendingDrag.on = false;
    LVHITTESTINFO hit{};
    hit.pt = pt;
    ListView_SubItemHitTest(g.list, &hit);
    if (ColumnType(hit.iSubItem) == kColRating) return;  // the star column keeps its own drag
    g_trackDrag = TrackDrag{};
    if (int group = HeaderGroupOfRow(row); group >= 0) {
        SelectGroup(group, false);
        const TrackGroup& gr = g.groups[group];
        for (uint32_t k = gr.firstView; k < gr.firstView + gr.count; ++k) g_trackDrag.sources.push_back((int)g.view[k]);
    } else {
        if (!ListView_GetItemState(g.list, row, LVIS_SELECTED)) {
            ClearSelection();
            ListView_SetItemState(g.list, row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        }
        for (int r = -1; (r = ListView_GetNextItem(g.list, r, LVNI_SELECTED)) >= 0;) {
            int pos = ViewPosOfRow(r);
            if (pos >= 0) g_trackDrag.sources.push_back((int)g.view[pos]);
        }
    }
    SortObjects(g_trackDrag.sources.begin(), g_trackDrag.sources.end());
    g_trackDrag.sources.erase(std::unique(g_trackDrag.sources.begin(), g_trackDrag.sources.end()),
                              g_trackDrag.sources.end());
    if (g_trackDrag.sources.empty()) return;
    g_trackDrag.active = true;
    SetCapture(g.list);
    SetCursor(LoadCursorW(nullptr, IDC_SIZEALL));
    UpdateTrackDrag(pt);
}

}  // namespace

// Where a track's left-aligned text in `sub` (ending at `right`) may run to: on across the columns
// after it, in header order, whose cells the album header already speaks for, so a long title uses
// the blank Artist and Album cells beside it instead of ending in an ellipsis.
LONG CellTextRight(int row, int sub, LONG right) {
    int pos = ViewPosOfRow(row);
    TrackId id = RowTrack(row);
    int count = Header_GetItemCount(g.header);
    if (pos < 0 || id == kNone || count <= 0) return right;
    // Subitems run left to right (app_columns.cpp), so the next column is the next subitem.
    for (int at = sub + 1; at < count; ++at) {
        int type = ColumnType(at);
        RECT next{};
        if (type <= 0 || !GroupHidesCell(pos, type, id) || HasBadge(type, id) ||
            !ListView_GetSubItemRect(g.list, row, at, LVIR_BOUNDS, &next))
            break;
        right = next.right;
    }
    return right;
}

// The drag/drop handler above and the self-test both need the same occurrence remapping.
void MoveTrackBlock(const std::vector<int>& sources, int target) { MoveTrackBlockImpl(sources, target); }

// Repaints the strip under the playing row once its underline has grown by a pixel. The row last
// painted may have scrolled since; repainting a strip of whatever is there now costs nothing, and
// the row draws its own underline when it comes back into view.
void PlayingRowTick() {
    if (g_playedWidth < 0 || !g.list) return;
    int width = g.playing == kNone ? -1
                                   : ui::PlayedWidth(g_playedRow.right - g_playedRow.left, g.engine.Position(), CurrentDuration());
    if (width == g_playedWidth) return;
    RECT strip{g_playedRow.left, g_playedRow.bottom - S(2), g_playedRow.right, g_playedRow.bottom};
    InvalidateRect(g.list, &strip, FALSE);
    if (width < 0) g_playedWidth = -1;
}

void ListWindWake() {
    if (g_windRunning || !WindAllowed() || !WindHeard()) return;
    g_windRunning = SetTimer(g.list, kWindTimer, 33, nullptr) != 0;
    g_windLast = GetTickCount64();
}

void StepListWindForTest(const float energy[3], float seconds) { g_wind.Step(energy, true, seconds); }

LONG ListColumnsRight() {
    HWND header = ListView_GetHeader(g.list);
    int n = header ? Header_GetItemCount(header) : 0;
    if (n <= 0) return 0;
    RECT r{};
    Header_GetItemRect(header, Header_OrderToIndex(header, n - 1), &r);
    MapWindowPoints(header, g.list, (POINT*)&r, 2);  // the header slides left as the list scrolls
    return r.right;
}

// Past the last row and right of the last column the list is plain background: the list theme would
// draw column lines down an empty or short playlist, and the rows' custom draw never reaches the
// space beside the columns. The wind passes through both.
void PaintListBlank(HDC dc) {
    RECT client, last{};
    GetClientRect(g.list, &client);
    LONG top = client.top;
    if (HWND header = ListView_GetHeader(g.list)) {
        RECT hr;
        GetWindowRect(header, &hr);
        top = hr.bottom - hr.top;
    }
    int n = ListView_GetItemCount(g.list);
    LONG rowsEnd = n > 0 && ListView_GetItemRect(g.list, n - 1, &last, LVIR_BOUNDS) ? std::max(client.top, last.bottom) : top;
    RECT side{std::max(client.left, ListColumnsRight()), top, client.right, std::min(rowsEnd, client.bottom)};
    RECT below{client.left, rowsEnd, client.right, client.bottom};
    for (const RECT& r : {side, below}) {
        if (r.right <= r.left || r.bottom <= r.top) continue;
        FillSolid(dc, r, WindowBg());
        DrawListWind(dc, r, WindowBg());
    }
}

void ListWindChanged() {
    if (!g.listWind) {
        StopWind();
        g_wind.Clear();
    }
    ListWindWake();
    if (g.list) InvalidateRect(g.list, nullptr, FALSE);
}

// Mouse tracking for the track drag begun by LVN_BEGINDRAG. The list would otherwise keep the
// messages (it captures the mouse itself), so the drag lives in this subclass.
LRESULT CALLBACK ListSubclass(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
    if (g_trackDrag.active) {
        if (msg == WM_MOUSEMOVE) {
            UpdateTrackDrag({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
            return 0;
        }
        if (msg == WM_LBUTTONUP) {
            EndTrackDrag(true, {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
            return 0;
        }
        if (msg == WM_CAPTURECHANGED) {
            EndTrackDrag(false, {});
            return 0;
        }
        if (msg == WM_KEYDOWN && wp == VK_ESCAPE) {
            EndTrackDrag(false, {});
            return 0;
        }
        if (msg == WM_SETCURSOR) {
            SetCursor(LoadCursorW(nullptr, IDC_SIZEALL));
            return TRUE;
        }
    }
    POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    if (msg == WM_LBUTTONDOWN && !g_trackDrag.active) {
        LVHITTESTINFO hit{};
        hit.pt = pt;
        ListView_SubItemHitTest(h, &hit);
        g_pendingDrag = {true, hit.iItem, pt};
    } else if (msg == WM_MOUSEMOVE && g_pendingDrag.on && (wp & MK_LBUTTON)) {
        int dx = std::abs(pt.x - g_pendingDrag.at.x), dy = std::abs(pt.y - g_pendingDrag.at.y);
        if (dx >= GetSystemMetrics(SM_CXDRAG) || dy >= GetSystemMetrics(SM_CYDRAG)) {
            BeginTrackDrag(g_pendingDrag.row, g_pendingDrag.at);
            if (g_trackDrag.active) UpdateTrackDrag(pt);
        }
    } else if (msg == WM_LBUTTONUP || msg == WM_CAPTURECHANGED) {
        g_pendingDrag.on = false;
    }
    // A Title cell's "MIX" sits at the list's right edge when the column runs past it, so a width
    // change moves it; the list itself repaints only the strip it just uncovered. Repaint the whole
    // list on every size message: a width cache here cost about 197 KB in the packed player.
    if (msg == WM_SIZE) {
        InvalidateRect(h, nullptr, FALSE);
        // Apollo's Title takes the room the other columns leave (app_columns.cpp), so its width follows
        // the list's. Once the list has finished its own resizing: a column width set inside it (a
        // scrollbar shown mid-update) left the list's top row at -20. Other lists keep their widths.
        if (ColumnsFollowListWidth()) SetTimer(h, kFitTimer, 0, nullptr);
    }
    if (msg == WM_TIMER && wp == kFitTimer) {
        KillTimer(h, kFitTimer);
        FitListColumns();
        return 0;
    }
    // Ctrl+Plus would size every column to its text, outside the layout the header keeps.
    if (msg == WM_KEYDOWN && wp == VK_ADD && GetKeyState(VK_CONTROL) < 0) return 0;
    if (msg == WM_TIMER && wp == kWindTimer) {
        WindTimer();
        return 0;
    }
    if (msg == WM_NCDESTROY) {
        StopWind();
        EndTrackDrag(false, {});
        RemoveWindowSubclass(h, ListSubclass, 0);
    }
    return DefSubclassProc(h, msg, wp, lp);
}

// Owner-data list notifications. Handlers are addressed by list row, so each maps through the
// view (and the group headers) first; cells are formatted on demand and cached.
LRESULT OnListNotify(NMHDR* hdr) {
    switch (hdr->code) {
        case LVN_GETEMPTYMARKUP: {
            auto* empty = reinterpret_cast<NMLVEMPTYMARKUP*>(hdr);
            empty->dwFlags = EMF_CENTERED;
            wcsncpy_s(empty->szMarkup, EmptyViewText().c_str(), _TRUNCATE);
            return TRUE;
        }
        case LVN_GETDISPINFOW: {
            auto* di = reinterpret_cast<NMLVDISPINFOW*>(hdr);
            if (!(di->item.mask & LVIF_TEXT) || !di->item.pszText || di->item.cchTextMax <= 0) break;
            static std::wstring cell;  // reused: the list asks for cells while it paints and hit-tests
            CellText(di->item.iItem, di->item.iSubItem, cell);
            wcsncpy_s(di->item.pszText, di->item.cchTextMax, cell.c_str(), _TRUNCATE);
            break;
        }
        case LVN_ODFINDITEMW: {
            auto* find = reinterpret_cast<NMLVFINDITEMW*>(hdr);
            if (!(find->lvfi.flags & (LVFI_STRING | LVFI_PARTIAL)) || !find->lvfi.psz) return -1;
            int rows = RowCount(), start = std::clamp(find->iStart, 0, rows);
            for (int step = 0; step < rows; ++step) {
                int row = (start + step) % rows;
                TrackId id = RowTrack(row);
                std::wstring title;
                if (id != kNone) LookupField(id, L"title", title);
                if (!title.empty() && FindNLSStringEx(LOCALE_NAME_USER_DEFAULT, FIND_STARTSWITH | LINGUISTIC_IGNORECASE,
                    title.c_str(), (int)title.size(), find->lvfi.psz, -1, nullptr, nullptr, nullptr, 0) >= 0) return row;
                if (!(find->lvfi.flags & LVFI_WRAP) && start + step + 1 >= rows) break;
            }
            return -1;
        }
        case NM_CUSTOMDRAW: {
            auto* cd = reinterpret_cast<NMLVCUSTOMDRAW*>(hdr);
            if (cd->nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW | CDRF_NOTIFYPOSTPAINT;
            if (cd->nmcd.dwDrawStage == CDDS_POSTPAINT) {
                // Past the last row the list is plain background: the list theme would draw its
                // column lines down an empty or short playlist. A drag's insertion mark after the
                // last row is left alone.
                if (g_trackDrag.active) return CDRF_DODEFAULT;
                PaintListBlank(cd->nmcd.hdc);
                return CDRF_DODEFAULT;
            }
            if (cd->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) {
                // Every row is painted here, in palette colors in both themes: album headers by
                // DrawGroupRow, tracks by DrawTrackRow (every other one striped).
                int row = (int)cd->nmcd.dwItemSpec;
                if (HeaderGroupOfRow(row) >= 0) {
                    DrawGroupRow(cd->nmcd.hdc, row, cd->nmcd.rc);
                    return CDRF_SKIPDEFAULT;
                }
                TrackId id = RowTrack(row);
                if (id == kNone) {
                    if (!FoobarMode() || GroupOfRow(row) < 0) return CDRF_DODEFAULT;
                    FillSolid(cd->nmcd.hdc, cd->nmcd.rc, WindowBg());  // a pad row beside the cover
                    DrawFoobarCover(cd->nmcd.hdc, row, cd->nmcd.rc);
                    return CDRF_SKIPDEFAULT;
                }
                // Apollo has one playlist, so its playing track is bold wherever it is listed.
                int heard = PlayingIndex(g.playingToken, g.playingPl);
                bool playing = id == g.playing && (ApolloMode() || g.active == g.playingPl) &&
                    (ApolloMode() || !Active().Editable() ||
                     (int)g.view[ViewPosOfRow(row)] == (heard >= 0 ? heard : IndexIn(g.playingPl, g.playing)));
                DrawTrackRow(cd, row, id, playing);
                if (FoobarMode()) DrawFoobarCover(cd->nmcd.hdc, row, cd->nmcd.rc);
                return CDRF_SKIPDEFAULT;
            }
            return CDRF_DODEFAULT;
        }
        case NM_CLICK: {
            auto* ia = reinterpret_cast<NMITEMACTIVATE*>(hdr);
            LVHITTESTINFO hit{};
            hit.pt = ia->ptAction;
            ListView_SubItemHitTest(g.list, &hit);
            if (int group = HeaderGroupOfRow(hit.iItem); group >= 0) {
                SelectGroup(group, (ia->uKeyFlags & LVKF_CONTROL) != 0);  // a header selects its album
                break;
            }
            if (RowTrack(hit.iItem) != kNone && ColumnType(hit.iSubItem) == kColRating &&
                !(ia->uKeyFlags & (LVKF_CONTROL | LVKF_SHIFT))) {
                RECT r{};
                ListView_GetSubItemRect(g.list, hit.iItem, hit.iSubItem, LVIR_BOUNDS, &r);
                TrackId id = RowTrack(hit.iItem);
                SetRating({id}, RatingAt(ia->ptAction.x - r.left, g_lib[id].rating));
            }
            break;
        }
        case LVN_BEGINDRAG: {
            auto* lv = reinterpret_cast<NMLISTVIEW*>(hdr);
            BeginTrackDrag(lv->iItem, lv->ptAction);
            break;
        }
        case NM_DBLCLK: {
            auto* ia = reinterpret_cast<NMITEMACTIVATE*>(hdr);
            // Resolve the actual cell even when the native notification has no item index.
            LVHITTESTINFO hit{};
            hit.pt = ia->ptAction;
            if (ListView_SubItemHitTest(g.list, &hit) >= 0) PlayRow(hit.iItem);
            break;
        }
        case NM_RETURN:
            PlayFocusedOrFirst();
            break;
        case LVN_KEYDOWN: {
            auto* kd = reinterpret_cast<NMLVKEYDOWN*>(hdr);
            bool ctrl = GetKeyState(VK_CONTROL) < 0;
            if (kd->wVKey == VK_DELETE) RemoveTracks(false);
            else if (kd->wVKey == VK_SPACE && !ctrl) TogglePause();
            else if (kd->wVKey == 'A' && ctrl) ListView_SetItemState(g.list, -1, LVIS_SELECTED, LVIS_SELECTED);
            break;
        }
        case LVN_ITEMCHANGED:
        case LVN_ODSTATECHANGED:
            g.statsDirty = true;
            break;
    }
    return 0;
}

}  // namespace app
