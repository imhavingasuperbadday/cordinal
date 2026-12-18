// The Linux window's list model: what the active tab shows, how it is sorted, selected and changed.
#include "alternate_ui.h"
#include "discover_ui.h"
#include "search_online_ui.h"
#include "shelf_ui.h"
#include "ui_internal.h"
#include "text.h"

namespace lx {

Playlist& Active() { return g.playlists[g.active]; }

int NowPlayingIndex() {
    for (size_t i = 0; i < g.playlists.size(); ++i)
        if (g.playlists[i].kind == PlaylistKind::NowPlaying) return (int)i;
    return -1;
}

// The title-format fields, with the playing track's position and remaining time.
FieldLookup Lookup(TrackId id, bool withPlayback) {
    return [id, withPlayback](const std::wstring& name, std::wstring& out) {
        if (withPlayback && (name == L"playback_time" || name == L"playback_time_remaining") && g_noteTimeFields)
            g_timeFieldShown = true;  // the clock's part frames can't redraw this (RenderClock)
        if (withPlayback && name == L"playback_time") {
            out = FormatDuration(g.engine.Position());
            return true;
        }
        if (withPlayback && name == L"playback_time_remaining") {
            out = FormatDuration(std::max(0.0, g.engine.Duration() - g.engine.Position()));
            return true;
        }
        return LookupField(id, name, out) || AlternateField(id, name, out) || PackField(id, name, out);
    };
}

const std::string& Cell(TrackId id, int column) {
    if (g_cellsRevision != g_lib.Revision() || g_cells.size() > 20000) {
        g_cells.clear();
        g_cellsRevision = g_lib.Revision();
    }
    uint64_t key = ((uint64_t)id << 32) | (unsigned)column;
    auto it = g_cells.find(key);
    if (it == g_cells.end()) it = g_cells.emplace(key, Utf8(FormatTitle(ColumnAt(column).display, Lookup(id, false)))).first;
    return it->second;
}

// Case-insensitive, with runs of digits compared as numbers ("Track 2" before "Track 10").
int CompareNatural(const std::wstring& a, const std::wstring& b) {
    size_t i = 0, j = 0;
    while (i < a.size() && j < b.size()) {
        if (iswdigit(a[i]) && iswdigit(b[j])) {
            size_t i2 = i, j2 = j;
            while (i2 < a.size() && a[i2] == L'0') ++i2;
            while (j2 < b.size() && b[j2] == L'0') ++j2;
            size_t ie = i2, je = j2;
            while (ie < a.size() && iswdigit(a[ie])) ++ie;
            while (je < b.size() && iswdigit(b[je])) ++je;
            if (ie - i2 != je - j2) return ie - i2 < je - j2 ? -1 : 1;
            if (int c = a.compare(i2, ie - i2, b, j2, je - j2)) return c < 0 ? -1 : 1;
            i = ie;
            j = je;
            continue;
        }
        wchar_t x = (wchar_t)towlower(a[i++]), y = (wchar_t)towlower(b[j++]);
        if (x != y) return x < y ? -1 : 1;
    }
    return i < a.size() ? 1 : j < b.size() ? -1 : 0;
}

int CompareText(std::wstring_view a, std::wstring_view b) { return CompareNatural(std::wstring(a), std::wstring(b)); }

// The library's own order: album artist, album, disc, track, then file name.
bool LibraryLess(TrackId x, TrackId y) {
    const Track &a = g_lib[x], &b = g_lib[y];
    auto artist = [](const Track& t) { return g_lib.Str(t.albumArtist ? t.albumArtist : t.artist); };
    if (int r = CompareText(artist(a), artist(b))) return r < 0;
    if (int r = CompareText(g_lib.Str(a.album), g_lib.Str(b.album))) return r < 0;
    const uint32_t ka = AlbumTrackOrderKey(a), kb = AlbumTrackOrderKey(b);
    if (ka != kb) return ka < kb;
    if (int r = CompareText(g_lib.Str(a.dir), g_lib.Str(b.dir))) return r < 0;
    return CompareText(g_lib.Str(a.file), g_lib.Str(b.file)) < 0;
}

static const wchar_t* GroupSortFormat(int column) {
    switch (column) {
        case 3: return L"[%artist%]|[%year%]|[%album%]";
        case 4: return L"[%album%]|[%album artist%]";
        case 5: return L"[%year%]|[%album%]|[%album artist%]";
        case 10:
        case 25: return L"[%album artist%]|[%year%]|[%album%]";
        default: return nullptr;
    }
}

static bool CompareTrackInAlbum(TrackId a, TrackId b) {
    const uint32_t ka = AlbumTrackOrderKey(g_lib[a]), kb = AlbumTrackOrderKey(g_lib[b]);
    if (ka != kb) return ka < kb;
    int fc = CompareNatural(g_lib.Str(g_lib[a].file), g_lib.Str(g_lib[b].file));
    return fc < 0;
}

std::vector<TrackId> PlaylistTracks(const Playlist& pl) {
    std::vector<TrackId> tracks;
    if (pl.kind == PlaylistKind::Library || pl.kind == PlaylistKind::Inbox) {
        for (TrackId id = 0; id < (TrackId)g_lib.Count(); ++id)
            if (pl.kind == PlaylistKind::Library ? g_lib[id].InLibrary() :
                (g_lib[id].flags & (Track::kInbox | Track::kMissing)) == Track::kInbox) tracks.push_back(id);
        if (pl.sortColumn < 0) std::stable_sort(tracks.begin(), tracks.end(), LibraryLess);
    } else if (pl.kind == PlaylistKind::Auto) {
        AutoPlaylist rules;
        if (ParseAutoPlaylist(pl.rules, rules)) EvaluateAutoPlaylist(rules, tracks);
    } else {
        tracks = pl.items;
    }
    return tracks;
}

void SortPlaylistTracks(std::vector<TrackId>& tracks, const Playlist& pl) {
    if (pl.sortColumn <= 0 || pl.sortColumn >= ColumnTotal()) return;
    if (pl.sortColumn == 15) {
        std::vector<uint32_t> albumAdded(tracks.size()), slots, order(tracks.size());
        slots.reserve(tracks.size());
        for (uint32_t i = 0; i < (uint32_t)tracks.size(); ++i) {
            if (!g_lib.Contains(tracks[i])) return;
            albumAdded[i] = g_lib[tracks[i]].added;
            order[i] = i;
            if (g_lib[tracks[i]].album) slots.push_back(i);
        }
        std::sort(slots.begin(), slots.end(), [&](uint32_t a, uint32_t b) {
            const Track &ta = g_lib[tracks[a]], &tb = g_lib[tracks[b]];
            if (ta.album != tb.album) return ta.album < tb.album;
            const bool ha = ta.albumArtist != 0, hb = tb.albumArtist != 0;
            if (ha != hb) return ha < hb;
            return (ha ? ta.albumArtist : ta.dir) < (hb ? tb.albumArtist : tb.dir);
        });
        for (size_t i = 0; i < slots.size();) {
            const Track& first = g_lib[tracks[slots[i]]];
            uint32_t newest = first.added;
            size_t j = i + 1;
            while (j < slots.size() && SameAlbum(first, g_lib[tracks[slots[j]]])) {
                if (g_lib[tracks[slots[j]]].added > newest) newest = g_lib[tracks[slots[j]]].added;
                ++j;
            }
            for (size_t k = i; k < j; ++k) albumAdded[slots[k]] = newest;
            i = j;
        }
        std::stable_sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
            if (albumAdded[a] != albumAdded[b]) return pl.sortAscending ? albumAdded[a] < albumAdded[b] : albumAdded[a] > albumAdded[b];
            const Track &ta = g_lib[tracks[a]], &tb = g_lib[tracks[b]];
            const bool aa = ta.album != 0, ab = tb.album != 0;
            if (aa != ab) return aa > ab;
            if (aa) {
                if (ta.album != tb.album) return ta.album < tb.album;
                const bool ha = ta.albumArtist != 0, hb = tb.albumArtist != 0;
                if (ha != hb) return ha < hb;
                const auto oa = ha ? ta.albumArtist : ta.dir, ob = hb ? tb.albumArtist : tb.dir;
                if (oa != ob) return oa < ob;
                return CompareTrackInAlbum(tracks[a], tracks[b]);
            }
            return false;
        });
        std::vector<TrackId> sorted;
        sorted.reserve(order.size());
        for (uint32_t i : order) sorted.push_back(tracks[i]);
        tracks.swap(sorted);
        return;
    }
    const wchar_t* groupFmt = GroupSortFormat(pl.sortColumn);
    const wchar_t* fmt = groupFmt ? groupFmt : ColumnAt(pl.sortColumn).sort;
    std::unordered_map<TrackId, std::wstring> keys;
    for (TrackId id : tracks) {
        if (!g_lib.Contains(id)) return;
        keys.emplace(id, FormatTitle(fmt, Lookup(id, false)));
    }
    std::stable_sort(tracks.begin(), tracks.end(), [&](TrackId a, TrackId b) {
        int r = CompareNatural(keys[a], keys[b]);
        if (r != 0) return pl.sortAscending ? r < 0 : r > 0;
        if (groupFmt) return CompareTrackInAlbum(a, b);
        return false;
    });
}

