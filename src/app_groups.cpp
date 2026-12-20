// Album group headers in the track lists.
//
// Consecutive tracks of one album (two or more) get a two-row header: a small cover, the album,
// and its artist, year, track count and length. The tracks under it leave out what the header
// already says (album, album artist, and the artist and year when they match), so a 14-track
// album reads as 14 titles instead of 14 copies of the same artist and album.
//
// List rows are g.view positions with each group's two header rows in front of its first track.
// Nothing is stored per track: a row is mapped through the (sorted) groups by binary search.
#include "app.h"
#include "app_apollo.h"
#include "app_packs.h"
#include "app_foobar.h"
#include "thumbs.h"

namespace app {

namespace {

// Small covers for the headers, drawn with GDI; decoded and cached on disk by ThumbLoader.
struct CoverCache {
    struct Entry {
        ArtImage image;
        uint64_t used = 0;
    };
    ThumbLoader loader;
    bool started = false;
    std::unordered_map<uint64_t, Entry> images;  // key ^ size
    uint64_t useTick = 0;
    size_t bytes = 0;
};
CoverCache& Covers() {
    static CoverCache c;
    return c;
}
constexpr size_t kMaxCovers = 192;
constexpr size_t kMaxCoverBytes = 8u << 20;

void TrimCovers(size_t budget) {
    auto& c = Covers();
    while (!c.images.empty() && (c.images.size() > ViewMemoryBudget(kMaxCovers) || c.bytes > budget)) {
        auto victim = c.images.begin();
        for (auto it = std::next(victim); it != c.images.end(); ++it)
            if (it->second.used < victim->second.used) victim = it;
        c.bytes -= victim->second.image.pixels.capacity() * sizeof(uint32_t);
        c.images.erase(victim);
    }
}

bool SortKeepsAlbums(int column) {
    // #, Artist, Album, Year, Album artist, Disc, Date added: sorting by these keeps an album's tracks together.
    return column <= 0 || column == 1 || column == 3 || column == 4 || column == 5 || column == 10 || column == 13 || column == 15;
}

// Index of the last group whose header starts at or before `row`, or -1.
int GroupAtRow(int row) {
    auto it = std::upper_bound(g.groups.begin(), g.groups.end(), (uint32_t)row,
                               [](uint32_t r, const TrackGroup& gr) { return r < gr.firstRow; });
    return (int)(it - g.groups.begin()) - 1;
}

// The header cover for `gr`, or nullptr while it is still decoding (the loader posts
// WM_APP_GROUP_ART when a request completes). Keyed by path + file time + size, kept in an LRU.
const ArtImage* Cover(const TrackGroup& gr, int size) {
    // While the mini player is the only visible window its covers are not drawn here. If the main
    // window is shown too (tray menu), keep loading them for its album canvas.
    if (MiniPlayerWindow() && !IsWindowVisible(g.hwnd)) return nullptr;
    auto& c = Covers();
    if (!c.started) {
        c.loader.Start(g.hwnd, WM_APP_GROUP_ART, LocalCacheDir(L"thumbs"),1, ReducedMemoryMode());
        c.started = true;
    }
    TrackId id = Active().items[g.view[gr.firstView]];
    if (const AlbumGroup* group = AlbumGroupForTrack(id); group && group->artTrack != kInvalidTrack && g_lib.Contains(group->artTrack))
        id = group->artTrack;
    uint64_t base = ThumbLoader::Key(g_lib.Path(id), g_lib[id].fileTime);
    auto it = c.images.find(base ^ (uint64_t)size);
    if (it != c.images.end()) {
        it->second.used = ++c.useTick;
        return &it->second.image;
    }
    c.loader.Request(base, g_lib.Path(id), size);
    return nullptr;
}

// Reuses `out`. A header used to build a fresh string for the album, artist and year on every paint.
void AssignPool(std::wstring& out, StringPool::Handle h) {
    if (!h) {
        out.clear();
        return;
    }
    const std::string_view utf8 = g_lib.View(h);
    if (utf8.empty()) {
        out.clear();
        return;
    }
    if (out.capacity() < utf8.size()) out.reserve(utf8.size());
    out.resize(utf8.size());
    const int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), (int)utf8.size(), out.data(), (int)out.size());
    if (n <= 0) out.clear();
    else out.resize((size_t)n);
}

