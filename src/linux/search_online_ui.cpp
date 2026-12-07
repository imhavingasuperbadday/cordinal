// Unified online song search pane and dedicated Online browse tab on Linux (search_online_ui.h).
// Runs debounced intent-aware search on a cancellable worker, renders album-cover Grid/List browse
// with fullscreen expand, and frees every decoded cover texture whenever you leave or hide the tab.
#include "search_online_ui.h"
#include "shelf_ui.h"

#include "cover.h"
#include "discover_ui.h"
#include "panels.h"
#include "radio_ui.h"
#include "steam.h"
#include "text.h"
#include "ui_internal.h"
#include "webfetch.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <memory>
#include <thread>

namespace lx {
namespace {

constexpr size_t kMaxInlineRows = 15;
constexpr size_t kMaxSearchResults = 48;
constexpr size_t kMaxCachedCovers = 48;
constexpr size_t kCoverWorkers = 4;

enum class ResolveAction { PlayNow, PlayNext, AddToQueue, SaveToLibrary };
enum class BrowseFilter { All, Songs, Albums };

struct OnlineRow {
    online::SearchTrack track;
    bool saved = false;
    TrackId savedId = kNone;
};

struct SearchPost {
    uint64_t generation = 0;
    online::SearchReply reply;
};

struct CoverPost {
    uint64_t generation = 0;
    size_t slot = 0;
    std::string url;
    CoverImage image;
    bool ok = false;
};

struct CoverSlot {
    std::shared_ptr<online::Cancel> cancel;
    std::atomic<bool> busy{false};
    std::string inFlightUrl;
    std::thread worker;
};

struct CoverTex {
    std::string url;
    SDL_Texture* tex = nullptr;
    uint64_t used = 0;
    bool failed = false;
};

struct ResolvePost {
    uint64_t generation = 0;
    ResolveAction action = ResolveAction::PlayNow;
    bool wantSavePermanent = false;
    WebTrack track;
    std::wstring file, dir;
    bool ok = false;
    std::string error;
};

struct AlbumPost {
    uint64_t generation = 0;
    bool ok = false;
    WebFetchTrackList list;
    std::string error;
};

struct State {
    std::wstring query;
    std::vector<OnlineRow> rows;
    std::string modeLabel;
    int selected = -1;
    int scroll = 0;
    bool focused = false;
    bool searching = false;
    bool resolving = false;
    std::string statusSource;
    std::string statusNote;

    // Dedicated Online browse tab state (unloaded whenever inactive).
    bool browseOpen = false;
    bool browseTabOpen = false;
    bool browseExpanded = false;
    bool browseGrid = true;
    BrowseFilter filter = BrowseFilter::All;
    std::wstring browseQuery;
    std::wstring oldSearch;
    int browseSelected = -1;
    float browseScroll = 0;
    Rect lastBrowseRect{};

    // Bounded cover texture cache (freed immediately on Leave/Close/Trim).
    std::vector<CoverTex> covers;
    std::vector<std::string> coverQueued;
    uint64_t coverTick = 0;
    online::Generation coverGen;
    CoverSlot coverSlots[kCoverWorkers];

    online::Generation searchGen;
    std::shared_ptr<online::Cancel> searchCancel;
    std::atomic<bool> searchWorkerBusy{false};
    std::thread searchWorker;
    uint64_t debounceUntil = 0;

    online::Generation resolveGen;
    std::shared_ptr<std::atomic<bool>> resolveCancel;
    std::atomic<bool> resolveWorkerBusy{false};
    std::thread resolveWorker;
    bool hasPendingResolve = false;
    online::SearchTrack pendingTrack;
    ResolveAction pendingAction = ResolveAction::PlayNow;
    std::atomic<unsigned> previewSeq{0};

    online::Generation albumGen;
    std::shared_ptr<online::Cancel> albumCancel;
    std::atomic<bool> albumWorkerBusy{false};
    std::thread albumWorker;
    bool hasPendingAlbum = false;
    online::SearchTrack pendingAlbumTrack;