bool SortKeepsAlbums(int column) {  // #, Artist, Album, Year, Album artist, Disc, Date added keep an album together
    return column <= 0 || column == 1 || column == 3 || column == 4 || column == 5 || column == 10 || column == 13 || column == 15;
}

const PackGroups* GroupLook() { return g.settings.theme == ThemeMode::Foobar ? nullptr : PackGroupLook(); }

static uint64_t HashBytes(std::string_view s, uint64_t h = 14695981039346656037ull) {
    for (unsigned char c : s) {
        h ^= c;
        h *= 1099511628211ull;
    }
    return h;
}

static uint64_t HashGroupKey(const std::wstring& s) {
    uint64_t h = 14695981039346656037ull;
    for (wchar_t ch : s) {
        h ^= (uint64_t)ch;
        h *= 1099511628211ull;
    }
    return h ? h : 1;
}

static uint64_t MakeCollapseKey(const Group& gr, const std::wstring* customKey) {
    if (customKey && !customKey->empty()) return HashGroupKey(*customKey);
    uint64_t h = HashBytes(g_lib.View(gr.album));
    h ^= 0xff;
    h *= 1099511628211ull;
    h = HashBytes(g_lib.View(gr.artist), h);
    return h ? h : 1;
}

Rect GroupToggleRect(float top) {
    float h = L.rowH;
    const PackGroups* look = GroupLook();
    float size = 2 * h - S(8);
    float btnSize = std::min(S(18), std::max(S(12), 2 * h - S(10)));
    float btnLeft = (look && !look->cover) ? L.rows.x + S(6) : L.rows.x + S(8) + size + S(6);
    float btnTop = top + (2 * h - btnSize) / 2;
    return {btnLeft, btnTop, btnSize, btnSize};
}

Rect GroupCoverRect(float top) {
    const PackGroups* look = GroupLook();
    if (look && !look->cover) return {};
    float size = 2 * L.rowH - S(8);
    return {L.rows.x + S(8), top + S(5), size, size};
}

void ToggleGroupCollapse(int group) {
    if (group < 0 || group >= (int)g_groups.size() || g.settings.theme == ThemeMode::Foobar) return;
    uint64_t key = g_groups[group].collapseKey;
    if (g_groups[group].collapsed) g.settings.collapsedGroups.erase(key);
    else g.settings.collapsedGroups.insert(key);
    SaveSettings();
    BuildLines();
    ClampScroll();
    g.redraw = true;
}