void DrawText1(HDC dc, const std::wstring& s, RECT r, HFONT font, COLORREF color, UINT flags) {
    HGDIOBJ old = SelectObject(dc, font);
    SetTextColor(dc, color);
    DrawTextW(dc, s.c_str(), (int)s.size(), &r, flags | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
    SelectObject(dc, old);
}

}  // namespace

bool GroupingActive() {
    if (CanvasActive() || !SortKeepsAlbums(g.sortColumn)) return false;
    return (g.groupAlbums || FoobarMode()) && !ApolloMode();  // foobar2000 always groups its playlists; Apollo never
}

// Header rows in front of each group's tracks: two (cover, album, artist line), or the foobar2000
// theme's one-line "Artist - [Year] Album".
int HeaderRows() { return FoobarMode() ? 1 : 2; }

namespace {

int g_hoverGroup = -1;
bool g_hoverGroupBtn = false;

uint32_t GroupSpan(const TrackGroup& gr) {
    return (uint32_t)HeaderRows() + (gr.collapsed ? 0 : gr.count + gr.pad);
}

uint64_t HashBytes(std::string_view s, uint64_t h = 14695981039346656037ull) {
    for (unsigned char c : s) {
        h ^= c;
        h *= 1099511628211ull;
    }
    return h;
}

uint64_t HashGroupKey(const std::wstring& s) {
    uint64_t h = 14695981039346656037ull;
    for (wchar_t ch : s) {
        h ^= (uint64_t)ch;
        h *= 1099511628211ull;
    }
    return h ? h : 1;
}

uint64_t MakeCollapseKey(const TrackGroup& gr, const std::wstring* customKey) {
    if (customKey && !customKey->empty()) return HashGroupKey(*customKey);
    uint64_t h = HashBytes(g_lib.View(gr.album));
    h ^= 0xff;
    h *= 1099511628211ull;
    h = HashBytes(g_lib.View(gr.artist), h);
    return h ? h : 1;
}

void SaveCollapsedGroups() {
    if (g.collapsedGroups.empty()) {
        IniWrite(L"Window", L"CollapsedAlbums", L"");
        return;
    }
    std::vector<uint64_t> keys(g.collapsedGroups.begin(), g.collapsedGroups.end());
    std::sort(keys.begin(), keys.end());
    std::wstring out;
    wchar_t buf[20];
    for (size_t i = 0; i < keys.size(); ++i) {
        if (i) out += L',';
        swprintf_s(buf, L"%llx", (unsigned long long)keys[i]);
        out += buf;
    }
    IniWrite(L"Window", L"CollapsedAlbums", out);
}

void RepaintGroupHeader(int group) {
    if (!g.list || group < 0 || group >= (int)g.groups.size()) return;
    int first = (int)g.groups[group].firstRow, h = HeaderRows();
    for (int r = 0; r < h; ++r) {
        RECT rc{};
        if (ListView_GetItemRect(g.list, first + r, &rc, LVIR_BOUNDS)) InvalidateRect(g.list, &rc, FALSE);
    }
}

// Computes the cover rect, optional hover toggle button rect, and text start x for a 2-row header.
void GroupHeaderLayout(const RECT& all, int h, bool showToggle, RECT* outCover, RECT* outBtn, int* outX) {
    int size = 2 * h - S(8);
    const PackGroups* look = PackGroupLook();
    RECT cover{all.left + S(8), all.top + S(5), all.left + S(8) + size, all.top + S(5) + size};
    if (look && !look->cover) cover.right = cover.left - S(10);
    int x = cover.right + S(10);
    RECT btn{};
    if (showToggle) {
        int btnSize = std::min(S(18), std::max(S(12), 2 * h - S(10)));
        int btnLeft = (look && !look->cover) ? all.left + S(6) : cover.right + S(6);
        int btnTop = all.top + (2 * h - btnSize) / 2;
        btn = {btnLeft, btnTop, btnLeft + btnSize, btnTop + btnSize};
        x = btn.right + S(6);
    }
    if (outCover) *outCover = cover;
    if (outBtn) *outBtn = btn;
    if (outX) *outX = x;
}

bool SameFoobarGroup(const Track& a, const Track& b) {
    if (!a.album || !b.album) return !a.album && !b.album;  // untagged runs share one "? - ?" group
    return SameAlbum(a, b);
}

}  // namespace