    import::OwnedIndex owned;
    uint64_t ownedRevision = UINT64_MAX;
    bool shuttingDown = false;
    online::SearchTrack menuTrack;
} s;

bool LocalSearchActive() {
    if (g.playlists.empty() || InternetRadio().active || s.browseOpen) return false;
    return online::SearchableQuery(s.query);
}

bool PromptMode() {
    return !online::Config().searchMusic && LocalSearchActive() && g.rows.empty();
}

size_t InlineVisibleCount() { return std::min(s.rows.size(), kMaxInlineRows); }

float HeaderHeight() { return LineHeight(Font::Normal) + S(8); }
float RowHeight() { return std::max(S(ui::kRow), LineHeight(Font::Normal) + S(6)); }
float BrowseHeaderHeight() { return std::max(S(34), LineHeight(Font::Bold) + S(16)); }
float BrowseChipBarHeight() { return online::Config().searchMusic ? S(32) : 0; }
float BrowseBodyTopOffset() { return BrowseHeaderHeight() + BrowseChipBarHeight(); }
float BrowseListRowHeight() { return S(48); }
float BrowseScrollbarWidth() { return S(10); }

void RemoveTree(const std::wstring& dir) {
    if (dir.empty()) return;
    std::error_code ignored;
    std::filesystem::remove_all(ToUtf8(dir), ignored);
}

bool EnsureOnlineSearchEnabled() {
    if (online::Config().searchMusic) return true;
    if (!Confirm(
            "Online search is off, so cordinal hasn't contacted anyone.\n\n"
            "When on, the words you type in search are sent to Deezer (and iTunes or YouTube if needed) "
            "to show songs not in your library.\n\nTurn online search on? It can be changed in Preferences > Online.",
            "Search online"))
        return false;
    online::Config().searchMusic = true;
    SaveSettings();
    OnlineSearchSettingChanged();
    return true;
}

void CancelSearchWorker() {
    s.debounceUntil = 0;
    s.searchGen.Next();
    if (s.searchCancel) s.searchCancel->Stop();
    s.searching = false;
}

void CancelCoverWorker() {
    s.coverGen.Next();
    for (CoverSlot& slot : s.coverSlots) {
        if (slot.cancel) {
            slot.cancel->Stop();
            slot.cancel.reset();
        }
        slot.inFlightUrl.clear();
    }
    s.coverQueued.clear();
}

void StartSearchWorker() {
    const bool active = s.browseOpen ? online::SearchableQuery(s.query) : LocalSearchActive();
    if (s.shuttingDown || !online::Config().searchMusic || !active) return;
    if (s.searchWorkerBusy.load()) {
        s.debounceUntil = SDL_GetTicks() + 60;
        return;
    }
    if (s.searchWorker.joinable()) s.searchWorker.join();
    const uint64_t gen = s.searchGen.Next();
    auto cancel = std::make_shared<online::Cancel>();
    s.searchCancel = cancel;
    s.searching = true;
    s.searchWorkerBusy = true;
    s.statusNote.clear();
    const std::string qUtf8 = online::NormalizeSearchQuery(s.query);
    import::OwnedIndex owned = OnlineSearchOwnedSnapshot();
    s.searchWorker = std::thread([gen, qUtf8, owned = std::move(owned), cancel] {
        auto* post = new SearchPost{gen, {}};
        post->reply = online::SearchTracks(qUtf8, owned, *cancel, kMaxSearchResults);
        s.searchWorkerBusy = false;
        if (!PostMessageW(nullptr, WM_APP_ONLINE_SEARCH, 0, (LPARAM)post)) delete post;
    });
    g.redraw = true;
}

void ClampPaneScroll() {
    const float bodyH = std::max(0.0f, L.online.h - HeaderHeight());
    const int contentH = (int)InlineVisibleCount() * (int)RowHeight();
    const int maxScroll = std::max(0, contentH - (int)bodyH);
    s.scroll = std::clamp(s.scroll, 0, maxScroll);
}

void EnsureRowVisible(int row) {
    const int count = (int)InlineVisibleCount();
    if (row < 0 || row >= count) return;
    const int rh = (int)RowHeight();
    const int bodyH = std::max(rh, (int)(L.online.h - HeaderHeight()));
    const int top = row * rh;
    const int bot = top + rh;
    if (top < s.scroll) s.scroll = top;
    else if (bot > s.scroll + bodyH) s.scroll = bot - bodyH;
    ClampPaneScroll();
}

void QueueOrPlayTrackId(TrackId id, ResolveAction action) {
    if (action == ResolveAction::AddToQueue) {
        QueueTracks({id}, false);
        return;
    }
    if (action == ResolveAction::PlayNext) {
        QueueTracks({id}, true);
        return;
    }
    if (RadioPlaying()) RadioCancelPlayback();
    const bool playing = g.playing != kNone || RadioPlaying();
    QueueTracks({id}, true);
    if (playing) Next();
}

void ApplyTrackMetadata(TrackId id, const WebTrack& wt, bool permanentlyInLibrary) {
    if (!g_lib.Contains(id)) return;
    Track& t = g_lib[id];
    if (!wt.title.empty()) t.title = g_lib.Intern(wt.title);
    if (!wt.artist.empty()) t.artist = g_lib.Intern(wt.artist);
    if (!wt.album.empty()) t.album = g_lib.Intern(wt.album);
    if (wt.trackNo > 0) t.trackNo = (uint16_t)std::min(wt.trackNo, 999u);
    if (wt.trackTotal > 0) t.trackTotal = (uint16_t)std::min(wt.trackTotal, 999u);
    if (wt.durationSec > 0) t.durationMs = wt.durationSec * 1000u;
    if (t.added == 0) t.added = UnixNow();
    if (permanentlyInLibrary) {
        t.flags |= Track::kInLibrary | Track::kLoaded;
        t.flags &= ~(Track::kInbox | Track::kMissing | Track::kFailed);
    } else {
        t.flags |= Track::kLoaded;
        t.flags &= ~(Track::kInLibrary | Track::kInbox | Track::kMissing | Track::kFailed);
    }
}

void MarkRowSaved(const WebTrack& wt, TrackId id) {
    for (OnlineRow& r : s.rows) {
        if (r.track.source == wt.site && r.track.id == wt.id) {
            r.saved = true;
            r.savedId = id;
        }
    }
}

void StartResolve(const online::SearchTrack& track, ResolveAction action) {
    if (s.shuttingDown) return;
    const std::wstring saveRoot = FirstSaveFolder(g.settings.folders);
    const bool wantSavePermanent =
        action == ResolveAction::SaveToLibrary || (online::Config().searchSave == 1 && !saveRoot.empty());
    if (action == ResolveAction::SaveToLibrary && saveRoot.empty()) {
        ShowMessage(L"Add a library folder outside Steam first, so the song has somewhere to stay.");
        return;
    }

    const WebTrack wt = track.ToWebTrack();
    for (const OnlineRow& r : s.rows) {
        if (r.track.source == track.source && r.track.id == track.id && r.saved && r.savedId != kNone &&
            g_lib.Contains(r.savedId)) {
            if (action != ResolveAction::SaveToLibrary) QueueOrPlayTrackId(r.savedId, action);
            else ShowMessage(L"Already in your library: " + FromUtf8(track.title) + L".");
            return;
        }
    }
    TrackId previewId = kNone;
    if (DiscoverFindPreview(wt.site, wt.id, previewId) && g_lib.Contains(previewId)) {
        if (wantSavePermanent) {
            if (DiscoverKeepTrack(previewId)) {
                MarkRowSaved(wt, previewId);
                g.redraw = true;
            }
            if (action != ResolveAction::SaveToLibrary) QueueOrPlayTrackId(previewId, action);
        } else {
            QueueOrPlayTrackId(previewId, action);
        }
        return;
    }

    if (s.resolveWorkerBusy.load()) {
        s.pendingTrack = track;
        s.pendingAction = action;
        s.hasPendingResolve = true;
        s.resolveGen.Next();
        if (s.resolveCancel) *s.resolveCancel = true;
        ShowMessage(L"Finding " + FromUtf8(track.title) + L"...");
        return;
    }
    if (s.resolveWorker.joinable()) s.resolveWorker.join();

    const uint64_t gen = s.resolveGen.Next();
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    s.resolveCancel = cancel;
    s.resolving = true;
    s.resolveWorkerBusy = true;
    s.hasPendingResolve = false;

    const std::wstring previewRoot = g.dataDir + L"/preview";
    const std::wstring targetDir = wantSavePermanent
                                       ? saveRoot
                                       : previewRoot + L"/search-" + std::to_wstring(++s.previewSeq);
    const std::wstring dataDir = wantSavePermanent ? g.dataDir : previewRoot;

    ShowMessage(action == ResolveAction::SaveToLibrary ? (L"Saving " + FromUtf8(track.title) + L"...")
                                                       : (L"Finding " + FromUtf8(track.title) + L"..."));

    s.resolveWorker = std::thread([gen, action, wantSavePermanent, wt, targetDir, dataDir, cancel] {
        auto* post = new ResolvePost{gen, action, wantSavePermanent, wt, {}, wantSavePermanent ? L"" : targetDir, false, {}};
        WebFetchRun run;
        run.libraryRoot = targetDir;
        run.dataDir = dataDir;
        run.cancel = cancel.get();
        WebFetchTrackList list;
        list.title = "Search";
        list.tracks.push_back(wt);
        list.playlist = false;
        run.importLists.push_back(std::move(list));
        std::vector<WebFetchItem> items;
        if (RunWebFetch(run, items, post->error) && !items.empty() &&
            (items.front().state == WebState::Done || items.front().state == WebState::Exists) &&
            !items.front().file.empty()) {
            post->ok = true;
            post->file = items.front().file;
        } else if (post->error.empty() && !items.empty() && !items.front().why.empty()) {
            post->error = items.front().why;
        }
        s.resolveWorkerBusy = false;
        if (!PostMessageW(nullptr, WM_APP_ONLINE_RESOLVE, 0, (LPARAM)post)) {
            if (!wantSavePermanent) RemoveTree(targetDir);
            delete post;
        }
    });
}

void StartAlbumSave(const online::SearchTrack& track) {
    if (s.shuttingDown || track.album.empty()) return;
    if (FirstSaveFolder(g.settings.folders).empty()) {
        ShowMessage(L"Add a library folder outside Steam first, so the album has somewhere to stay.");
        return;
    }
    if (s.albumWorkerBusy.load()) {
        s.pendingAlbumTrack = track;
        s.hasPendingAlbum = true;
        s.albumGen.Next();
        if (s.albumCancel) s.albumCancel->Stop();
        ShowMessage(L"Looking up album " + FromUtf8(track.album) + L"...");
        return;
    }
    if (s.albumWorker.joinable()) s.albumWorker.join();

    const uint64_t gen = s.albumGen.Next();
    auto cancel = std::make_shared<online::Cancel>();
    s.albumCancel = cancel;
    s.albumWorkerBusy = true;
    s.hasPendingAlbum = false;
    ShowMessage(L"Looking up album " + FromUtf8(track.album) + L"...");

    s.albumWorker = std::thread([gen, track, cancel] {
        auto* post = new AlbumPost{gen, false, {}, {}};
        post->ok = online::FetchSearchAlbum(track, *cancel, post->list, post->error);
        s.albumWorkerBusy = false;
        if (!PostMessageW(nullptr, WM_APP_ONLINE_RESOLVE, 1, (LPARAM)post)) delete post;
    });
}

void OpenRowContextMenu(int rowIdx, float x, float y) {
    if (rowIdx < 0 || rowIdx >= (int)s.rows.size()) return;
    s.menuTrack = s.rows[rowIdx].track;
    auto item = [](const char* label, int arg, bool enabled = true) {
        MenuItem m;
        m.label = label;
        m.action = kOnlineAction;
        m.arg = arg;
        m.enabled = enabled;
        return m;
    };
    std::vector<MenuItem> items;
    if (s.menuTrack.isAlbum) {
        items.push_back(item("Open album...", 5));
    } else {
        items = {
            item("Play now", 0),
            item("Play next", 1),
            item("Add to queue", 2),
            item("Save to library", 3, !s.rows[rowIdx].saved),
            item("Save full album to library...", 5, !s.menuTrack.album.empty()),
        };
    }
    if (!s.menuTrack.artist.empty()) {
        MenuItem sep;
        sep.separator = true;
        items.push_back(sep);
        items.push_back(item("Go to artist", 4));
    }
    g_barOpen = -1;
    OpenPopup(x, y, std::move(items));
}

Rect PromptButtonRect(const Rect& r) {
    const float w = std::min(S(136), std::max(S(90), r.w - S(24)));
    return {r.R() - w - S(12), r.y + (r.h - S(26)) / 2, w, S(26)};
}

Rect InlineFullBtnRect(const Rect& r) {
    const float w = S(72), h = std::max(S(16), HeaderHeight() - S(6));
    return {r.R() - S(8) - w, r.y + S(3), w, h};
}

Rect InlineBrowseBtnRect(const Rect& r) {
    const Rect f = InlineFullBtnRect(r);
    const float w = S(62);
    return {f.x - S(4) - w, f.y, w, f.h};
}

Rect SaveButtonRect(const Rect& rowRc) {
    const float w = S(58);
    return {rowRc.R() - w - S(10), rowRc.y + S(3), w, std::max(S(16), rowRc.h - S(6))};
}

// ---------------------------------------------------------------------------
// Browse tab helpers, filtering and lightweight background cover loader.

std::vector<int> BrowseFilteredIndices() {
    std::vector<int> out;
    out.reserve(s.rows.size());
    for (int i = 0; i < (int)s.rows.size(); ++i) {
        const bool album = s.rows[i].track.isAlbum;
        if (s.filter == BrowseFilter::Songs && album) continue;
        if (s.filter == BrowseFilter::Albums && !album) continue;
        out.push_back(i);
    }
    return out;
}

bool BrowseHasBothKinds() {
    bool song = false, album = false;
    for (const OnlineRow& r : s.rows) {
        if (r.track.isAlbum) album = true;
        else song = true;
        if (song && album) return true;
    }
    return false;
}

int BrowseColumns(float width) { return std::clamp((int)((width - S(24)) / S(172)), 1, 8); }

float BrowseCardWidth(float width, int cols) {
    const float pad = S(12), gap = S(10);
    return std::max(S(116), (width - pad * 2 - gap * (cols - 1)) / std::max(1, cols));
}

float BrowseCardHeight(float cw) {
    const float art = std::max(S(72), cw - S(16));
    return S(8) + art + S(6) + S(18) + S(16) + S(24) + S(8);
}

float BrowseMaxScroll(const Rect& r, int count) {
    const float bodyH = std::max(0.0f, r.h - BrowseBodyTopOffset());
    if (count <= 0) return 0;
    const float cwAvail = std::max(S(120), r.w - BrowseScrollbarWidth() - S(2));
    if (!s.browseGrid) return std::max(0.0f, count * BrowseListRowHeight() + S(8) - bodyH);
    const int cols = BrowseColumns(cwAvail);
    const float cw = BrowseCardWidth(cwAvail, cols);
    const float stride = BrowseCardHeight(cw) + S(10);
    const int lines = (count + cols - 1) / cols;
    return std::max(0.0f, S(12) + lines * stride - bodyH);
}

float BrowseContentWidth(const Rect& r, int count) {
    return BrowseMaxScroll(r, count) > 0 ? std::max(S(120), r.w - BrowseScrollbarWidth() - S(2)) : r.w;
}

Rect BrowseCardRect(const Rect& area, float contentW, int vi) {
    const int cols = BrowseColumns(contentW);
    const float pad = S(12), gap = S(10);
    const float cw = BrowseCardWidth(contentW, cols);
    const float ch = BrowseCardHeight(cw);
    const float x = area.x + pad + (vi % cols) * (cw + gap);
    const float y = area.y + BrowseBodyTopOffset() + S(10) + (vi / cols) * (ch + gap) - s.browseScroll;
    return {x, y, cw, ch};
}

Rect BrowseCardArtRect(const Rect& card) {
    const float side = std::max(S(72), card.w - S(16));
    return {card.x + S(8), card.y + S(8), side, side};
}

Rect BrowseCardPlayRect(const Rect& art) {
    const float sz = S(30);
    return {art.R() - sz - S(6), art.B() - sz - S(6), sz, sz};
}

Rect BrowseCardSaveRect(const Rect& card) {
    return {card.R() - S(54), card.B() - S(26), S(46), S(20)};
}

Rect BrowseListRowRect(const Rect& area, float contentW, int vi) {
    const float rh = BrowseListRowHeight();
    return {area.x, area.y + BrowseBodyTopOffset() + S(4) + vi * rh - s.browseScroll, contentW, rh};
}

Rect BrowseListSaveRect(const Rect& rr) {
    return {rr.R() - S(68), rr.y + S(11), S(56), std::max(S(18), rr.h - S(22))};
}

struct BrowseHeaderLayout {
    Rect filterAll{}, filterSongs{}, filterAlbums{};
    Rect viewToggle{}, fullToggle{};
    float titleRight = 0;
};

BrowseHeaderLayout LayoutBrowseHeader(const Rect& r) {
    BrowseHeaderLayout h;
    const float hdrH = BrowseHeaderHeight();
    const float y = r.y + S(5), bh = hdrH - S(10);
    float rx = r.R() - S(10);
    const float fullW = s.browseExpanded ? S(92) : S(76);
    h.fullToggle = {rx - fullW, y, fullW, bh};
    rx = h.fullToggle.x - S(6);
    const float viewW = S(56);
    h.viewToggle = {rx - viewW, y, viewW, bh};
    rx = h.viewToggle.x - S(10);
    if (BrowseHasBothKinds()) {
        const float wAlb = S(58), wSong = S(54), wAll = S(38);
        h.filterAlbums = {rx - wAlb, y, wAlb, bh};
        rx = h.filterAlbums.x - S(4);
        h.filterSongs = {rx - wSong, y, wSong, bh};
        rx = h.filterSongs.x - S(4);
        h.filterAll = {rx - wAll, y, wAll, bh};
        rx = h.filterAll.x - S(10);
    }
    h.titleRight = std::max(r.x + S(80), rx);
    return h;
}

std::vector<Rect> LayoutBrowseChipBar(const Rect& r) {
    std::vector<Rect> rects;
    if (!online::Config().searchMusic) return rects;
    const float barY = r.y + BrowseHeaderHeight();
    const float chipH = S(22), gapX = S(6);
    const float y = barY + (BrowseChipBarHeight() - chipH) / 2;
    const float maxX = r.R() - S(10);
    float x = r.x + S(12);
    for (const auto& chip : ui::kOnlineBrowseChips) {
        const float w = std::max(S(46), TextWidth(Font::Normal, chip.label) + S(18));
        if (x + w > maxX) break;
        rects.push_back({x, y, w, chipH});
        x += w + gapX;
    }
    return rects;
}

void DrawPill(const Rect& r, const char* label, const Palette& p, bool active, bool hot) {
    const uint32_t bg = active ? p.accent : hot ? p.hover : p.surface2;
    Fill(r, bg);
    Frame(r, active ? p.accent : p.border);
    const float tw = TextWidth(Font::Normal, label);
    DrawText(Font::Normal, label, r.x + std::max(S(4), (r.w - tw) / 2), TextY(r),
             active ? TextOn(p.accent) : p.text, r.w - S(6));
}

void KickNextCoverWorker() {
    if (s.shuttingDown || !s.browseOpen) return;
    for (size_t si = 0; si < kCoverWorkers && !s.coverQueued.empty(); ++si) {
        CoverSlot& slot = s.coverSlots[si];
        if (slot.busy.load()) continue;
        if (slot.worker.joinable()) slot.worker.join();

        std::string url;
        while (!s.coverQueued.empty()) {
            std::string cand = std::move(s.coverQueued.front());
            s.coverQueued.erase(s.coverQueued.begin());
            bool dup = false;
            for (const CoverTex& c : s.covers)
                if (c.url == cand) { dup = true; break; }
            for (const CoverSlot& other : s.coverSlots)
                if (other.busy.load() && other.inFlightUrl == cand) { dup = true; break; }
            if (!dup) {
                url = std::move(cand);
                break;
            }
        }
        if (url.empty()) break;

        const uint64_t gen = s.coverGen.Current();
        auto cancel = std::make_shared<online::Cancel>();
        slot.cancel = cancel;
        slot.inFlightUrl = url;
        slot.busy = true;
        const int decodePx = std::clamp((int)S(180), 112, 256);
        CoverSlot* slotPtr = &slot;
        slot.worker = std::thread([gen, si, url = std::move(url), decodePx, cancel, slotPtr] {
            auto* post = new CoverPost{gen, si, url, {}, false};
            if (!cancel->Stopped()) {
                const online::Reply r = online::Get(url, *cancel, 8000);
                if (!cancel->Stopped() && r.status == 200 && !r.body.empty()) {
                    post->ok = DecodeCover(r.body, decodePx, post->image) && post->image.width > 0 &&
                               post->image.height > 0 && !post->image.rgba.empty();
                }
            }
            slotPtr->busy = false;
            if (!PostMessageW(nullptr, WM_APP_ONLINE_SEARCH, 1, (LPARAM)post)) delete post;
        });
    }
}

SDL_Texture* LookupOrRequestCover(const online::SearchTrack& track) {
    if (!s.browseOpen) return nullptr;
    const std::string url = track.ThumbnailUrl();
    if (url.empty()) return nullptr;
    ++s.coverTick;
    for (CoverTex& c : s.covers) {
        if (c.url == url) {
            c.used = s.coverTick;
            return (!c.failed) ? c.tex : nullptr;
        }
    }
    for (const CoverSlot& slot : s.coverSlots)
        if (slot.busy.load() && slot.inFlightUrl == url) return nullptr;
    if (std::find(s.coverQueued.begin(), s.coverQueued.end(), url) == s.coverQueued.end() &&
        s.coverQueued.size() < 48) {
        s.coverQueued.push_back(url);
        KickNextCoverWorker();
    }
    return nullptr;
}

void DrawCoverPlaceholderRect(const Rect& art, const std::string& label, const Palette& p) {
    Fill(art, p.surface2);
    std::wstring name = FromUtf8(label), initial;
    for (wchar_t c : name) {
        if (iswalnum(c)) {
            initial.assign(1, (wchar_t)towupper(c));
            break;
        }
    }
    if (initial.empty()) initial = L"\x266B";
    DrawText(Font::Bold, Utf8(initial), art.x, TextY(art, Font::Bold), p.sub, art.w, 1);
    Frame(art, p.border);
}

void RunBrowseChip(int idx) {
    if (idx < 0 || idx >= (int)std::size(ui::kOnlineBrowseChips)) return;
    if (!EnsureOnlineSearchEnabled()) return;
    std::wstring q = FromUtf8(ui::kOnlineBrowseChips[idx].query);
    s.browseQuery = q;
    g.search = q;
    s.query = q;
    CancelSearchWorker();
    StartSearchWorker();
    g.redraw = true;
}

void EnsureBrowseVisible(int vi) {
    if (vi < 0 || s.lastBrowseRect.h <= 0) return;
    const auto filtered = BrowseFilteredIndices();
    const float cw = BrowseContentWidth(s.lastBrowseRect, (int)filtered.size());
    const Rect item = s.browseGrid ? BrowseCardRect(s.lastBrowseRect, cw, vi)
                                   : BrowseListRowRect(s.lastBrowseRect, cw, vi);
    const float topBound = s.lastBrowseRect.y + BrowseBodyTopOffset();
    if (item.y < topBound) s.browseScroll -= (topBound - item.y) + S(6);
    else if (item.B() > s.lastBrowseRect.B()) s.browseScroll += (item.B() - s.lastBrowseRect.B()) + S(6);
    s.browseScroll = std::clamp(s.browseScroll, 0.0f, BrowseMaxScroll(s.lastBrowseRect, (int)filtered.size()));
}

}  // namespace

const import::OwnedIndex& OnlineSearchOwnedSnapshot() {
    const uint64_t rev = g_lib.Revision();
    if (s.ownedRevision != rev) {
        s.owned = import::OwnedIndex{};
        for (TrackId id = 0; id < (TrackId)g_lib.Count(); ++id) {
            const Track& t = g_lib[id];
            if (!t.InLibrary() && !(t.flags & Track::kInbox)) continue;
            if (t.flags & (Track::kMissing | Track::kExcluded)) continue;
            s.owned.Add(g_lib.View(t.artist ? t.artist : t.albumArtist), g_lib.View(t.title), g_lib.Path(id));
        }
        s.ownedRevision = rev;
    }
    return s.owned;
}

bool OnlineBrowseActive() { return s.browseOpen; }
bool OnlineBrowseTabOpen() { return s.browseTabOpen; }
bool OnlineBrowseExpanded() { return s.browseOpen && s.browseExpanded; }
size_t OnlineBrowseCount() { return BrowseFilteredIndices().size(); }

void OnlineBrowseUnloadVisuals() {
    CancelCoverWorker();
    for (CoverTex& c : s.covers) {
        if (c.tex) SDL_DestroyTexture(c.tex);
    }
    s.covers.clear();
    s.covers.shrink_to_fit();
    s.coverQueued.clear();
    s.coverQueued.shrink_to_fit();
}

void OpenOnlineBrowse(bool expand) {
    LeaveRadio();
    LeaveShelf();
    s.browseTabOpen = true;
    if (expand) s.browseExpanded = true;
    if (s.browseOpen) {
        g.redraw = true;
        return;
    }
    s.oldSearch = g.search;
    if (!g.search.empty()) s.browseQuery = g.search;
    g.search = s.browseQuery;
    s.browseOpen = true;
    s.focused = false;
    if (!s.browseQuery.empty() && online::Config().searchMusic && s.query != s.browseQuery) {
        s.query = s.browseQuery;
        CancelSearchWorker();
        StartSearchWorker();
    } else if (!s.rows.empty() && s.browseSelected < 0) {
        s.browseSelected = 0;
    }
    g.redraw = true;
}

void LeaveOnlineBrowse() {
    if (!s.browseOpen) return;
    s.browseQuery = g.search;
    g.search = s.oldSearch;
    s.browseOpen = false;
    s.browseExpanded = false;
    OnlineBrowseUnloadVisuals();
    g.searchFocused = false;
    SDL_StopTextInput(g.window);
    g.redraw = true;
}

void CloseOnlineBrowse() {
    const bool wasOpen = s.browseOpen;
    s.browseTabOpen = false;
    s.browseExpanded = false;
    OnlineBrowseUnloadVisuals();
    s.browseQuery.clear();
    s.browseScroll = 0;
    s.browseSelected = -1;
    s.filter = BrowseFilter::All;
    if (wasOpen) {
        if (s.oldSearch.empty()) {
            CancelSearchWorker();
            s.rows.clear();
            s.modeLabel.clear();
            s.statusSource.clear();
            s.statusNote.clear();
            s.query.clear();
            s.owned = import::OwnedIndex{};
            s.ownedRevision = UINT64_MAX;
        }
        SetActiveTab(g.active);
    }
    g.redraw = true;
    ShowMessage(L"Online tab closed. Ctrl+Shift+B reopens it.");
}

void ToggleOnlineBrowseExpanded() {
    if (!s.browseOpen) {
        OpenOnlineBrowse(true);
        return;
    }
    s.browseExpanded = !s.browseExpanded;
    g.redraw = true;
}

void OnlineBrowseSearchChanged() {
    if (!s.browseOpen) return;
    s.browseQuery = g.search;
    OnlineSearchQueryChanged(s.browseQuery);
}

void OnlineBrowseSearchNow() {
    if (!s.browseOpen) return;
    s.browseQuery = g.search;
    if (!online::SearchableQuery(s.browseQuery)) {
        OnlineSearchQueryChanged(s.browseQuery);
        return;
    }
    if (!EnsureOnlineSearchEnabled()) return;
    if (s.query == s.browseQuery && !s.searching && !s.rows.empty()) {
        const auto filtered = BrowseFilteredIndices();
        if (!filtered.empty()) {
            const int idx = std::clamp(s.browseSelected, 0, (int)filtered.size() - 1);
            const online::SearchTrack& tr = s.rows[filtered[idx]].track;
            if (tr.isAlbum) StartAlbumSave(tr);
            else StartResolve(tr, ResolveAction::PlayNow);
            return;
        }
    }
    s.query = s.browseQuery;
    CancelSearchWorker();
    StartSearchWorker();
}

bool OnlineSearchVisible() {
    if (!LocalSearchActive()) return false;
    return online::Config().searchMusic || PromptMode();
}

float OnlineSearchWantedHeight(float availH) {
    if (!OnlineSearchVisible() || availH < S(48)) return 0;
    if (PromptMode()) return std::min(availH, S(42));
    const int wantRows = s.rows.empty() ? 2 : std::clamp((int)InlineVisibleCount(), 2, 6);
    const float wanted = HeaderHeight() + wantRows * RowHeight() + S(4);
    const float cap = std::max(HeaderHeight() + RowHeight() * 2, availH * 0.45f);
    return std::clamp(wanted, HeaderHeight() + RowHeight() * 2, std::min(availH, cap));
}

void OnlineSearchQueryChanged(const std::wstring& query) {
    if (query == s.query) return;
    s.query = query;
    s.selected = -1;
    s.browseSelected = -1;
    s.scroll = 0;
    s.browseScroll = 0;
    s.focused = false;
    CancelSearchWorker();
    const bool valid = s.browseOpen ? online::SearchableQuery(query) : LocalSearchActive();
    if (!online::Config().searchMusic || !valid) {
        s.rows.clear();
        s.modeLabel.clear();
        s.statusSource.clear();
        s.statusNote.clear();
        OnlineBrowseUnloadVisuals();
        if (query.empty()) {
            s.owned = import::OwnedIndex{};
            s.ownedRevision = UINT64_MAX;
        }
        g.redraw = true;
        return;
    }
    s.debounceUntil = SDL_GetTicks() + 400;
    s.searching = true;
    s.statusSource.clear();
    s.statusNote.clear();
    g.redraw = true;
}

void OnlineSearchViewUpdated() {
    if (s.rows.empty()) return;
    const auto& owned = OnlineSearchOwnedSnapshot();
    std::vector<online::SearchTrack> raw;
    raw.reserve(s.rows.size());
    for (const OnlineRow& r : s.rows) raw.push_back(r.track);
    online::FilterUnownedTracks(raw, owned);
    if (raw.size() > kMaxSearchResults) raw.resize(kMaxSearchResults);
    s.rows.clear();
    for (const online::SearchTrack& t : raw) s.rows.push_back({t, false, kNone});
    if (s.selected >= (int)InlineVisibleCount()) s.selected = (int)InlineVisibleCount() - 1;
    ClampPaneScroll();
}

void OnlineSearchSettingChanged() {
    if (!online::Config().searchMusic) {
        CancelSearchWorker();
        OnlineBrowseUnloadVisuals();
        s.rows.clear();
        s.modeLabel.clear();
        s.statusSource.clear();
        s.statusNote.clear();
        s.selected = -1;
        s.browseSelected = -1;
        s.focused = false;
    } else if (s.browseOpen ? online::SearchableQuery(s.browseQuery) : LocalSearchActive()) {
        s.debounceUntil = SDL_GetTicks() + 50;
        s.searching = true;
    }
    g.redraw = true;
}

void OnlineSearchTrimMemory() {
    OnlineBrowseUnloadVisuals();
    if (s.rows.empty()) {
        s.owned = import::OwnedIndex{};
        s.ownedRevision = UINT64_MAX;
    }
    online::ClearSearchCache();
}

bool OnlineSearchFocused() { return s.focused && OnlineSearchVisible() && !s.rows.empty(); }
void OnlineSearchBlur() {
    if (s.focused) {
        s.focused = false;
        g.redraw = true;
    }
}

bool OnlineSearchActivateDefault() {
    if (s.browseOpen) {
        OnlineBrowseSearchNow();
        return true;
    }
    if (!OnlineSearchVisible() || s.rows.empty()) return false;
    const int count = (int)InlineVisibleCount();
    if (s.selected < 0 || s.selected >= count) s.selected = 0;
    s.focused = true;
    EnsureRowVisible(s.selected);
    const online::SearchTrack& track = s.rows[s.selected].track;
    if (track.isAlbum) StartAlbumSave(track);
    else StartResolve(track, ResolveAction::PlayNow);
    g.redraw = true;
    return true;
}

void OnlineSearchPlay(const online::SearchTrack& track, bool next, bool queueEnd) {
    if (track.isAlbum) {
        StartAlbumSave(track);
        return;
    }
    StartResolve(track, queueEnd ? ResolveAction::AddToQueue : next ? ResolveAction::PlayNext : ResolveAction::PlayNow);
}

void OnlineSearchSave(const online::SearchTrack& track) {
    if (track.isAlbum) {
        StartAlbumSave(track);
        return;
    }
    StartResolve(track, ResolveAction::SaveToLibrary);
}

void OnlineSearchSaveAlbum(const online::SearchTrack& track) { StartAlbumSave(track); }

void OnlineSearchMenuAction(int arg) {
    switch (arg) {
        case 0: OnlineSearchPlay(s.menuTrack, false); break;
        case 1: OnlineSearchPlay(s.menuTrack, true); break;
        case 2: OnlineSearchPlay(s.menuTrack, false, true); break;
        case 3: OnlineSearchSave(s.menuTrack); break;
        case 4:
            if (!s.menuTrack.artist.empty()) OpenArtistInfoFor(s.menuTrack.artist);
            break;
        case 5: OnlineSearchSaveAlbum(s.menuTrack); break;
        default: break;
    }
}

void DrawOnlineSearch(const Rect& r, const Palette& p, float mx, float my) {
    if (r.w <= 0 || r.h <= 0) return;
    Fill(r, p.surface);
    Fill({r.x, r.y, r.w, S(1)}, p.border);

    if (PromptMode()) {
        DrawText(Font::Normal, "No songs matched in your library.", r.x + S(12), TextY(r), p.sub,
                 std::max(0.0f, r.w - S(160)));
        const Rect btn = PromptButtonRect(r);
        DrawButton(btn, "Search online...", p, true, true);
        if (btn.In(mx, my)) Frame(btn, p.text);
        return;
    }

    const float hdrH = HeaderHeight();
    const Rect hdr{r.x, r.y + S(1), r.w, hdrH - S(1)};
    Fill(hdr, p.surface2);
    Fill({r.x, r.y + hdrH - S(1), r.w, S(1)}, p.border);

    const Rect fullBtn = InlineFullBtnRect(r);
    const Rect browseBtn = InlineBrowseBtnRect(r);
    DrawPill(browseBtn, "Browse", p, false, browseBtn.In(mx, my));
    DrawPill(fullBtn, "Fullscreen", p, false, fullBtn.In(mx, my));

    std::string rightStatus;
    if (s.searching) rightStatus = "Searching online...";
    else if (!s.statusNote.empty()) rightStatus = s.statusNote;
    else if (!s.rows.empty()) rightStatus = std::to_string(s.rows.size()) + (s.rows.size() == 1 ? " result" : " results");

    const float statusRight = browseBtn.x - S(10);
    const std::string titleStr = s.modeLabel.empty() ? "Online (not in your library)"
                                                     : ("Online \xC2\xB7 " + s.modeLabel);
    const float rightW = rightStatus.empty() ? 0 : std::min((statusRight - r.x) * 0.4f, TextWidth(Font::Normal, rightStatus) + S(12));
    DrawText(Font::Bold, titleStr, r.x + S(12), TextY(hdr, Font::Bold), p.text,
             std::max(0.0f, statusRight - r.x - rightW - S(20)));
    if (!rightStatus.empty() && rightW > S(20)) {
        float rw = TextWidth(Font::Normal, rightStatus);
        DrawText(Font::Normal, rightStatus, std::max(r.x + S(12), statusRight - rw), TextY(hdr), p.sub, rightW);
    }

    const Rect body{r.x, r.y + hdrH, r.w, std::max(0.0f, r.h - hdrH)};
    if (s.rows.empty()) {
        std::string msg = s.searching ? "Looking up songs online..." : rightStatus;
        if (!msg.empty()) {
            float mw = TextWidth(Font::Normal, msg);
            DrawText(Font::Normal, msg, body.x + std::max(S(12), (body.w - mw) / 2), TextY(body), p.sub, body.w - S(24));
        }
        return;
    }

    SDL_Rect clipRect{(int)body.x, (int)body.y, (int)body.w, (int)body.h};
    SDL_SetRenderClipRect(g.renderer, &clipRect);

    const float rh = RowHeight();
    const int count = (int)InlineVisibleCount();
    const int first = std::max(0, s.scroll / (int)rh);
    const int last = std::min<int>(count, (s.scroll + (int)body.h) / (int)rh + 2);
    for (int i = first; i < last; ++i) {
        const OnlineRow& row = s.rows[i];
        const Rect rr{body.x, body.y + i * rh - (float)s.scroll, body.w, rh};
        const bool sel = i == s.selected;
        const bool hot = !sel && rr.In(mx, my);
        if (sel) Fill(rr, p.select);
        else if (hot) Fill(rr, p.hover);
        else if (i % 2) Fill(rr, Mix(p.surface, p.bg, 45));

        const uint32_t fg = sel ? p.selectText : p.text;
        const uint32_t sub = sel ? p.selectText : p.sub;
        const Rect saveRc = SaveButtonRect(rr);
        const float durW = S(46);
        const float durX = saveRc.x - durW - S(8);
        const float avail = std::max(S(60), durX - rr.x - S(20));
        const float titleW = avail * 0.42f;
        const float artistW = avail * 0.30f;
        const float albumW = std::max(S(24), avail - titleW - artistW - S(16));

        const std::string albumCol = row.track.isAlbum
            ? (row.track.trackCount > 0 ? "Album \xC2\xB7 " + std::to_string(row.track.trackCount) +
                                              (row.track.trackCount == 1 ? " track" : " tracks")
                                        : std::string("Album"))
            : row.track.album;
        DrawText(Font::Normal, row.track.title, rr.x + S(12), TextY(rr), fg, titleW - S(6));
        DrawText(Font::Normal, row.track.artist, rr.x + S(12) + titleW + S(4), TextY(rr), sub, artistW - S(6));
        DrawText(Font::Normal, albumCol, rr.x + S(12) + titleW + artistW + S(8), TextY(rr), sub, albumW - S(6));
        if (!row.track.isAlbum && row.track.durationSec > 0) {
            std::string dur = Utf8(FormatDuration((double)row.track.durationSec));
            float dw = TextWidth(Font::Normal, dur);
            DrawText(Font::Normal, dur, std::max(durX, durX + durW - dw), TextY(rr), sub, durW);
        }

        if (!row.track.isAlbum && row.saved) {
            DrawText(Font::Normal, "Saved", saveRc.x + S(8), TextY(saveRc), sub, saveRc.w - S(12));
        } else {
            const bool saveHot = saveRc.In(mx, my);
            Fill(saveRc, saveHot ? p.hover : p.surface2);
            Frame(saveRc, p.border);
            const char* btnLabel = row.track.isAlbum ? "Open" : "Save";
            float sw = TextWidth(Font::Normal, btnLabel);
            DrawText(Font::Normal, btnLabel, saveRc.x + std::max(S(4), (saveRc.w - sw) / 2), TextY(saveRc), p.text,
                     saveRc.w - S(6));
        }
    }
    SDL_SetRenderClipRect(g.renderer, nullptr);
}

bool OnlineSearchMouseDown(float x, float y, int button, int clicks) {
    if (!OnlineSearchVisible() || !L.online.In(x, y)) {
        if (s.focused) {
            s.focused = false;
            g.redraw = true;
        }
        return false;
    }
    if (PromptMode()) {
        if (button == SDL_BUTTON_LEFT && PromptButtonRect(L.online).In(x, y)) EnsureOnlineSearchEnabled();
        return true;
    }
    const float hdrH = HeaderHeight();
    if (y < L.online.y + hdrH) {
        if (button == SDL_BUTTON_LEFT) {
            if (InlineBrowseBtnRect(L.online).In(x, y)) OpenOnlineBrowse(false);
            else if (InlineFullBtnRect(L.online).In(x, y)) OpenOnlineBrowse(true);
            else if (clicks >= 2) OpenOnlineBrowse(false);
        }
        return true;
    }
    const int count = (int)InlineVisibleCount();
    const int idx = (int)((y - (L.online.y + hdrH) + (float)s.scroll) / RowHeight());
    if (idx < 0 || idx >= count) return true;

    s.selected = idx;
    s.focused = true;
    g.redraw = true;

    const Rect rr{L.online.x, L.online.y + hdrH + idx * RowHeight() - (float)s.scroll, L.online.w, RowHeight()};
    if (button == SDL_BUTTON_LEFT) {
        if (SaveButtonRect(rr).In(x, y)) {
            if (s.rows[idx].track.isAlbum) StartAlbumSave(s.rows[idx].track);
            else if (!s.rows[idx].saved) StartResolve(s.rows[idx].track, ResolveAction::SaveToLibrary);
        } else if (clicks >= 2) {
            if (s.rows[idx].track.isAlbum) StartAlbumSave(s.rows[idx].track);
            else StartResolve(s.rows[idx].track, ResolveAction::PlayNow);
        }
        return true;
    }
    if (button == SDL_BUTTON_RIGHT) {
        OpenRowContextMenu(idx, x, y);
        return true;
    }
    return true;
}

bool OnlineSearchWheel(float x, float y, float dy) {
    if (!OnlineSearchVisible() || PromptMode() || !L.online.In(x, y)) return false;
    s.scroll -= (int)std::lround(dy * RowHeight() * 2);
    ClampPaneScroll();
    g.redraw = true;
    return true;
}

bool OnlineSearchKey(const SDL_KeyboardEvent& e) {
    if (!OnlineSearchFocused() || s.rows.empty()) return false;
    const int count = (int)InlineVisibleCount();
    if (e.key == SDLK_F11) {
        OpenOnlineBrowse(true);
        return true;
    }
    if (e.key == SDLK_UP) {
        if (s.selected <= 0) {
            s.focused = false;
            g.redraw = true;
            return true;
        }
        --s.selected;
        EnsureRowVisible(s.selected);
        g.redraw = true;
        return true;
    }
    if (e.key == SDLK_DOWN) {
        s.selected = std::min(count - 1, s.selected + 1);
        EnsureRowVisible(s.selected);
        g.redraw = true;
        return true;
    }
    if (e.key == SDLK_RETURN || e.key == SDLK_KP_ENTER) {
        if (s.selected >= 0 && s.selected < count) {
            const bool shift = (e.mod & SDL_KMOD_SHIFT) != 0;
            const online::SearchTrack& track = s.rows[s.selected].track;
            if (track.isAlbum) StartAlbumSave(track);
            else StartResolve(track, shift ? ResolveAction::PlayNext : ResolveAction::PlayNow);
        }
        return true;
    }
    if (e.key == SDLK_ESCAPE) {
        s.focused = false;
        g.redraw = true;
        return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Dedicated Online browse tab drawing & input.

void DrawOnlineBrowse(const Rect& r, const Palette& p, float mx, float my) {
    s.lastBrowseRect = r;
    if (r.w <= 0 || r.h <= 0) return;
    Fill(r, p.bg);

    const float hdrH = BrowseHeaderHeight();
    const Rect hdr{r.x, r.y, r.w, hdrH};
    Fill(hdr, p.surface);
    Fill({r.x, r.y + hdrH - S(1), r.w, S(1)}, p.border);

    const BrowseHeaderLayout hl = LayoutBrowseHeader(r);
    const auto filtered = BrowseFilteredIndices();
    s.browseScroll = std::clamp(s.browseScroll, 0.0f, BrowseMaxScroll(r, (int)filtered.size()));

    std::string title = "Online browse";
    if (!s.modeLabel.empty()) title = s.modeLabel;
    else if (!s.browseQuery.empty()) title = Utf8(s.browseQuery);
    if (!filtered.empty() && !s.searching) {
        title += "  \xC2\xB7  " + std::to_string(filtered.size()) + (filtered.size() == 1 ? " result" : " results");
    } else if (s.searching) {
        title += "  \xC2\xB7  Searching...";
    }
    DrawText(Font::Bold, title, r.x + S(12), TextY(hdr, Font::Bold), p.text, std::max(0.0f, hl.titleRight - r.x - S(16)));

    if (hl.filterAll.w > 0) {
        DrawPill(hl.filterAll, "All", p, s.filter == BrowseFilter::All, hl.filterAll.In(mx, my));
        DrawPill(hl.filterSongs, "Songs", p, s.filter == BrowseFilter::Songs, hl.filterSongs.In(mx, my));
        DrawPill(hl.filterAlbums, "Albums", p, s.filter == BrowseFilter::Albums, hl.filterAlbums.In(mx, my));
    }
    DrawPill(hl.viewToggle, s.browseGrid ? "List" : "Grid", p, false, hl.viewToggle.In(mx, my));
    DrawPill(hl.fullToggle, s.browseExpanded ? "Exit full" : "Fullscreen", p, s.browseExpanded, hl.fullToggle.In(mx, my));

    if (!online::Config().searchMusic) {
        DrawText(Font::Normal, "Online search is off. Turn it on to browse songs, genres, decades and album covers.",
                 r.x + S(16), r.y + hdrH + S(24), p.sub, std::max(0.0f, r.w - S(32)));
        Rect btn{r.x + S(16), r.y + hdrH + S(58), S(168), S(28)};
        DrawPill(btn, "Turn on online search...", p, true, btn.In(mx, my));
        return;
    }

    // Always-available single-row quick-mix discovery chip bar.
    const float bodyTopY = r.y + BrowseBodyTopOffset();
    Fill({r.x, r.y + hdrH, r.w, BrowseChipBarHeight()}, p.surface);
    Fill({r.x, bodyTopY - S(1), r.w, S(1)}, p.border);
    const auto chips = LayoutBrowseChipBar(r);
    const std::string curQueryNorm = online::NormalizeSearchQuery(s.browseQuery);
    for (size_t i = 0; i < chips.size(); ++i) {
        const bool active = _stricmp(curQueryNorm.c_str(), ui::kOnlineBrowseChips[i].query) == 0;
        DrawPill(chips[i], ui::kOnlineBrowseChips[i].label, p, active, chips[i].In(mx, my));
    }

    if (s.browseQuery.empty() || (filtered.empty() && !s.searching && !online::SearchableQuery(s.browseQuery))) {
        DrawText(Font::Normal,
                 "Pick a mix above or search anything — try \"rap songs\", \"best rock music from 1980s\", "
                 "\"songs like Daft Punk\", or \"best Queen songs\".",
                 r.x + S(16), bodyTopY + S(20), p.sub, std::max(0.0f, r.w - S(32)));
        return;
    }

    if (filtered.empty()) {
        std::string msg = s.searching ? "Looking up songs online..." : (s.statusNote.empty() ? "No online matches." : s.statusNote);
        float mw = TextWidth(Font::Normal, msg);
        DrawText(Font::Normal, msg, r.x + std::max(S(16), (r.w - mw) / 2), bodyTopY + S(28), p.sub, r.w - S(32));
        return;
    }

    const float contentW = BrowseContentWidth(r, (int)filtered.size());
    const Rect body{r.x, bodyTopY, contentW, std::max(0.0f, r.B() - bodyTopY)};
    SDL_Rect clip{(int)body.x, (int)body.y, (int)body.w, (int)body.h};
    SDL_SetRenderClipRect(g.renderer, &clip);

    if (s.browseGrid) {
        for (int vi = 0; vi < (int)filtered.size(); ++vi) {
            const Rect card = BrowseCardRect(r, contentW, vi);
            if (card.B() <= body.y || card.y >= body.B()) continue;
            const OnlineRow& row = s.rows[filtered[vi]];
            const bool sel = vi == s.browseSelected;
            const bool hot = !sel && card.In(mx, my);
            Fill(card, sel ? p.select : hot ? p.hover : p.surface);
            Frame(card, sel ? p.accent : hot ? p.sub : p.border);

            const Rect art = BrowseCardArtRect(card);
            if (SDL_Texture* tex = LookupOrRequestCover(row.track)) {
                SDL_FRect dst{art.x, art.y, art.w, art.h};
                SDL_RenderTexture(g.renderer, tex, nullptr, &dst);
                Frame(art, p.border);
            } else {
                DrawCoverPlaceholderRect(art, row.track.album.empty() ? row.track.title : row.track.album, p);
            }

            if (row.track.isAlbum) {
                Rect badge{art.x + S(5), art.y + S(5), S(42), S(16)};
                Fill(badge, p.accent);
                DrawText(Font::Bold, "Album", badge.x, TextY(badge, Font::Bold), TextOn(p.accent), badge.w, 1);
            }

            if (hot || sel) {
                const Rect playRc = BrowseCardPlayRect(art);
                const bool pHot = playRc.In(mx, my);
                Fill(playRc, pHot ? p.text : p.accent);
                DrawText(Font::Bold, row.track.isAlbum ? "\xE2\x96\xB8" : "\xE2\x96\xB6", playRc.x, TextY(playRc, Font::Bold),
                         pHot ? TextOn(p.text) : TextOn(p.accent), playRc.w, 1);
            }

            const uint32_t fg = sel ? p.selectText : p.text;
            const uint32_t sub = sel ? p.selectText : p.sub;
            const float tx = card.x + S(8), tw = std::max(0.0f, card.w - S(16));
            DrawText(Font::Bold, row.track.title, tx, art.B() + S(6), fg, tw);
            DrawText(Font::Normal, row.track.artist, tx, art.B() + S(24), sub, tw);

            const Rect saveRc = BrowseCardSaveRect(card);
            std::string meta;
            if (row.track.isAlbum)
                meta = row.track.trackCount ? (std::to_string(row.track.trackCount) + " tracks") : "Album";
            else if (row.track.durationSec > 0)
                meta = Utf8(FormatDuration((double)row.track.durationSec));
            else
                meta = row.track.album;
            DrawText(Font::Normal, meta, tx, TextY(saveRc), sub, std::max(0.0f, saveRc.x - tx - S(4)));

            if (!row.track.isAlbum && row.saved) {
                DrawText(Font::Normal, "Saved", saveRc.x, TextY(saveRc), sel ? p.selectText : p.ok, saveRc.w, 1);
            } else {
                const bool sHot = saveRc.In(mx, my);
                Fill(saveRc, sHot ? p.accent : p.surface2);
                Frame(saveRc, sHot ? p.accent : p.border);
                DrawText(Font::Normal, row.track.isAlbum ? "Open" : "Save", saveRc.x, TextY(saveRc),
                         sHot ? TextOn(p.accent) : p.accent, saveRc.w, 1);
            }
        }
    } else {
        for (int vi = 0; vi < (int)filtered.size(); ++vi) {
            const Rect rr = BrowseListRowRect(r, contentW, vi);
            if (rr.B() <= body.y || rr.y >= body.B()) continue;
            const OnlineRow& row = s.rows[filtered[vi]];
            const bool sel = vi == s.browseSelected;
            const bool hot = !sel && rr.In(mx, my);
            if (sel) Fill(rr, p.select);
            else if (hot) Fill(rr, p.hover);
            else if (vi % 2) Fill(rr, Mix(p.surface, p.bg, 45));

            const float artSz = S(36);
            const Rect art{rr.x + S(10), rr.y + (rr.h - artSz) / 2, artSz, artSz};
            if (SDL_Texture* tex = LookupOrRequestCover(row.track)) {
                SDL_FRect dst{art.x, art.y, art.w, art.h};
                SDL_RenderTexture(g.renderer, tex, nullptr, &dst);
                Frame(art, p.border);
            } else {
                DrawCoverPlaceholderRect(art, row.track.album.empty() ? row.track.title : row.track.album, p);
            }

            const uint32_t fg = sel ? p.selectText : p.text;
            const uint32_t sub = sel ? p.selectText : p.sub;
            const Rect saveRc = BrowseListSaveRect(rr);
            const float durW = S(46);
            const float durX = saveRc.x - durW - S(8);
            const float x0 = art.R() + S(10);
            const float avail = std::max(S(60), durX - x0 - S(10));
            const float mainW = avail * 0.58f;
            const float albumW = std::max(S(24), avail - mainW - S(8));

            DrawText(Font::Bold, row.track.title, x0, rr.y + S(5), fg, mainW - S(6));
            DrawText(Font::Normal, row.track.artist, x0, rr.y + S(23), sub, mainW - S(6));
            const std::string albumCol = row.track.isAlbum
                ? (row.track.trackCount ? "Album \xC2\xB7 " + std::to_string(row.track.trackCount) + " tracks" : "Album")
                : row.track.album;
            DrawText(Font::Normal, albumCol, x0 + mainW, TextY(rr), sub, albumW);
            if (!row.track.isAlbum && row.track.durationSec > 0) {
                std::string dur = Utf8(FormatDuration((double)row.track.durationSec));
                float dw = TextWidth(Font::Normal, dur);
                DrawText(Font::Normal, dur, std::max(durX, durX + durW - dw), TextY(rr), sub, durW);
            }
            if (!row.track.isAlbum && row.saved) {
                DrawText(Font::Normal, "Saved", saveRc.x, TextY(saveRc), sel ? p.selectText : p.ok, saveRc.w, 1);
            } else {
                const bool sHot = saveRc.In(mx, my);
                Fill(saveRc, sHot ? p.accent : p.surface2);
                Frame(saveRc, sHot ? p.accent : p.border);
                DrawText(Font::Normal, row.track.isAlbum ? "Open" : "Save", saveRc.x, TextY(saveRc),
                         sHot ? TextOn(p.accent) : p.accent, saveRc.w, 1);
            }
        }
    }
    SDL_SetRenderClipRect(g.renderer, nullptr);

    const float maxScroll = BrowseMaxScroll(r, (int)filtered.size());
    if (maxScroll > 0) {
        const float sbW = BrowseScrollbarWidth();
        const Rect track{r.R() - sbW - S(2), bodyTopY + S(2), sbW, std::max(1.0f, r.B() - bodyTopY - S(4))};
        Fill(track, p.surface);
        const float bodyH = std::max(1.0f, r.B() - bodyTopY);
        const float thumbH = std::clamp(track.h * bodyH / (bodyH + maxScroll), S(28), track.h);
        const float thumbY = track.y + (track.h - thumbH) * (s.browseScroll / maxScroll);
        Fill({track.x + S(2), thumbY, std::max(S(4), track.w - S(4)), thumbH},
             track.In(mx, my) ? p.sub : p.border);
    }
}

bool OnlineBrowseMouseDown(float x, float y, int button, int clicks) {
    if (!s.browseOpen || !s.lastBrowseRect.In(x, y)) return false;
    const Rect r = s.lastBrowseRect;
    const float hdrH = BrowseHeaderHeight();
    if (y < r.y + hdrH) {
        if (button == SDL_BUTTON_LEFT) {
            const BrowseHeaderLayout hl = LayoutBrowseHeader(r);
            if (hl.filterAll.w > 0 && hl.filterAll.In(x, y)) s.filter = BrowseFilter::All;
            else if (hl.filterSongs.w > 0 && hl.filterSongs.In(x, y)) s.filter = BrowseFilter::Songs;
            else if (hl.filterAlbums.w > 0 && hl.filterAlbums.In(x, y)) s.filter = BrowseFilter::Albums;
            else if (hl.viewToggle.In(x, y)) s.browseGrid = !s.browseGrid;
            else if (hl.fullToggle.In(x, y) || clicks >= 2) {
                ToggleOnlineBrowseExpanded();
                return true;
            }
            s.browseScroll = 0;
            s.browseSelected = BrowseFilteredIndices().empty() ? -1 : 0;
            g.redraw = true;
        }
        return true;
    }

    if (!online::Config().searchMusic) {
        Rect btn{r.x + S(16), r.y + hdrH + S(58), S(168), S(28)};
        if (button == SDL_BUTTON_LEFT && btn.In(x, y)) EnsureOnlineSearchEnabled();
        return true;
    }

    if (button == SDL_BUTTON_LEFT) {
        const auto chips = LayoutBrowseChipBar(r);
        for (size_t i = 0; i < chips.size(); ++i) {
            if (chips[i].In(x, y)) {
                RunBrowseChip((int)i);
                return true;
            }
        }
    }

    const auto filtered = BrowseFilteredIndices();
    const float bodyTopY = r.y + BrowseBodyTopOffset();
    const float maxScroll = BrowseMaxScroll(r, (int)filtered.size());
    if (button == SDL_BUTTON_LEFT && maxScroll > 0 && x >= r.R() - BrowseScrollbarWidth() - S(4) && y >= bodyTopY) {
        const float trackH = std::max(1.0f, r.B() - bodyTopY - S(4));
        s.browseScroll = std::clamp((y - bodyTopY) / trackH * maxScroll, 0.0f, maxScroll);
        g.redraw = true;
        return true;
    }
    if (filtered.empty() || y < bodyTopY) return true;

    const float contentW = BrowseContentWidth(r, (int)filtered.size());
    int hit = -1;
    bool onSave = false, onPlay = false;
    if (s.browseGrid) {
        for (int vi = 0; vi < (int)filtered.size(); ++vi) {
            const Rect card = BrowseCardRect(r, contentW, vi);
            if (card.B() <= bodyTopY || card.y >= r.B() || !card.In(x, y)) continue;
            hit = vi;
            onSave = BrowseCardSaveRect(card).In(x, y);
            onPlay = !onSave && BrowseCardPlayRect(BrowseCardArtRect(card)).In(x, y);
            break;
        }
    } else {
        const int vi = (int)((y - (bodyTopY + S(4)) + s.browseScroll) / BrowseListRowHeight());
        if (vi >= 0 && vi < (int)filtered.size()) {
            hit = vi;
            onSave = BrowseListSaveRect(BrowseListRowRect(r, contentW, vi)).In(x, y);
        }
    }
    if (hit < 0) return true;
    s.browseSelected = hit;
    g.redraw = true;
    const OnlineRow& row = s.rows[filtered[hit]];
    if (button == SDL_BUTTON_RIGHT) {
        OpenRowContextMenu(filtered[hit], x, y);
        return true;
    }
    if (button == SDL_BUTTON_LEFT) {
        if (onSave) {
            if (row.track.isAlbum) StartAlbumSave(row.track);
            else if (!row.saved) StartResolve(row.track, ResolveAction::SaveToLibrary);
        } else if (onPlay || clicks >= 2) {
            if (row.track.isAlbum) StartAlbumSave(row.track);
            else StartResolve(row.track, ResolveAction::PlayNow);
        }
    }
    return true;
}

bool OnlineBrowseWheel(float x, float y, float dy) {
    if (!s.browseOpen || !s.lastBrowseRect.In(x, y)) return false;
    const float step = s.browseGrid ? S(90) : BrowseListRowHeight() * 2;
    const auto filtered = BrowseFilteredIndices();
    s.browseScroll = std::clamp(s.browseScroll - dy * step, 0.0f, BrowseMaxScroll(s.lastBrowseRect, (int)filtered.size()));
    g.redraw = true;
    return true;
}

bool OnlineBrowseKey(const SDL_KeyboardEvent& e) {
    if (!s.browseOpen) return false;
    if (e.key == SDLK_F11) {
        ToggleOnlineBrowseExpanded();
        return true;
    }
    if (e.key == SDLK_ESCAPE && s.browseExpanded) {
        ToggleOnlineBrowseExpanded();
        return true;
    }
    if (e.key == SDLK_SPACE) {
        TogglePause();
        return true;
    }
    const auto filtered = BrowseFilteredIndices();
    const int n = (int)filtered.size();
    if (!n) return false;
    const int cols = s.browseGrid ? BrowseColumns(s.lastBrowseRect.w) : 1;
    int next = -1;
    if (e.key == SDLK_LEFT) next = std::max(0, s.browseSelected - 1);
    else if (e.key == SDLK_RIGHT) next = std::min(n - 1, s.browseSelected + 1);
    else if (e.key == SDLK_UP) next = std::max(0, s.browseSelected - cols);
    else if (e.key == SDLK_DOWN) next = std::min(n - 1, s.browseSelected + cols);
    else if (e.key == SDLK_HOME) next = 0;
    else if (e.key == SDLK_END) next = n - 1;
    if (next >= 0) {
        s.browseSelected = next;
        EnsureBrowseVisible(s.browseSelected);
        g.redraw = true;
        return true;
    }
    const int sel = std::clamp(s.browseSelected, 0, n - 1);
    if (e.key == SDLK_RETURN || e.key == SDLK_KP_ENTER) {
        const bool shift = (e.mod & SDL_KMOD_SHIFT) != 0;
        const online::SearchTrack& tr = s.rows[filtered[sel]].track;
        if (tr.isAlbum) StartAlbumSave(tr);
        else StartResolve(tr, shift ? ResolveAction::PlayNext : ResolveAction::PlayNow);
        return true;
    }
    if (e.key == SDLK_S && !(e.mod & SDL_KMOD_CTRL)) {
        const OnlineRow& row = s.rows[filtered[sel]];
        if (row.track.isAlbum) StartAlbumSave(row.track);
        else if (!row.saved) StartResolve(row.track, ResolveAction::SaveToLibrary);
        return true;
    }
    if (e.key == SDLK_Q && (e.mod & SDL_KMOD_CTRL)) {
        const online::SearchTrack& tr = s.rows[filtered[sel]].track;
        if (!tr.isAlbum) StartResolve(tr, ResolveAction::AddToQueue);
        return true;
    }
    return false;
}

void OnlineSearchTick() {
    if (s.debounceUntil > 0 && SDL_GetTicks() >= s.debounceUntil) {
        s.debounceUntil = 0;
        StartSearchWorker();
    }
}

void OnOnlineSearchMessage(WPARAM wp, LPARAM lp) {
    if (wp == 1) {
        std::unique_ptr<CoverPost> post(reinterpret_cast<CoverPost*>(lp));
        if (post && post->slot < kCoverWorkers) s.coverSlots[post->slot].inFlightUrl.clear();
        if (!post || s.shuttingDown || !s.browseOpen || !s.coverGen.Accepts(post->generation)) return;
        if (s.covers.size() >= kMaxCachedCovers) {
            auto oldest = std::min_element(s.covers.begin(), s.covers.end(),
                                           [](const CoverTex& a, const CoverTex& b) { return a.used < b.used; });
            if (oldest != s.covers.end()) {
                if (oldest->tex) SDL_DestroyTexture(oldest->tex);
                s.covers.erase(oldest);
            }
        }
        SDL_Texture* tex = nullptr;
        if (post->ok && g.renderer) {
            tex = SDL_CreateTexture(g.renderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC,
                                    post->image.width, post->image.height);
            if (tex) {
                SDL_UpdateTexture(tex, nullptr, post->image.rgba.data(), post->image.width * 4);
                SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
            }
        }
        ++s.coverTick;
        s.covers.push_back({std::move(post->url), tex, s.coverTick, !tex});
        g.redraw = true;
        KickNextCoverWorker();
        return;
    }

    std::unique_ptr<SearchPost> post(reinterpret_cast<SearchPost*>(lp));
    if (!post || !s.searchGen.Accepts(post->generation)) return;
    s.searching = false;
    s.rows.clear();
    s.modeLabel = post->reply.modeLabel;
    s.statusSource.clear();
    s.filter = BrowseFilter::All;
    CancelCoverWorker();
    if (!post->reply.ok) {
        s.statusNote = post->reply.error.empty() ? "Online search couldn't connect." : post->reply.error;
        s.selected = -1;
        s.browseSelected = -1;
        g.redraw = true;
        return;
    }
    for (const online::SearchTrack& t : post->reply.tracks) s.rows.push_back({t, false, kNone});
    if (!s.rows.empty()) {
        const std::string& src = s.rows.front().track.source;
        s.statusSource = src == "deezer" ? "Deezer" : src == "itunes" ? "iTunes" : src == "youtube" ? "YouTube" : src;
    }
    s.statusNote = s.rows.empty() ? "No online matches." : "";
    s.selected = s.rows.empty() ? -1 : 0;
    s.browseSelected = s.rows.empty() ? -1 : 0;
    s.scroll = 0;
    s.browseScroll = 0;
    ClampPaneScroll();
    g.redraw = true;
}

void OnOnlineResolveMessage(WPARAM wp, LPARAM lp) {
    if (wp == 1) {
        std::unique_ptr<AlbumPost> post(reinterpret_cast<AlbumPost*>(lp));
        if (!post) return;
        const bool accepted = s.albumGen.Accepts(post->generation);
        if (accepted && !s.shuttingDown) {
            if (!post->ok || post->list.tracks.empty()) {
                ShowMessage(post->error.empty() ? L"Couldn't find that album's tracklist." : FromUtf8(post->error));
            } else {
                WebFetchLists({std::move(post->list)});
            }
        }
        g.redraw = true;
        if (s.hasPendingAlbum && !s.shuttingDown) {
            online::SearchTrack nextTrack = std::move(s.pendingAlbumTrack);
            s.hasPendingAlbum = false;
            StartAlbumSave(nextTrack);
        }
        return;
    }

    std::unique_ptr<ResolvePost> post(reinterpret_cast<ResolvePost*>(lp));
    if (!post) return;
    const bool accepted = s.resolveGen.Accepts(post->generation);
    if (!accepted || s.shuttingDown) {
        if (!post->wantSavePermanent) RemoveTree(post->dir);
    } else {
        s.resolving = false;
        if (!post->ok || post->file.empty()) {
            ShowMessage(post->error.empty() ? L"Couldn't find audio for that song." : FromUtf8(post->error));
        } else {
            const TrackId id = g_lib.Add(post->file);
            if (id == kInvalidTrack) {
                if (!post->wantSavePermanent) RemoveTree(post->dir);
                ShowMessage(L"Couldn't open the downloaded song.");
            } else {
                ApplyTrackMetadata(id, post->track, post->wantSavePermanent);
                if (post->wantSavePermanent) {
                    MarkRowSaved(post->track, id);
                    g_lib.Touch();
                    g.libraryDirty = true;
                    RebuildRows();
                } else {
                    DiscoverRegisterPreview(id, post->track, post->file, post->dir);
                }
                if (post->action == ResolveAction::SaveToLibrary) {
                    ShowMessage(L"Saved to your library: " + FromUtf8(post->track.title) + L".");
                } else {
                    QueueOrPlayTrackId(id, post->action);
                }
            }
        }
    }
    g.redraw = true;

    if (s.hasPendingResolve && !s.shuttingDown) {
        online::SearchTrack nextTrack = std::move(s.pendingTrack);
        ResolveAction nextAction = s.pendingAction;
        s.hasPendingResolve = false;
        StartResolve(nextTrack, nextAction);
    }
}

void StopOnlineSearch() {
    s.shuttingDown = true;
    s.debounceUntil = 0;
    s.hasPendingResolve = false;
    s.hasPendingAlbum = false;
    s.searchGen.Next();
    s.resolveGen.Next();
    s.albumGen.Next();
    OnlineBrowseUnloadVisuals();
    if (s.searchCancel) s.searchCancel->Stop();
    if (s.resolveCancel) *s.resolveCancel = true;
    if (s.albumCancel) s.albumCancel->Stop();
    if (s.searchWorker.joinable()) s.searchWorker.join();
    if (s.resolveWorker.joinable()) s.resolveWorker.join();
    if (s.albumWorker.joinable()) s.albumWorker.join();
    for (CoverSlot& slot : s.coverSlots)
        if (slot.worker.joinable()) slot.worker.join();
    RemoveTree(g.dataDir + L"/preview");
    s.rows.clear();
    s.owned = import::OwnedIndex{};
    s.ownedRevision = UINT64_MAX;
    s.browseOpen = s.browseTabOpen = s.browseExpanded = false;
}

size_t OnlineSearchRowCount() { return s.rows.size(); }
size_t OnlineBrowseCoverCacheSize() { return s.covers.size(); }

void SetOnlineSearchTestRows(const std::vector<online::SearchTrack>& rows, const std::string& modeLabel) {
    CancelSearchWorker();
    s.rows.clear();
    s.modeLabel = modeLabel;
    for (const online::SearchTrack& t : rows) s.rows.push_back({t, false, kNone});
    s.statusSource = rows.empty() ? "" : "Test";
    s.statusNote.clear();
    s.selected = s.rows.empty() ? -1 : 0;
    s.browseSelected = s.rows.empty() ? -1 : 0;
    s.scroll = 0;
    s.browseScroll = 0;
    s.filter = BrowseFilter::All;
    g.redraw = true;
}

}  // namespace lx