// The album groups and display lines for g.rows. A pack's `by` format groups runs of two or more
// tracks whose formatted text matches instead of albums (app_groups.cpp, BuildRows).
void BuildLines() {
    g_groups.clear();
    g_lines.clear();
    if (folderSelIdentity && folderSelIdentity != L.expandedFolder) ClearFolderSelection();
    // -2 is a folder line. group identifies its playlist and part is the occurrence (-1 heading,
    // -2 an album header inside an expanded folder, >= 0 a folder track).
    bool expandedStillVisible = false;
    if (SpotifyMode()) ClearFolderSelection();
    for (int i : FolderRows(g.playlists)) {
        if (SpotifyMode()) break;
        if (i == g.active) continue;
        auto& pl = g.playlists[i];
        if (!pl.identity) pl.identity = g_nextPlaylistIdentity++;
        g_lines.push_back({-2, i, -1});
        if (L.expandedFolder != pl.identity) continue;
        expandedStillVisible = true;
        PruneFolderSelection(i);
        const int n = (int)pl.items.size();
        for (int j = 0; j < n;) {
            if (!g_lib.Contains(pl.items[j])) {
                g_lines.push_back({-2, i, j});
                ++j;
                continue;
            }
            const Track& first = g_lib[pl.items[j]];
            int k = j + 1;
            if (first.album)
                while (k < n && g_lib.Contains(pl.items[k]) && SameAlbum(first, g_lib[pl.items[k]])) ++k;
            const int run = k - j;
            if (first.album && run >= 2) {
                g_lines.push_back({-2, i, -2, j, run});
                for (int m = j; m < k; ++m) g_lines.push_back({-2, i, m, j, run});
                j = k;
            } else {
                g_lines.push_back({-2, i, j});
                ++j;
            }
        }
    }
    if (!expandedStillVisible) ClearFolderSelection();
    g_lineOfRow.assign(g.rows.size(), 0);
    bool grouping = g.settings.groupAlbums && !g.playlists.empty() && SortKeepsAlbums(Active().sortColumn);
    int n = (int)g.rows.size();
    const PackGroups* look = grouping ? GroupLook() : nullptr;
    std::vector<std::wstring> keys;
    if (look && !look->by.empty())
        for (int p = 0; p < n; ++p) keys.push_back(FormatTitle(look->by, Lookup(g.rows[p], false)));
    for (int p = 0; p < n;) {
        const Track& first = g_lib[g.rows[p]];
        int q = p + 1;
        if (!keys.empty())
            while (q < n && keys[q] == keys[p]) ++q;
        else if (grouping && first.album)
            while (q < n && SameAlbum(first, g_lib[g.rows[q]])) ++q;
        bool collapsed = false;
        if (q - p >= 2) {
            Group gr;
            gr.first = p;
            gr.count = q - p;
            gr.album = first.album;
            gr.artist = first.albumArtist;
            gr.date = first.date;
            bool oneArtist = true;
            uint64_t discMask = 0;
            uint16_t maxDisc = 1;
            bool multiTotal = false;
            for (int k = p; k < q; ++k) {
                const Track& t = g_lib[g.rows[k]];
                gr.seconds += t.Duration();
                oneArtist &= t.artist == first.artist;
                if (!gr.date) gr.date = t.date;
                const uint16_t d = EffectiveDisc(t);
                if (d > maxDisc) maxDisc = d;
                if (d >= 1 && d <= 64) discMask |= 1ull << (d - 1);
                if (t.discTotal > 1) multiTotal = true;
            }
            unsigned distinctDiscs = 0;
            for (uint64_t m = discMask; m; m &= m - 1) ++distinctDiscs;
            if (maxDisc > 64) distinctDiscs = std::max<unsigned>(distinctDiscs, 2u);
            gr.discCount = (uint16_t)std::max<unsigned>(1u, distinctDiscs);
            gr.multiDisc = distinctDiscs > 1 || multiTotal;
            if (!gr.artist) gr.artist = oneArtist ? first.artist : 0;
            gr.collapseKey = MakeCollapseKey(gr, !keys.empty() ? &keys[p] : nullptr);
            gr.collapsed = g.settings.theme != ThemeMode::Foobar && g.settings.collapsedGroups.count(gr.collapseKey) != 0;
            collapsed = gr.collapsed;
            int k = (int)g_groups.size();
            g_groups.push_back(gr);
            g_lines.push_back({-1, k, 0});
            g_lines.push_back({-1, k, 1});
        }
        for (int k = p; k < q; ++k) {
            g_lineOfRow[k] = collapsed ? (int)g_lines.size() - 2 : (int)g_lines.size();
            if (!collapsed) g_lines.push_back({k, q - p >= 2 ? (int)g_groups.size() - 1 : -1, 0});
        }
        p = q;
    }
}

std::wstring GroupHeaderText(const std::wstring& format, const Group& gr) {
    FieldLookup track = Lookup(g.rows[gr.first], false);
    return FormatTitle(format, [&](const std::wstring& name, std::wstring& out) {
        if (name == L"group_tracks") out = std::to_wstring(gr.count);
        else if (name == L"group_length") out = FormatDuration(gr.seconds);
        else return track(name, out);
        return true;
    });
}

// What a grouped track's cell leaves to its header: the album, and the artist and year that match.
bool GroupHidesCell(const Line& line, int column) {
    if (line.group < 0) return false;
    if (const PackGroups* look = GroupLook(); look && !look->by.empty()) return false;  // not album groups
    const Group& gr = g_groups[line.group];
    const Track& t = g_lib[g.rows[line.row]];
    switch (column) {
        case 4: case 10: return true;
        case 3: return gr.artist && t.artist == gr.artist;
        case 5: return t.date == gr.date;
        default: return false;
    }
}

// How wide a track's left-aligned text in the index'th shown column (`width` wide) may run: across
// adjacent columns hidden by the album header OR genuinely empty left-aligned text cells, so long
// titles use blank Artist/Album/Year columns instead of clipping early.
float CellTextWidth(const Line& line, size_t index, float width) {
    const auto& types = ActiveColumnTypes();
    TrackId id = line.row >= 0 && line.row < (int)g.rows.size() ? g.rows[line.row] : kNone;
    for (size_t k = index + 1; k < types.size(); ++k) {
        int c = types[k];
        if (c <= 0 || c == ui::kColRating || c == ui::kColMood || c == ui::kColFavorite || c == ui::kColCover) break;
        bool blank = GroupHidesCell(line, c);
        if (!blank && g.settings.titleSpill) {
            if (ColumnAt(c).align != ui::kAlignLeft || id == kNone || !g_lib.Contains(id)) break;
            blank = Cell(id, c).empty();
        }
        if (!blank) break;
        width += ColumnWidth(c);
    }
    return width;
}

int FolderSelectionIndex() {
    if (!folderSelIdentity) return -1;
    for (int i = 0; i < (int)g.playlists.size(); ++i)
        if (g.playlists[i].identity == folderSelIdentity) return g.playlists[i].Folder() ? i : -1;
    return -1;
}

bool FolderSelectionActive() {
    const int idx = FolderSelectionIndex();
    return idx >= 0 && folderSelIdentity == L.expandedFolder && !folderSel.empty();
}

int FolderIndexByIdentity(uint64_t identity) {
    if (!identity) return -1;
    for (int i = 0; i < (int)g.playlists.size(); ++i)
        if (g.playlists[i].identity == identity) return i;
    return -1;
}