// Rebuilds g.groups from the current sorted/filtered view. Runs after any change that can join or
// break an album run; groups store firstView/firstRow and are found by binary search thereafter.
// Default look: albums of two or more tracks. foobar2000: every run, singles and untagged tracks
// too, each padded with empty rows so its tracks are at least as tall as its cover. A pack's `by`
// format groups runs of two or more tracks whose formatted text matches instead.
static int folderLines;

void BuildRows() {
    folderLines = BuildFolderLines();
    g.groups.clear();
    g_hoverGroup = -1;
    g_hoverGroupBtn = false;
    if (!GroupingActive() || g.playlists.empty()) return;
    const auto& items = Active().items;
    bool foobar = FoobarMode();
    uint32_t n = (uint32_t)g.view.size(), nextRow = folderLines, prevViewEnd = 0, coverRows = foobar ? FoobarCoverRows() : 0;
    const PackGroups* look = foobar ? nullptr : PackGroupLook();
    std::vector<std::wstring> keys;
    if (look && !look->by.empty())
        for (uint32_t p = 0; p < n; ++p) keys.push_back(FormatTitle(look->by, Lookup(items[g.view[p]], false)));
    for (uint32_t p = 0; p < n;) {
        const Track& first = g_lib[items[g.view[p]]];
        uint32_t q = p + 1;
        if (!keys.empty())
            while (q < n && keys[q] == keys[p]) ++q;
        else if (foobar)
            while (q < n && SameFoobarGroup(first, g_lib[items[g.view[q]]])) ++q;
        else if (first.album)
            while (q < n && SameAlbum(first, g_lib[items[g.view[q]]])) ++q;
        if (foobar || ((first.album || !keys.empty()) && q - p >= 2)) {
            TrackGroup gr{p, q - p, nextRow + (p - prevViewEnd)};
            gr.album = first.album;
            gr.artist = first.albumArtist;
            gr.date = first.date;
            if (foobar) gr.pad = coverRows > gr.count ? coverRows - gr.count : 0;
            bool oneArtist = true;
            uint64_t discMask = 0;
            uint16_t maxDisc = 1;
            bool multiTotal = false;
            for (uint32_t k = p; k < q; ++k) {
                const Track& t = g_lib[items[g.view[k]]];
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
            gr.collapsed = !foobar && g.collapsedGroups.count(gr.collapseKey) != 0;
            nextRow = gr.firstRow + GroupSpan(gr);
            prevViewEnd = q;
            g.groups.push_back(gr);
        }
        p = q;
    }
}

int RowCount() {
    if (g.groups.empty()) return folderLines + (int)g.view.size();
    const TrackGroup& last = g.groups.back();
    return (int)(last.firstRow + GroupSpan(last) + (g.view.size() - last.firstView - last.count));
}

// The view position of a list row; header and pad rows give -1, or with `closest` the group's first
// (header) or last (pad) track.
static int ViewPosAt(int row, bool closest) {
    if (row < folderLines || row >= RowCount()) return -1;
    int k = GroupAtRow(row);
    if (k < 0) return row - folderLines;
    const TrackGroup& gr = g.groups[k];
    int local = row - (int)gr.firstRow, h = HeaderRows();
    if (local < h) return closest ? (int)gr.firstView : -1;
    local -= h;
    uint32_t vis = gr.collapsed ? 0 : gr.count;
    if (local < (int)vis) return (int)gr.firstView + local;
    local -= (int)vis;
    uint32_t pad = gr.collapsed ? 0 : gr.pad;
    if (local < (int)pad) return closest ? (int)(gr.firstView + gr.count) - 1 : -1;
    return (int)(gr.firstView + gr.count) + local - (int)pad;
}

int ViewPosOfRow(int row) { return ViewPosAt(row, false); }
int ViewPosNear(int row) { return ViewPosAt(row, true); }

int RowOfViewPos(int pos) {
    if (pos < 0 || pos >= (int)g.view.size()) return -1;
    auto it = std::upper_bound(g.groups.begin(), g.groups.end(), (uint32_t)pos,
                               [](uint32_t p, const TrackGroup& gr) { return p < gr.firstView; });
    if (it == g.groups.begin()) return pos + folderLines;
    const TrackGroup& gr = *(it - 1);
    int h = HeaderRows(), into = pos - (int)gr.firstView;
    if (into < (int)gr.count) return gr.collapsed ? (int)gr.firstRow : (int)gr.firstRow + h + into;
    return (int)(gr.firstRow + GroupSpan(gr)) + into - (int)gr.count;
}

int HeaderGroupOfRow(int row) {
    int k = GroupAtRow(row);
    return k >= 0 && row >= 0 && (uint32_t)row < g.groups[k].firstRow + HeaderRows() ? k : -1;
}

// The group whose header, tracks or pad rows include `row`, or -1.
int GroupOfRow(int row) {
    int k = GroupAtRow(row);
    return k >= 0 && row >= 0 && (uint32_t)row < g.groups[k].firstRow + GroupSpan(g.groups[k]) ? k : -1;
}

const TrackGroup* GroupOfViewPos(int pos) {
    auto it = std::upper_bound(g.groups.begin(), g.groups.end(), (uint32_t)pos,
                               [](uint32_t p, const TrackGroup& gr) { return p < gr.firstView; });
    if (it == g.groups.begin()) return nullptr;
    const TrackGroup& gr = *(it - 1);
    return (uint32_t)pos < gr.firstView + gr.count ? &gr : nullptr;
}

TrackId RowTrack(int row) {
    int p = ViewPosOfRow(row);
    return p < 0 ? kNone : Active().items[g.view[p]];
}

// What a grouped track's cell leaves to its header. The foobar2000 theme's columns already say
// only what the header doesn't.
bool GroupHidesCell(int pos, int column, TrackId id) {
    if (FoobarMode()) return false;
    if (const PackGroups* look = PackGroupLook(); look && !look->by.empty()) return false;  // not album groups
    const TrackGroup* gr = GroupOfViewPos(pos);
    if (!gr) return false;
    const Track& t = g_lib[id];
    switch (column) {
        case 4: case 10: return true;                // Album, Album artist
        case 3: return gr->artist && t.artist == gr->artist;
        case 5: return t.date == gr->date;          // Year
        default: return false;
    }
}

void SelectGroup(int group, bool add) {
    if (group < 0 || group >= (int)g.groups.size()) return;
    const TrackGroup& gr = g.groups[group];
    if (!add) ClearSelection();
    if (gr.collapsed) {
        ListView_SetItemState(g.list, gr.firstRow, LVIS_FOCUSED, LVIS_FOCUSED);
        g.statsDirty = true;
        return;
    }
    int h = HeaderRows(), first = (int)gr.firstRow + h;
    for (int r = first; r < first + (int)gr.count; ++r) ListView_SetItemState(g.list, r, LVIS_SELECTED, LVIS_SELECTED);
    for (int r = 0; r < h; ++r) ListView_SetItemState(g.list, gr.firstRow + r, 0, LVIS_SELECTED);
    ListView_SetItemState(g.list, first, LVIS_FOCUSED, LVIS_FOCUSED);
    g.statsDirty = true;
}

void ToggleGroupCollapse(int group) {
    if (group < 0 || group >= (int)g.groups.size() || FoobarMode()) return;
    const uint64_t key = g.groups[group].collapseKey;
    const bool wasCollapsed = g.groups[group].collapsed;
    if (wasCollapsed) g.collapsedGroups.erase(key);
    else g.collapsedGroups.insert(key);
    SaveCollapsedGroups();
    if (!g.list) {
        BuildRows();
        return;
    }
    std::vector<int> selView;
    for (int r = ListView_GetNextItem(g.list, -1, LVNI_SELECTED); r >= 0;
         r = ListView_GetNextItem(g.list, r, LVNI_SELECTED)) {
        if (int pos = ViewPosOfRow(r); pos >= 0) selView.push_back(pos);
    }
    ListView_SetItemState(g.list, -1, 0, LVIS_SELECTED);
    BuildRows();
    ListView_SetItemCountEx(g.list, RowCount(), LVSICF_NOSCROLL);
    for (int pos : selView) {
        const TrackGroup* gr = GroupOfViewPos(pos);
        if (gr && gr->collapsed) continue;
        if (int row = RowOfViewPos(pos); row >= 0) ListView_SetItemState(g.list, row, LVIS_SELECTED, LVIS_SELECTED);
    }
    InvalidateRect(g.list, nullptr, FALSE);
    g.statsDirty = true;
}

namespace {

RECT GroupHeaderBounds(int group) {
    if (!g.list || FoobarMode() || group < 0 || group >= (int)g.groups.size()) return {};
    RECT r0{}, client{};
    if (!ListView_GetItemRect(g.list, (int)g.groups[group].firstRow, &r0, LVIR_BOUNDS)) return {};
    GetClientRect(g.list, &client);
    int h = r0.bottom - r0.top;
    if (h <= 0) return {};
    return {r0.left, r0.top, std::min(r0.right, client.right), r0.top + 2 * h};
}

}  // namespace

RECT GroupToggleRect(int group) {
    RECT all = GroupHeaderBounds(group);
    if (IsRectEmpty(&all)) return {};
    RECT btn{};
    GroupHeaderLayout(all, (all.bottom - all.top) / 2, true, nullptr, &btn, nullptr);
    return btn;
}

RECT GroupCoverRect(int group) {
    RECT all = GroupHeaderBounds(group);
    if (IsRectEmpty(&all)) return {};
    RECT cover{};
    GroupHeaderLayout(all, (all.bottom - all.top) / 2, true, &cover, nullptr, nullptr);
    return cover.right > cover.left ? cover : RECT{};
}

void SetGroupHover(int group, bool overBtn) {
    if (FoobarMode()) {
        group = -1;
        overBtn = false;
    }
    if (group == g_hoverGroup && overBtn == g_hoverGroupBtn) return;
    int oldGroup = g_hoverGroup;
    g_hoverGroup = group;
    g_hoverGroupBtn = overBtn;
    if (oldGroup >= 0) RepaintGroupHeader(oldGroup);
    if (group >= 0 && group != oldGroup) RepaintGroupHeader(group);
}

// The cover for a group (see Cover), for the foobar2000 theme's cover column.
const ArtImage* GroupCover(const TrackGroup& gr, int size) { return Cover(gr, size); }

namespace {

// A pack's header line: its format over the group's first track, with %group_tracks% and
// %group_length% for the group itself.
std::wstring PackHeaderText(const std::wstring& format, const TrackGroup& gr) {
    FieldLookup track = Lookup(Active().items[g.view[gr.firstView]], false);
    return FormatTitle(format, [&](const std::wstring& name, std::wstring& out) {
        if (name == L"group_tracks") out = std::to_wstring(gr.count);
        else if (name == L"group_length") out = FormatDuration(gr.seconds);
        else return track(name, out);
        return true;
    });
}

}  // namespace

// Draws one of a header's two rows. `rc` is the row; each row paints its own half of the header
// (the cover is clipped to the row), so partial repaints line up.
void DrawGroupRow(HDC dc, int row, RECT rc) {
    int k = HeaderGroupOfRow(row);
    if (k < 0) return;
    if (FoobarMode()) return DrawFoobarHeader(dc, k, rc);
    const TrackGroup& gr = g.groups[k];
    int part = row - (int)gr.firstRow, h = rc.bottom - rc.top;
    RECT client;
    GetClientRect(g.list, &client);
    RECT all{rc.left, rc.top - part * h, std::min(rc.right, client.right), rc.top - part * h + 2 * h};
    int save = SaveDC(dc);
    IntersectClipRect(dc, rc.left, rc.top, rc.right, rc.bottom);
    FillSolid(dc, rc, WindowBg());
    DrawListAtmosphere(dc, rc, WindowBg());
    if (part == 0 && gr.firstRow > 0) FillSolid(dc, {all.left, all.top, all.right, all.top + 1}, Ref(P().border));
    int size = 2 * h - S(8);
    const PackGroups* look = PackGroupLook();
    bool showToggle = k == g_hoverGroup;
    RECT cover{}, btn{};
    int x = 0;
    GroupHeaderLayout(all, h, showToggle, &cover, &btn, &x);
    static std::wstring album, artist, year, stats, line2text, edition;
    AssignPool(album, gr.album);
    // The cover fills its square; an album without art gets its own tile, and one still decoding a
    // plain one, so the tile's color doesn't flash before the art.
    if (!look || look->cover) {
        const ArtImage* art = Cover(gr, size);
        if (art && !art->Empty()) DrawCoverArt(dc, cover, *art);
        else if (art) DrawCoverPlaceholder(dc, cover, album);
        else FillSolid(dc, cover, Ref(P().surface2));
        DrawCoverFrame(dc, cover);
    }
    if (showToggle) {
        COLORREF fill = g_hoverGroupBtn ? Ref(P().surface2) : WindowBg();
        COLORREF border = g_hoverGroupBtn ? Ref(P().border) : Ref(P().surface2);
        HPEN pen = CreatePen(PS_SOLID, 1, border);
        HBRUSH brush = CreateSolidBrush(fill);
        HGDIOBJ oldPen = SelectObject(dc, pen);
        HGDIOBJ oldBrush = SelectObject(dc, brush);
        RoundRect(dc, btn.left, btn.top, btn.right, btn.bottom, S(4), S(4));
        COLORREF iconCol = g_hoverGroupBtn ? TextColor() : SubColor();
        HPEN triPen = CreatePen(PS_SOLID, 1, iconCol);
        HBRUSH triBrush = CreateSolidBrush(iconCol);
        SelectObject(dc, triPen);
        SelectObject(dc, triBrush);
        int cx = (btn.left + btn.right) / 2, cy = (btn.top + btn.bottom) / 2;
        int d = std::max(S(3), 2), d2 = std::max(S(2), 1);
        POINT tri[3];
        if (gr.collapsed) {
            tri[0] = {cx - d2, cy - d};
            tri[1] = {cx - d2, cy + d};
            tri[2] = {cx + d, cy};
        } else {
            tri[0] = {cx - d, cy - d2};
            tri[1] = {cx + d, cy - d2};
            tri[2] = {cx, cy + d2};
        }
        Polygon(dc, tri, 3);
        SelectObject(dc, oldPen);
        SelectObject(dc, oldBrush);
        DeleteObject(triPen);
        DeleteObject(triBrush);
        DeleteObject(pen);
        DeleteObject(brush);
    }
    SetBkMode(dc, TRANSPARENT);
    // Line 1: the album, and the track count and length on the right.
    // Line 2: the artist and year. The buffers stay, so scrolling a grouped list does not allocate them.
    int right = all.right - S(10);
    if (gr.artist) AssignPool(artist, gr.artist);
    else artist.assign(L"Various artists", 15);
    AssignPool(year, gr.date);
    if (year.size() > 4) year.resize(4);
    stats.clear();
    if (gr.discCount > 1) {
        stats += std::to_wstring(gr.discCount);
        stats += L" discs  \x00B7  ";
    }
    stats += std::to_wstring(gr.count);
    stats += L" tracks  \x00B7  ";
    stats += FormatDuration(gr.seconds);
    line2text = artist;
    if (!year.empty()) {
        line2text += L"  \x00B7  ";
        line2text += year;
    }
    edition = TrackEditionLabel(Active().items[g.view[gr.firstView]]);
    if (!edition.empty()) {
        line2text += L"  \x00B7  ";
        line2text += edition;
    }
    if (look) {
        if (!look->title.empty()) {
            edition = PackHeaderText(look->title, gr);
            album.assign(edition.data(), edition.size());
        }
        if (!look->subtitle.empty()) {
            edition = PackHeaderText(look->subtitle, gr);
            line2text.assign(edition.data(), edition.size());
        }
        if (!look->right.empty()) {
            edition = PackHeaderText(look->right, gr);
            stats.assign(edition.data(), edition.size());
        }
    }
    RECT line1{x, all.top + S(3), right, all.top + h + S(1)}, line2{x, all.top + h - S(1), right, all.bottom - S(3)};
    RECT statsRect = line1;
    HGDIOBJ old = SelectObject(dc, g.font);
    SIZE ext{};
    GetTextExtentPoint32W(dc, stats.c_str(), (int)stats.size(), &ext);
    SelectObject(dc, old);
    statsRect.left = std::max(x, (int)(right - ext.cx));
    DrawText1(dc, stats, statsRect, g.font, SubColor(), DT_RIGHT);
    line1.right = statsRect.left - S(12);
    DrawText1(dc, album, line1, g.fontBold, TextColor(), DT_LEFT);
    DrawText1(dc, line2text, line2, g.font, SubColor(), DT_LEFT);
    RestoreDC(dc, save);
}

// UI thread: drains decoded covers from the loader, evicting the least-recently drawn past the cap,
// and repaints the list if any arrived.
void OnGroupArt() {
    auto& c = Covers();
    bool any = false;
    while (auto r = c.loader.TakeResult()) {
        if (MiniPlayerWindow() && !IsWindowVisible(g.hwnd)) continue;
        uint64_t key = r->key ^ (uint64_t)r->size;
        if (c.images.count(key)) continue;
        if (r->image.pixels.capacity() * sizeof(uint32_t) > ViewMemoryBudget(kMaxCoverBytes)) continue;
        c.bytes += r->image.pixels.capacity() * sizeof(uint32_t);
        c.images.emplace(key, CoverCache::Entry{std::move(r->image), ++c.useTick});
        TrimCovers(ViewMemoryBudget(kMaxCoverBytes));
        any = true;
    }
    if (any && g.list && !g.groups.empty()) InvalidateRect(g.list, nullptr, FALSE);
}

size_t GroupArtBytes() { return Covers().bytes; }

void ReleaseGroupArt() {
    auto& c = Covers();
    c.loader.DropPending();
    decltype(c.images)().swap(c.images);
    c.bytes = 0;
}

void StopGroupArt() {
    auto& c = Covers();
    if (c.started) c.loader.Stop();
    c.started = false;
    ReleaseGroupArt();
}

// Compact / mini memory trim: drop decoded covers and pending jobs, but leave the decode workers
// running. Stop() joins them and freezes the UI for however long the current JPEG decode takes.
void TrimGroupArt() {
    ReleaseGroupArt();
    auto& c = Covers();
    if (c.started) c.loader.SetReducedMemory(ReducedMemoryMode());
}

}  // namespace app