void ClearFolderSelection() {
    if (folderSel.empty() && !folderSelIdentity && folderAnchor < 0) return;
    folderSel.clear();
    folderSelIdentity = 0;
    folderAnchor = -1;
    g.redraw = true;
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

std::vector<TrackId> FolderSelectedTracks(int folderIdx) {
    std::vector<TrackId> ids;
    if (folderIdx < 0 || folderIdx >= (int)g.playlists.size()) return ids;
    const auto& pl = g.playlists[folderIdx];
    for (int idx : SortedFolderSelection(folderIdx))
        if (idx >= 0 && idx < (int)pl.items.size() && g_lib.Contains(pl.items[idx])) ids.push_back(pl.items[idx]);
    return ids;
}

void RemoveFolderItems(int folderIdx, const std::vector<int>& indices, const wchar_t* label) {
    if (folderIdx < 0 || folderIdx >= (int)g.playlists.size() || indices.empty()) return;
    Playlist& pl = g.playlists[folderIdx];
    std::vector<TrackId> before = pl.items;
    std::vector<char> remove(before.size(), 0);
    for (int idx : indices)
        if (idx >= 0 && idx < (int)remove.size()) remove[(size_t)idx] = 1;
    std::vector<TrackId> kept;
    kept.reserve(before.size());
    for (size_t i = 0; i < before.size(); ++i)
        if (!remove[i]) kept.push_back(before[i]);
    if (kept.size() == before.size()) {
        ClearFolderSelection();
        return;
    }
    pl.items = std::move(kept);
    RecordPlaylistEdit(pl, std::move(before), label);
    g.libraryDirty = true;
    ClearFolderSelection();
    if (folderIdx == g.active || g.active == 0) RebuildRows();
    else BuildLines();
    ClampScroll();
    g.redraw = true;
}

void MoveFolderBlock(int folderIdx, const std::vector<int>& indices, int targetPos) {
    if (folderIdx < 0 || folderIdx >= (int)g.playlists.size() || indices.empty()) return;
    Playlist& pl = g.playlists[folderIdx];
    std::vector<int> sorted = indices;
    std::sort(sorted.begin(), sorted.end());
    sorted.erase(std::unique(sorted.begin(), sorted.end()), sorted.end());
    targetPos = std::clamp(targetPos, 0, (int)pl.items.size());
    std::vector<uint8_t> picked(pl.items.size(), 0);
    for (int idx : sorted)
        if (idx >= 0 && idx < (int)pl.items.size()) picked[(size_t)idx] = 1;
    std::vector<TrackId> block, rest;
    std::vector<int> blockOld, restOld;
    int beforeTarget = 0;
    for (int i = 0; i < (int)pl.items.size(); ++i) {
        if (picked[(size_t)i]) {
            block.push_back(pl.items[(size_t)i]);
            blockOld.push_back(i);
            if (i < targetPos) ++beforeTarget;
        } else {
            rest.push_back(pl.items[(size_t)i]);
            restOld.push_back(i);
        }
    }
    if (block.empty()) return;
    const int insertAt = std::clamp(targetPos - beforeTarget, 0, (int)rest.size());
    std::vector<TrackId> next = rest;
    next.insert(next.begin() + insertAt, block.begin(), block.end());
    if (next == pl.items) return;
    std::vector<TrackId> before = std::move(pl.items);
    pl.items = std::move(next);
    RecordPlaylistEdit(pl, std::move(before), L"reorder");
    folderSelIdentity = pl.identity;
    folderSel.clear();
    for (int k = 0; k < (int)block.size(); ++k) folderSel.insert(insertAt + k);
    folderAnchor = insertAt;
    g.libraryDirty = true;
    BuildLines();
    ClampScroll();
    g.redraw = true;
}

bool MoveFolderItemsToFolder(int sourceIdx, const std::vector<int>& indices, int targetIdx) {
    if (sourceIdx < 0 || sourceIdx >= (int)g.playlists.size() || targetIdx < 0 || targetIdx >= (int)g.playlists.size() ||
        sourceIdx == targetIdx || !g.playlists[sourceIdx].Folder() || !g.playlists[targetIdx].Folder() ||
        indices.empty())
        return false;
    const auto& source = g.playlists[sourceIdx];
    std::vector<TrackId> ids;
    std::vector<int> validIndices;
    for (int idx : indices)
        if (idx >= 0 && idx < (int)source.items.size()) {
            validIndices.push_back(idx);
            if (g_lib.Contains(source.items[(size_t)idx])) ids.push_back(source.items[(size_t)idx]);
        }
    if (ids.empty()) return false;
    RemoveFolderItems(sourceIdx, validIndices, L"move");
    Playlist& target = g.playlists[targetIdx];
    std::vector<TrackId> toAdd = ids;
    std::unordered_set<TrackId> seen(target.items.begin(), target.items.end());
    std::erase_if(toAdd, [&](TrackId id) { return !seen.insert(id).second; });
    if (!toAdd.empty()) {
        std::vector<TrackId> before = target.items;
        target.items.insert(target.items.end(), toAdd.begin(), toAdd.end());
        RecordPlaylistEdit(target, std::move(before), L"add");
    }
    g.libraryDirty = true;
    if (targetIdx == g.active || g.active == 0) RebuildRows();
    else BuildLines();
    ClampScroll();
    g.redraw = true;
    ShowMessage(L"Moved to " + target.name + L".");
    return true;
}

bool RemoveSelectedFolderItems() {
    const int folder = FolderSelectionIndex();
    if (folder < 0 || !FolderSelectionActive()) return false;
    auto indices = SortedFolderSelection(folder);
    if (indices.empty()) return false;
    const std::wstring name = g.playlists[folder].name;
    RemoveFolderItems(folder, indices);
    RefreshNext();
    ShowMessage(L"Removed from " + name + L".");
    return true;
}

std::vector<TrackId> SelectedTracks() {
    if (FolderSelectionActive()) {
        const int folder = FolderSelectionIndex();
        auto ids = FolderSelectedTracks(folder);
        if (!ids.empty()) return ids;
    }
    std::vector<TrackId> ids;
    for (size_t i = 0; i < g.rows.size(); ++i)
        if (g.selected[i]) ids.push_back(g.rows[i]);
    return ids;
}

void SelectOnly(int row) {
    std::fill(g.selected.begin(), g.selected.end(), 0);
    if (row >= 0 && row < (int)g.selected.size()) g.selected[row] = 1;
    g.focus = g.anchor = row;
}

void SelectRange(int from, int to) {
    std::fill(g.selected.begin(), g.selected.end(), 0);
    if (from > to) std::swap(from, to);
    for (int i = std::max(0, from); i <= to && i < (int)g.selected.size(); ++i) g.selected[i] = 1;
}

void MoveFocus(int row, bool extend) {
    if (g.rows.empty()) return;
    row = std::clamp(row, 0, (int)g.rows.size() - 1);
    if (extend) {
        if (g.anchor < 0) g.anchor = std::max(g.focus, 0);
        SelectRange(g.anchor, row);
        g.focus = row;
    } else {
        SelectOnly(row);
    }
    EnsureVisible(row);
}

void AcceptInbox(const std::vector<TrackId>& ids) {
    std::vector<TrackId> accepted;
    for (TrackId id : ids) {
        if (!g_lib.Contains(id) || !(g_lib[id].flags & Track::kInbox)) continue;
        g_lib[id].flags &= ~Track::kInbox;
        accepted.push_back(id);
    }
    if (accepted.empty()) return;
    AnnouncePoints(AwardLibraryAdds(accepted));
    g_lib.Touch();
    g.libraryDirty = true;
    UpdateInboxTab();
    RebuildRows();
    ShowMessage(L"Added " + std::to_wstring(accepted.size()) +
                (accepted.size() == 1 ? L" track" : L" tracks") + L" to the library.");
}

void SetRating(const std::vector<TrackId>& ids, uint8_t rating) {
    if (ids.empty()) return;
    for (TrackId id : ids) if (g_lib.Contains(id)) g_lib[id].rating = rating;
    PlaySfx(rating ? Sfx::Rate : Sfx::Unrate, rating / 10);
    g_lib.Touch();
    g.libraryDirty = true;
    RebuildRows();
}

// A favorite is a heart the user chose, not a rating: pressing Favorite on a selection that is
// entirely favorited clears them, otherwise it hearts them all, so one key both goes both ways.
void ToggleFavorites(const std::vector<TrackId>& ids) {
    if (ids.empty()) return;
    bool all = true;
    for (TrackId id : ids) all = all && g_lib.Contains(id) && g_lib.Favorite(id);
    for (TrackId id : ids) {
        if (!g_lib.Contains(id)) continue;
        if (!all && IsDiscoverPreview(id)) DiscoverKeepTrack(id);
        g_lib.SetFavorite(id, !all);
    }
    PlaySfx(all ? Sfx::Unrate : Sfx::Sparkle, 0);
    g_lib.Touch();
    g.libraryDirty = true;
    RebuildRows();
}

namespace {

// Always play after pairs two tracks: with two selected, the second always plays after the first;
// with one, it always plays after the track playing now (as on Windows).
std::pair<TrackId, TrackId> FollowUpPairFor(const std::vector<TrackId>& selected) {
    if (!g.settings.followUps) return {kNone, kNone};
    if (selected.size() == 2 && selected[0] != selected[1]) return {selected[0], selected[1]};
    if (selected.size() == 1 && g.playing != kNone && g.playing != selected[0] && !RadioPlaying())
        return {g.playing, selected[0]};
    return {kNone, kNone};
}

// A title for a menu label or message: quoted and kept short.
std::wstring QuotedTitle(TrackId id) {
    if (!g_lib.Contains(id)) return {};
    std::wstring s = TrackTitle(id);
    if (s.size() > 40) s = s.substr(0, 39) + L"\x2026";
    return L"\x201C" + s + L"\x201D";
}

}  // namespace

void AppendFollowUpItems(std::vector<MenuItem>& items, const std::vector<TrackId>& selected) {
    auto [from, to] = FollowUpPairFor(selected);
    if (from != kNone) {
        bool on = g_lib.FollowUp(from) == to;
        items.push_back(Item(selected.size() == 2 ? std::string("Always play the second after the first")
                                                  : "Always play after " + Utf8(QuotedTitle(from)), kFollowUp, {}, on));
    }
    if (g.settings.followUps && selected.size() == 1) {
        TrackId after = g_lib.FollowUp(selected[0]);
        if (g_lib.Contains(after) && !(from == selected[0] && to == after))
            items.push_back(Item("Don't always play " + Utf8(QuotedTitle(after)) + " after this", kFollowUpClear));
    }
}

void ApplyFollowUp(bool clear) {
    const auto selected = SelectedTracks();
    std::wstring message;
    if (clear) {
        if (selected.size() != 1 || !g_lib.Contains(g_lib.FollowUp(selected[0]))) return;
        message = QuotedTitle(g_lib.FollowUp(selected[0])) + L" no longer always plays after " + QuotedTitle(selected[0]) + L".";
        g_lib.SetFollowUp(selected[0], kNone);
    } else {
        auto [from, to] = FollowUpPairFor(selected);
        if (from == kNone) return;
        bool on = g_lib.FollowUp(from) == to;
        g_lib.SetFollowUp(from, on ? kNone : to);
        message = QuotedTitle(to) + (on ? L" no longer always plays after " : L" will always play after ") + QuotedTitle(from) + L".";
    }
    g.libraryDirty = true;
    RefreshNext();
    ShowMessage(message);
    g.redraw = true;
}

void ExcludeFromLibrary(const std::vector<TrackId>& ids) {
    if (ids.empty()) return;
    g_exclude.ids = ids;
    g_exclude.open = true;
    g.redraw = true;
}

void ConfirmExclude(bool confirm) {
    g_exclude.open = false;
    auto ids = std::move(g_exclude.ids);
    if (!confirm) return;
    for (TrackId id : ids) if (g_lib.Contains(id) && (g_lib[id].flags & (Track::kInLibrary | Track::kInbox)))
        g_lib[id].flags = (uint16_t)((g_lib[id].flags | Track::kExcluded) &
                                    ~(Track::kInLibrary | Track::kInbox | Track::kSteamDuplicate));
    g_lib.Touch();
    g.libraryDirty = true;
    UpdateInboxTab();
    RebuildRows();
    if (g_recent.open) RefreshRecentAdditions();
    ShowMessage(L"Removed from the library. The files were kept.");
}

size_t RemoveOccurrences(const std::vector<char>& remove, int index, const wchar_t* what) {
    if (index < 0) index = g.active;
    if (index < 0 || index >= (int)g.playlists.size() || !g.playlists[index].Editable()) return 0;
    auto& playlist = g.playlists[index];
    auto& items = playlist.items;
    if (remove.size() != items.size()) return 0;
    std::vector<size_t> mapping(items.size(), SIZE_MAX);
    std::vector<TrackId> kept;
    kept.reserve(items.size());
    for (size_t i = 0; i < items.size(); ++i) {
        if (remove[i]) continue;
        mapping[i] = kept.size();
        kept.push_back(items[i]);
    }
    size_t removed = items.size() - kept.size();
    if (!removed) return 0;
    items.swap(kept);
    RecordPlaylistEdit(playlist, std::move(kept), what);
    if (playlist.kind == PlaylistKind::NowPlaying) RemapNowPlaying(mapping);
    g.libraryDirty = true;
    if (index == g.active) {
        g.rows.clear(); g.rowItems.clear(); g.selected.clear(); g.focus = g.anchor = -1;
        RebuildRows();
    }
    return removed;
}

void RemoveFromPlaylist(bool all, bool keepSelected) {
    if (!Active().Editable()) return;
    std::vector<char> remove(Active().items.size(), (all || keepSelected) ? 1 : 0);
    bool anySelected = false;
    for (size_t i = 0; i < g.selected.size() && i < g.rowItems.size(); ++i)
        if (g.selected[i] && g.rowItems[i] < remove.size()) {
            anySelected = true;
            if (!all) remove[g.rowItems[i]] = keepSelected ? 0 : 1;
        }
    if (keepSelected && !anySelected) return;
    RemoveOccurrences(remove, -1, all ? L"clear" : keepSelected ? L"keep only selected" : L"remove");
}

void RemoveDuplicateTracks() {
    if (!Active().Editable()) return;
    std::unordered_set<TrackId> seen;
    std::vector<char> remove(Active().items.size(), 0);
    for (size_t i = 0; i < remove.size(); ++i) remove[i] = !seen.insert(Active().items[i]).second;
    size_t count = RemoveOccurrences(remove, -1, L"remove duplicates");
    ShowMessage(L"Removed " + std::to_wstring(count) + L" duplicate(s).");
}

int UndoTargetPlaylist(bool redo) {
    auto has = [&](const Playlist& pl) {
        return pl.Editable() && !(redo ? pl.history.redo : pl.history.undo).empty();
    };
    if (has(Active())) return g.active;
    if (g.active != 0) return -1;
    int best = -1;
    uint64_t bestWhen = 0;
    for (int i = 0; i < (int)g.playlists.size(); ++i) {
        if (!g.playlists[i].Folder() || !has(g.playlists[i])) continue;
        uint64_t when = (redo ? g.playlists[i].history.redo : g.playlists[i].history.undo).back().when;
        if (when >= bestWhen) { bestWhen = when; best = i; }
    }
    return best;
}

bool CanStepPlaylistEdit(bool redo, std::wstring* description, uint64_t* when) {
    int target = UndoTargetPlaylist(redo);
    if (target < 0) return false;
    const auto& stack = redo ? g.playlists[target].history.redo : g.playlists[target].history.undo;
    if (when) *when = stack.back().when;
    if (description) *description = (redo ? L"Redo " : L"Undo ") + stack.back().what;
    return true;
}

// Puts the active playlist (or the latest edited folder while viewing Library) back as it was
// before or after its last change; Now Playing's position follows its track into the restored list.
void StepPlaylistEdit(bool redo) {
    int target = UndoTargetPlaylist(redo);
    if (target < 0) return;
    std::wstring description;
    CanStepPlaylistEdit(redo, &description);
    Playlist& pl = g.playlists[target];
    std::vector<uint32_t> mapping;
    if (!(redo ? RedoPlaylistEdit(pl, mapping) : UndoPlaylistEdit(pl, mapping))) return;
    if (pl.kind == PlaylistKind::NowPlaying) {
        std::vector<size_t> moved(mapping.size());
        for (size_t i = 0; i < mapping.size(); ++i) moved[i] = mapping[i] == UINT32_MAX ? SIZE_MAX : mapping[i];
        RemapNowPlaying(moved);
    }
    g.libraryDirty = true;
    g.rows.clear(); g.rowItems.clear(); g.selected.clear(); g.focus = g.anchor = -1;
    RebuildRows();
    ShowMessage(description + L".");
}

void UndoLatest() {
    uint64_t tagTime = NewestTagEditTime();
    uint64_t migTime = NewestMigrationTime();
    uint64_t plTime = 0;
    CanStepPlaylistEdit(false, nullptr, &plTime);
    if (migTime && migTime >= plTime && migTime >= tagTime)
        UndoLastMigration();
    else if (plTime && plTime >= tagTime)
        StepPlaylistEdit(false);
    else
        UndoLastTagEdit();
}

void CheckDeadItems() {
    if (!Active().Editable() || g_playlistFileBusy || g_playlistImport) return;
    if (!Active().identity) Active().identity = g_nextPlaylistIdentity++;
    auto request = std::make_unique<PlaylistFile>();
    request->checkDead = true;
    request->target = Active().identity;
    request->snapshot = Active().items;
    std::unordered_set<TrackId> seen;
    for (TrackId id : request->snapshot)
        if (g_lib.Contains(id) && seen.insert(id).second) request->checkedPaths.push_back({id, g_lib.Path(id)});
    OnPlaylistFile(0, (LPARAM)request.release());
}

void AddSteamSoundtracks() {
    if (g_playlistFileBusy || g_playlistImport) return;
    auto request = std::make_unique<PlaylistFile>();
    request->findSteam = true;
    request->watchedFolders = g.settings.folders;
    request->steamSoundEffects = g.settings.steamSoundEffects;
    request->steamSongs = SnapshotSteamSongs(g_lib);
    OnPlaylistFile(0, (LPARAM)request.release());
}

std::vector<std::wstring> NewSteamFolders(const std::vector<std::wstring>& folders, const std::atomic<bool>& cancel,
                                        const std::vector<std::wstring>* discovered, bool soundEffects) {
    auto roots = discovered ? *discovered : FindSteamMusicFolders(&cancel, soundEffects);
    std::vector<std::wstring> watched, result;
    for (const auto& folder : folders) {
        if (cancel) return {};
        char* resolved = realpath(compat::Narrow(folder.c_str()).c_str(), nullptr);
        watched.push_back(resolved ? compat::Widen(resolved) : folder);
        std::free(resolved);
    }
    for (const auto& root : roots) {
        if (cancel) return {};
        bool covered = std::any_of(watched.begin(), watched.end(), [&](const auto& folder) {
            return root == folder || (!folder.empty() && root.size() > folder.size() &&
                   root.compare(0, folder.size(), folder) == 0 &&
                   (root[folder.size()] == L'/' || folder.back() == L'/'));
        });
        if (!covered) result.push_back(root);
    }
    return result;
}

void RevealPlaying() {
    int np = NowPlayingIndex();
    if (g.playing == kNone || np < 0) return;
    if (g.active != np) SetActiveTab(np);
    int heard = HeardIndex();
    if (heard < 0) return;
    for (size_t i = 0; i < g.rowItems.size(); ++i)
        if (g.rowItems[i] == (size_t)heard) { MoveFocus((int)i, false); break; }
}

void UpdateInboxTab() {
    size_t count = 0;
    for (TrackId id = 0; id < (TrackId)g_lib.Count(); ++id)
        if ((g_lib[id].flags & (Track::kInbox | Track::kMissing)) == Track::kInbox) ++count;
    auto it = std::find_if(g.playlists.begin(), g.playlists.end(), [](const Playlist& p) { return p.kind == PlaylistKind::Inbox; });
    int index = it == g.playlists.end() ? -1 : (int)(it - g.playlists.begin());
    if (count && index < 0) {
        CloseMenus();
        index = std::min(1, (int)g.playlists.size());
        g.playlists.insert(g.playlists.begin() + index, Playlist{L"Inbox", {}, PlaylistKind::Inbox});
        if (g.active >= index) ++g.active;
        if (g_renameIndex >= index) ++g_renameIndex;
        for (auto& closed : g_closedPlaylists) if (closed.index >= index) ++closed.index;
        g.libraryDirty = true;
    } else if (!count && index >= 0 && index != g.active) {
        CloseMenus();
        g.playlists.erase(g.playlists.begin() + index);
        if (g.active > index) --g.active;
        if (g_renameIndex > index) --g_renameIndex;
        for (auto& closed : g_closedPlaylists) if (closed.index > index) --closed.index;
        g.libraryDirty = true;
        index = -1;
    }
    if (index >= 0) g.playlists[index].name = count ? L"Inbox (" + std::to_wstring(count) + L")" : L"Inbox";
    g.redraw = true;
}

void InvalidateCellCache() {
    g_cells.clear();
    g_cellsRevision = g_lib.Revision();
}

void ReleaseUiCaches() {
    decltype(g_cells)().swap(g_cells);  // with its buckets: up to 20,000 cells after a long scroll
    ReleaseTextCaches();
    ReleaseIdleCoverFade();
    // Album covers kept for scrolling back (TrimThumbs keeps up to 4 MiB): only the ones the last
    // frame drew stay, so the window looks the same, and the rest decode again if scrolled to.
    for (auto it = g_thumbs.begin(); it != g_thumbs.end();) {
        if (!it->second.done || it->second.used >= g_frame) { ++it; continue; }
        if (it->second.texture) SDL_DestroyTexture(it->second.texture);
        g_thumbBytes -= it->second.bytes;
        it = g_thumbs.erase(it);
    }
}

// The playing track, when Now Playing lists only its album (as app_playlists.cpp on Windows): Now
// Playing is open, the track has an album tag, no search is typed and Preferences leaves it on.
// kNone otherwise, and the whole list shows. Linux always plays from Now Playing.
TrackId NowPlayingAlbumTrack() {
    if (!g.settings.npAlbumOnly || AlternateMode() || InternetRadio().active || g.playing == kNone ||
        g.playing >= g_lib.Count() || g.playlists.empty())
        return kNone;
    if (Active().kind != PlaylistKind::NowPlaying || !g.search.empty()) return kNone;
    return AlbumHasCompany(g.playing, Active().items) ? g.playing : kNone;
}

TrackId g_npAlbumTrack = kNone;  // the track whose album the rows were narrowed to

void FollowNowPlayingAlbum() {
    TrackId want = NowPlayingAlbumTrack(), shown = g_npAlbumTrack;
    bool same = want == shown ||
        (want != kNone && shown != kNone && shown < g_lib.Count() && SameAlbum(g_lib[want], g_lib[shown]));
    if (!same) RebuildRows();
    else g_npAlbumTrack = want;
}

TrackId g_npCompleted = kNone;  // the track whose album Now Playing last gained in full; a new snapshot clears it

// Now Playing is about to list the playing album, but a list playback started from (Top rated, say) holds
// only some of its tracks: the rest of the album joins it, right behind the playing track so it plays
// next (as app_playlists.cpp on Windows). Once per album, so a removed track doesn't come straight back.
static void CompleteNowPlayingAlbum() {
    TrackId playing = NowPlayingAlbumTrack();
    if (playing == kNone) return;
    if (g_npCompleted != kNone && g_npCompleted < g_lib.Count() && SameAlbum(g_lib[g_npCompleted], g_lib[playing])) return;
    g_npCompleted = playing;
    Playlist& pl = Active();
    std::vector<uint32_t> mapping;
    if (CompleteAlbumInList(pl.items, playing, HeardIndex(), mapping) == 0) return;
    std::vector<size_t> moved(mapping.begin(), mapping.end());
    RemapNowPlaying(moved);
    for (size_t& item : g.rowItems) item = item < moved.size() ? moved[item] : item;
    g.libraryDirty = true;
}

void RebuildRows() {
    g_lastClickLine = -1;  // A different song can now occupy the same line.
    if (g.playlists.empty()) return;
    g.active = std::clamp(g.active, 0, (int)g.playlists.size() - 1);
    CompleteNowPlayingAlbum();
    Playlist& pl = Active();
    std::vector<TrackId> source = PlaylistTracks(pl);
    if (pl.kind == PlaylistKind::Library && !AlternateMode()) FilterLibraryTracks(source);  // the column browser, before the search
    if (pl.kind == PlaylistKind::Library) FilterAlternateLibraryTracks(source);
    // Use the Windows search matcher, including containing-folder paths and quoted phrases.
    const auto words = FilterWords(AlternateMode() ? std::wstring{} : g.search);
    if (pl.kind == PlaylistKind::Library && !AlternateMode() && !CanvasActive() && words.empty()) {
        std::unordered_set<TrackId> foldered;
        for (const auto& folder : g.playlists)
            if (folder.Folder()) foldered.insert(folder.items.begin(), folder.items.end());
        if (!foldered.empty())
            std::erase_if(source, [&](TrackId id) { return foldered.count(id) != 0; });
    }
    g_sourceCount = source.size();
    TrackMatcher matcher(g_lib, words);
    std::vector<size_t> occurrences;
    occurrences.reserve(source.size());
    g_npAlbumTrack = NowPlayingAlbumTrack();
    const Track* album = g_npAlbumTrack != kNone ? &g_lib[g_npAlbumTrack] : nullptr;
    for (size_t i = 0; i < source.size(); ++i)
        if (source[i] < g_lib.Count() && (!album || SameAlbum(g_lib[source[i]], *album)) && matcher.Matches(source[i]))
            occurrences.push_back(i);
    // A column's sort: its sort format compared naturally (ui_spec.h, as on Windows).
    // Album-grouping columns keep each album's tracks ascending by disc/track even on descending sort.
    if (pl.sortColumn == 15) {
        std::vector<uint32_t> albumAdded(occurrences.size()), slots, order(occurrences.size());
        slots.reserve(occurrences.size());
        for (uint32_t i = 0; i < (uint32_t)occurrences.size(); ++i) {
            const Track& t = g_lib[source[occurrences[i]]];
            albumAdded[i] = t.added;
            order[i] = i;
            if (t.album) slots.push_back(i);
        }
        std::sort(slots.begin(), slots.end(), [&](uint32_t a, uint32_t b) {
            const Track &ta = g_lib[source[occurrences[a]]], &tb = g_lib[source[occurrences[b]]];
            if (ta.album != tb.album) return ta.album < tb.album;
            const bool ha = ta.albumArtist != 0, hb = tb.albumArtist != 0;
            if (ha != hb) return ha < hb;
            return (ha ? ta.albumArtist : ta.dir) < (hb ? tb.albumArtist : tb.dir);
        });
        for (size_t i = 0; i < slots.size();) {
            const Track& first = g_lib[source[occurrences[slots[i]]]];
            uint32_t newest = first.added;
            size_t j = i + 1;
            while (j < slots.size() && SameAlbum(first, g_lib[source[occurrences[slots[j]]]])) {
                if (g_lib[source[occurrences[slots[j]]]].added > newest) newest = g_lib[source[occurrences[slots[j]]]].added;
                ++j;
            }
            for (size_t k = i; k < j; ++k) albumAdded[slots[k]] = newest;
            i = j;
        }
        bool asc = pl.sortAscending;
        std::stable_sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
            if (albumAdded[a] != albumAdded[b]) return asc ? albumAdded[a] < albumAdded[b] : albumAdded[a] > albumAdded[b];
            const Track &ta = g_lib[source[occurrences[a]]], &tb = g_lib[source[occurrences[b]]];
            const bool aa = ta.album != 0, ab = tb.album != 0;
            if (aa != ab) return aa > ab;
            if (aa) {
                if (ta.album != tb.album) return ta.album < tb.album;
                const bool ha = ta.albumArtist != 0, hb = tb.albumArtist != 0;
                if (ha != hb) return ha < hb;
                const auto oa = ha ? ta.albumArtist : ta.dir, ob = hb ? tb.albumArtist : tb.dir;
                if (oa != ob) return oa < ob;
                return CompareTrackInAlbum(source[occurrences[a]], source[occurrences[b]]);
            }
            return false;
        });
        std::vector<size_t> sorted;
        sorted.reserve(order.size());
        for (uint32_t i : order) sorted.push_back(occurrences[i]);
        occurrences.swap(sorted);
    } else if (pl.sortColumn > 0 && pl.sortColumn < ColumnTotal()) {
        const wchar_t* groupFmt = GroupSortFormat(pl.sortColumn);
        const wchar_t* format = groupFmt ? groupFmt : ColumnAt(pl.sortColumn).sort;
        std::unordered_map<TrackId, std::wstring> keys;
        for (size_t i : occurrences) keys.emplace(source[i], FormatTitle(format, Lookup(source[i], false)));
        bool asc = pl.sortAscending;
        std::stable_sort(occurrences.begin(), occurrences.end(), [&](size_t a, size_t b) {
            int r = CompareNatural(keys[source[a]], keys[source[b]]);
            if (r != 0) return asc ? r < 0 : r > 0;
            if (groupFmt) return CompareTrackInAlbum(source[a], source[b]);
            return false;
        });
    }
    // Editable playlists distinguish duplicate occurrences; library views use track IDs.
    std::vector<size_t> sel;
    bool editable = pl.Editable() && g.rowItems.size() == g.rows.size();
    if (g.selected.size() == g.rows.size())
        for (size_t i = 0; i < g.rows.size(); ++i)
            if (g.selected[i]) sel.push_back(editable ? g.rowItems[i] : g.rows[i]);
    size_t focusKey = g.focus >= 0 && g.focus < (int)g.rows.size() ?
                      (editable ? g.rowItems[g.focus] : g.rows[g.focus]) : SIZE_MAX;
    std::sort(sel.begin(), sel.end());
    g.rows.clear();
    g.rows.reserve(occurrences.size());
    for (size_t i : occurrences) g.rows.push_back(source[i]);
    g.rowItems.swap(occurrences);
    g.selected.assign(g.rows.size(), 0);
    g.focus = -1;
    for (size_t i = 0; i < g.rows.size(); ++i) {
        size_t key = pl.Editable() ? g.rowItems[i] : g.rows[i];
        if (std::binary_search(sel.begin(), sel.end(), key)) g.selected[i] = 1;
        if (key == focusKey && g.focus < 0) g.focus = (int)i;
    }
    if (g.anchor >= (int)g.rows.size()) g.anchor = -1;
    BuildLines();
    CanvasRebuild();
    g.rowsRevision = g_lib.Revision();
    g_lastRebuild = SDL_GetTicks();
    OnlineSearchViewUpdated();
    ClampScroll();
    g.redraw = true;
}

void SetActiveTab(int tab) {
    if (tab < 0 || tab >= (int)g.playlists.size()) return;
    LeaveRadio();
    LeaveOnlineBrowse();
    LeaveShelf();
    bool leavingInbox = !g.playlists.empty() && Active().kind == PlaylistKind::Inbox && tab != g.active;
    if (g_drag == Drag::Tracks) SDL_CaptureMouse(false);
    if (g_drag == Drag::Tracks) g_drag = Drag::None;
    g_trackDrag = {};
    EndRename(true);
    g.active = tab;
    if (Active().kind == PlaylistKind::Auto) {  // the shared auto-playlist tab now shows this one
        if (!Active().identity) Active().identity = g_nextPlaylistIdentity++;
        g_autoTabShown = Active().identity;
    }
    if (leavingInbox) UpdateInboxTab();
    g.selected.clear();
    g.rows.clear();
    g.rowItems.clear();
    g.focus = g.anchor = -1;
    g.scroll = 0;
    RebuildRows();
    if (Active().kind == PlaylistKind::NowPlaying) {
        int at = g.playing != kNone ? HeardIndex() : g.queuePos;
        if (at >= 0)
            for (size_t i = 0; i < g.rowItems.size(); ++i)
                if (g.rowItems[i] == (size_t)at) { EnsureVisible((int)i); break; }
    }
}

}  // namespace lx
