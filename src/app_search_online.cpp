// Windows online search pane and dedicated Online browse tab (app_search_online.h): debounced
// intent-aware search on a worker, instant preview playback or automatic saving, an album-cover
// Grid/List browse tab with fullscreen expand, and strict unloading of decoded covers whenever the
// user is not looking at the tab.
#include "app.h"
#include "app_shelf.h"
#include "app_search_online.h"
#include "app_discover.h"
#include "app_spotify.h"

#include "theme_win.h"

#include <objbase.h>
#include <shlwapi.h>

#include <algorithm>
#include <cstdio>
#include <memory>
#include <thread>

namespace app {
namespace {

const wchar_t kOnlineSearchClass[] = L"CordinalOnlineSearch";
const wchar_t kOnlineBrowseClass[] = L"CordinalOnlineBrowse";
constexpr size_t kMaxInlineRows = 15;
constexpr size_t kMaxSearchResults = 48;
constexpr size_t kMaxCachedCovers = 48;
constexpr size_t kCoverWorkers = 4;

enum class ResolveAction : uint8_t { PlayNow, PlayNext, AddToQueue, SaveToLibrary, SaveAlbum };
enum class BrowseFilter : uint8_t { All, Songs, Albums };

struct OnlineRow {
    online::SearchTrack track;
    TrackId previewId = kNone;
    TrackId savedId = kNone;
    bool saved = false;
};

struct SearchWorkerResult {
    uint64_t generation = 0;
    std::wstring query;
    online::SearchReply reply;
};

struct CoverWorkerResult {
    uint64_t generation = 0;
    size_t slot = 0;
    std::string url;
    ArtImage image;
    bool ok = false;
};

struct CoverSlot {
    std::shared_ptr<online::Cancel> cancel;
    std::atomic<bool> busy{false};
    std::string inFlightUrl;
    std::thread worker;
};

struct CoverEntry {
    std::string url;
    ArtImage image;
    uint64_t used = 0;
    bool failed = false;
};

struct ResolveWorkerResult {
    uint64_t generation = 0;
    ResolveAction action = ResolveAction::PlayNow;
    bool permanent = false;
    bool ok = false;
    WebFetchTrackList albumList;
    std::wstring file, dir;
    std::string error;
};

struct OnlineSearchState {
    std::wstring query;
    std::vector<OnlineRow> rows;
    std::wstring modeLabel;
    std::wstring status;
    bool searching = false;
    bool resolving = false;
    bool shuttingDown = false;

    // Inline bottom pane UI state.
    int selected = -1;
    int hoverRow = -1;
    bool hoverSave = false;
    bool hoverPrompt = false;
    bool hoverBrowseBtn = false;
    bool hoverFullBtn = false;
    int scroll = 0;

    // Dedicated Online browse tab state (covers unload immediately when not looking at it).
    std::wstring browseQuery;
    bool browseGrid = true;
    BrowseFilter filter = BrowseFilter::All;
    int browseSelected = -1;
    int browseHover = -1;
    bool browseHoverSave = false;
    bool browseHoverPlay = false;
    int browseHoverChip = -1;
    int browseHoverHdr = 0;  // 1=All, 2=Songs, 3=Albums, 4=Grid/List, 5=Fullscreen
    bool browseHoverSb = false;
    bool browseDragSb = false;
    int browseDragOffset = 0;
    int browseScroll = 0;

    // Lightweight bounded cover cache (only populated while OnlineBrowseActive()).
    std::vector<CoverEntry> covers;
    std::vector<std::string> coverQueued;
    uint64_t coverTick = 0;
    online::Generation coverGen;
    CoverSlot coverSlots[kCoverWorkers];

    // Library snapshot cached per library revision only while a search is active.
    uint32_t ownedRevision = UINT32_MAX;
    import::OwnedIndex owned;

    online::Generation searchGen;
    std::shared_ptr<online::Cancel> searchCancel;
    std::atomic<bool> searchWorkerBusy{false};
    std::thread searchWorker;

    online::Generation resolveGen;
    std::shared_ptr<online::Cancel> resolveCancel;
    std::atomic<bool> resolveWorkerBusy{false};
    bool hasPendingResolve = false;
    online::SearchTrack pendingTrack;
    ResolveAction pendingAction = ResolveAction::PlayNow;
    std::thread resolveWorker;
    std::atomic<unsigned> previewSeq{0};
};

HWND s_hwnd = nullptr;
HWND s_tab = nullptr;
HWND s_browse = nullptr;
bool s_visibleWanted = false;
int s_lastHeight = 0;
bool s_browseOpen = false;
bool s_browseTabOpen = false;
bool s_browseExpanded = false;
OnlineSearchState* sp = nullptr;

__declspec(noinline) OnlineSearchState& State() {
    if (!sp) sp = new OnlineSearchState();
    return *sp;
}

int HeaderHeight() { return S(26); }
int RowHeight() { return S(24); }
int SaveColWidth() { return S(56); }
int DurationColWidth() { return S(50); }
int BrowseHeaderHeight() { return S(36); }
int BrowseChipBarHeight() { return online::Config().searchMusic ? S(32) : 0; }
int BrowseBodyTop() { return BrowseHeaderHeight() + BrowseChipBarHeight(); }
int BrowseListRowHeight() { return S(48); }
int BrowseScrollbarWidth() { return S(10); }

void RemoveTree(const std::wstring& dir) { DiscoverRemoveTree(dir); }

void CancelSearchWorker() {
    KillTimer(g.hwnd, kOnlineSearchTimer);
    if (!sp) return;
    sp->searchGen.Next();
    if (sp->searchCancel) sp->searchCancel->Stop();
    sp->searching = false;
}

void CancelResolveWorker() {
    if (!sp) return;
    sp->resolveGen.Next();
    if (sp->resolveCancel) sp->resolveCancel->Stop();
    sp->resolving = false;
}

void CancelCoverWorker() {
    if (!sp) return;
    sp->coverGen.Next();
    for (CoverSlot& slot : sp->coverSlots) {
        if (slot.cancel) {
            slot.cancel->Stop();
            slot.cancel.reset();
        }
        slot.inFlightUrl.clear();
    }
    sp->coverQueued.clear();
}

void InvalidateOnlineViews() {
    if (s_hwnd) InvalidateRect(s_hwnd, nullptr, FALSE);
    if (s_browse && s_browseOpen) InvalidateRect(s_browse, nullptr, FALSE);
    if (s_tab && s_browseTabOpen) InvalidateRect(s_tab, nullptr, FALSE);
}

void UpdateLayoutIfNeeded() {
    if (!g.hwnd || !s_hwnd) return;
    RECT rc{};
    GetClientRect(g.hwnd, &rc);
    const bool vis = OnlineSearchVisible();
    const int wanted = OnlineSearchWantedHeight(std::max<int>(1, rc.bottom - rc.top));
    if (vis != s_visibleWanted || wanted != s_lastHeight) {
        s_visibleWanted = vis;
        s_lastHeight = wanted;
        Layout();
    } else {
        InvalidateOnlineViews();
    }
}

void RefreshOwnedSnapshot() {
    OnlineSearchState& s = State();
    if (s.ownedRevision == g_lib.Revision()) return;
    s.owned = import::OwnedIndex();
    const size_t count = g_lib.Count();
    for (size_t i = 0; i < count; ++i) {
        const Track& t = g_lib[(TrackId)i];
        if ((t.flags & (Track::kInLibrary | Track::kInbox)) == 0) continue;
        if (t.flags & (Track::kMissing | Track::kExcluded | Track::kOriginal)) continue;
        if (!t.artist || !t.title) continue;
        s.owned.Add(g_lib.View(t.artist), g_lib.View(t.title), g_lib.Path((TrackId)i));
    }
    s.ownedRevision = g_lib.Revision();
}

size_t InlineVisibleCount() {
    if (!sp) return 0;
    return std::min(sp->rows.size(), kMaxInlineRows);
}

void ClampScroll() {
    if (!s_hwnd || !sp) return;
    RECT rc{};
    GetClientRect(s_hwnd, &rc);
    const int bodyH = std::max(0, (int)rc.bottom - HeaderHeight());
    const int totalH = (int)InlineVisibleCount() * RowHeight();
    sp->scroll = std::clamp(sp->scroll, 0, std::max(0, totalH - bodyH));
}

void EnsureVisible(int index) {
    if (!s_hwnd || !sp || index < 0 || index >= (int)InlineVisibleCount()) return;
    RECT rc{};
    GetClientRect(s_hwnd, &rc);
    const int bodyH = std::max(1, (int)rc.bottom - HeaderHeight());
    const int top = index * RowHeight();
    const int bottom = top + RowHeight();
    if (top < sp->scroll) sp->scroll = top;
    else if (bottom > sp->scroll + bodyH) sp->scroll = bottom - bodyH;
    ClampScroll();
}

bool EnsureOnlineSearchEnabled() {
    if (online::Config().searchMusic) return true;
    const wchar_t* text =
        L"Online search is off.\n\n"
        L"When on, your search words are sent to Deezer (or iTunes / YouTube) to show songs not in your "
        L"library.\n\nTurn online search on? (Preferences > Online)";
    if (MessageBoxW(g.hwnd, text, L"Search online", MB_YESNO | MB_ICONQUESTION) != IDYES) return false;
    if (const Tweak* t = FindTweak("online.search_music")) SetTweak(*t, 1);
    else {
        online::Config().searchMusic = true;
        SavePreferencesSoon();
    }
    OnlineSearchSettingChanged();
    return online::Config().searchMusic;
}

RECT PromptButtonRect(const RECT& rc) {
    const int bw = S(124), bh = S(24);
    return {rc.right - S(12) - bw, (rc.bottom - bh) / 2, rc.right - S(12), (rc.bottom + bh) / 2};
}

RECT InlineFullBtnRect(const RECT& rc) {
    const int w = S(72), h = HeaderHeight() - S(6);
    return {rc.right - S(8) - w, S(3), rc.right - S(8), S(3) + h};
}

RECT InlineBrowseBtnRect(const RECT& rc) {
    const RECT f = InlineFullBtnRect(rc);
    const int w = S(62);
    return {f.left - S(4) - w, f.top, f.left - S(4), f.bottom};
}

RECT RowRect(int index, const RECT& rc) {
    const int y = HeaderHeight() + index * RowHeight() - (sp ? sp->scroll : 0);
    return {0, y, rc.right, y + RowHeight()};
}

RECT SaveRect(const RECT& rowRc) {
    return {rowRc.right - SaveColWidth() - S(8), rowRc.top + S(3), rowRc.right - S(8), rowRc.bottom - S(3)};
}

int HitRow(POINT pt, const RECT& rc, bool& onSave) {
    onSave = false;
    const int count = (int)InlineVisibleCount();
    if (!sp || pt.y < HeaderHeight() || pt.y >= rc.bottom) return -1;
    const int idx = (pt.y - HeaderHeight() + sp->scroll) / RowHeight();
    if (idx < 0 || idx >= count) return -1;
    const RECT rr = RowRect(idx, rc);
    const RECT saveRc = SaveRect(rr);
    onSave = PtInRect(&saveRc, pt) != FALSE;
    return idx;
}

void QueueResolved(TrackId id, ResolveAction action) {
    if (action == ResolveAction::PlayNow) {
        if (RadioPlaying()) RadioCancelPlayback();
        const bool playing = g.playing != kNone || RadioPlaying();
        QueueTracks({id}, true);
        if (playing) Next();
    } else if (action == ResolveAction::PlayNext) {
        QueueTracks({id}, true);
    } else if (action == ResolveAction::AddToQueue) {
        QueueTracks({id}, false);
    }
}

void DrawCell(HDC dc, const wchar_t* text, RECT r, UINT align = DT_LEFT) {
    DrawTextW(dc, text, -1, &r, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS | align);
}

void DrawUtf8Cell(HDC dc, const std::string& utf8, RECT r, UINT align = DT_LEFT) {
    DrawCell(dc, FromUtf8(utf8).c_str(), r, align);
}

// ---------------------------------------------------------------------------
// Dedicated Online browse tab layout, filtering and lightweight cover loader.

std::vector<int> BrowseFilteredIndices() {
    std::vector<int> out;
    if (!sp) return out;
    out.reserve(sp->rows.size());
    for (int i = 0; i < (int)sp->rows.size(); ++i) {
        const bool album = sp->rows[i].track.isAlbum;
        if (sp->filter == BrowseFilter::Songs && album) continue;
        if (sp->filter == BrowseFilter::Albums && !album) continue;
        out.push_back(i);
    }
    return out;
}

bool BrowseHasBothKinds() {
    if (!sp) return false;
    bool song = false, album = false;
    for (const OnlineRow& r : sp->rows) {
        if (r.track.isAlbum) album = true;
        else song = true;
        if (song && album) return true;
    }
    return false;
}

int BrowseColumns(int width) { return std::clamp((width - S(24)) / S(172), 1, 8); }

int BrowseContentWidth(int width, int height, int itemCount);

int BrowseCardWidth(int contentW, int cols) {
    const int pad = S(12), gap = S(10);
    return std::max(S(116), (contentW - pad * 2 - gap * (cols - 1)) / std::max(1, cols));
}

int BrowseCardHeight(int cardW) {
    const int artSize = std::max(S(72), cardW - S(16));
    return S(8) + artSize + S(6) + S(18) + S(16) + S(24) + S(8);
}

int BrowseMaxScroll(int width, int height, int itemCount) {
    const int bodyH = std::max(0, height - BrowseBodyTop());
    if (itemCount <= 0) return 0;
    const int cwAvail = std::max(S(120), width - BrowseScrollbarWidth() - S(2));
    if (sp && !sp->browseGrid) {
        return std::max(0, itemCount * BrowseListRowHeight() + S(8) - bodyH);
    }
    const int cols = BrowseColumns(cwAvail);
    const int cardW = BrowseCardWidth(cwAvail, cols);
    const int stride = BrowseCardHeight(cardW) + S(10);
    const int lines = (itemCount + cols - 1) / cols;
    return std::max(0, S(12) + lines * stride - bodyH);
}

int BrowseContentWidth(int width, int height, int itemCount) {
    return BrowseMaxScroll(width, height, itemCount) > 0 ? std::max(S(120), width - BrowseScrollbarWidth() - S(2))
                                                         : width;
}

RECT BrowseScrollbarRect(const RECT& rc) {
    const int w = BrowseScrollbarWidth();
    return {rc.right - w - S(2), BrowseBodyTop() + S(2), rc.right - S(2), rc.bottom - S(2)};
}

RECT BrowseThumbRect(const RECT& rc, int itemCount) {
    const int max = BrowseMaxScroll(rc.right, rc.bottom, itemCount);
    if (max <= 0) return {};
    const RECT track = BrowseScrollbarRect(rc);
    const int trackH = std::max(1, (int)(track.bottom - track.top));
    const int bodyH = std::max(1, (int)rc.bottom - BrowseBodyTop());
    const int thumbH = std::clamp(MulDiv(trackH, bodyH, bodyH + max), S(28), trackH);
    const int travel = std::max(1, trackH - thumbH);
    const int scroll = sp ? std::clamp(sp->browseScroll, 0, max) : 0;
    const int y = track.top + MulDiv(travel, scroll, max);
    return {track.left, y, track.right, y + thumbH};
}

void UpdateBrowseScroll() {
    if (!s_browse || !sp) return;
    RECT rc{};
    GetClientRect(s_browse, &rc);
    const int count = (int)BrowseFilteredIndices().size();
    const int max = BrowseMaxScroll(rc.right, rc.bottom, count);
    sp->browseScroll = std::clamp(sp->browseScroll, 0, max);
}

RECT BrowseCardRect(int visIndex, int contentW) {
    const int cols = BrowseColumns(contentW);
    const int pad = S(12), gap = S(10);
    const int cw = BrowseCardWidth(contentW, cols);
    const int ch = BrowseCardHeight(cw);
    const int x = pad + (visIndex % cols) * (cw + gap);
    const int y = BrowseBodyTop() + S(10) + (visIndex / cols) * (ch + gap) - (sp ? sp->browseScroll : 0);
    return {x, y, x + cw, y + ch};
}

RECT BrowseCardArtRect(const RECT& card) {
    const int side = std::max(S(72), (int)(card.right - card.left) - S(16));
    return {card.left + S(8), card.top + S(8), card.left + S(8) + side, card.top + S(8) + side};
}

RECT BrowseCardPlayRect(const RECT& art) {
    const int sz = S(30);
    return {art.right - sz - S(6), art.bottom - sz - S(6), art.right - S(6), art.bottom - S(6)};
}

RECT BrowseCardSaveRect(const RECT& card) {
    return {card.right - S(54), card.bottom - S(26), card.right - S(8), card.bottom - S(6)};
}

RECT BrowseListRowRect(int visIndex, int contentW) {
    const int rh = BrowseListRowHeight();
    const int y = BrowseBodyTop() + S(4) + visIndex * rh - (sp ? sp->browseScroll : 0);
    return {0, y, contentW, y + rh};
}

RECT BrowseListSaveRect(const RECT& rr) {
    return {rr.right - SaveColWidth() - S(12), rr.top + S(11), rr.right - S(12), rr.bottom - S(11)};
}

struct BrowseHeaderLayout {
    RECT filterAll{}, filterSongs{}, filterAlbums{};
    RECT viewToggle{}, fullToggle{};
    int titleRight = 0;
};

BrowseHeaderLayout LayoutBrowseHeader(const RECT& rc) {
    BrowseHeaderLayout h;
    const int y0 = S(5), y1 = BrowseHeaderHeight() - S(5);
    int rx = rc.right - S(10);
    const int fullW = s_browseExpanded ? S(96) : S(78);
    h.fullToggle = {rx - fullW, y0, rx, y1};
    rx = h.fullToggle.left - S(6);
    const int viewW = S(58);
    h.viewToggle = {rx - viewW, y0, rx, y1};
    rx = h.viewToggle.left - S(10);

    if (BrowseHasBothKinds()) {
        const int wAlb = S(58), wSong = S(54), wAll = S(38);
        h.filterAlbums = {rx - wAlb, y0, rx, y1};
        rx = h.filterAlbums.left - S(4);
        h.filterSongs = {rx - wSong, y0, rx, y1};
        rx = h.filterSongs.left - S(4);
        h.filterAll = {rx - wAll, y0, rx, y1};
        rx = h.filterAll.left - S(10);
    }
    h.titleRight = std::max<int>(S(80), rx);
    return h;
}

std::vector<RECT> LayoutBrowseChipBar(const RECT& rc) {
    std::vector<RECT> rects;
    if (!online::Config().searchMusic) return rects;
    const int barTop = BrowseHeaderHeight();
    const int chipH = S(22), gapX = S(6);
    const int y0 = barTop + (BrowseChipBarHeight() - chipH) / 2;
    const int maxX = rc.right - S(10);
    int x = S(12);
    HDC dc = s_browse ? GetDC(s_browse) : nullptr;
    HGDIOBJ old = dc ? SelectObject(dc, g.font) : nullptr;
    for (const auto& chip : ui::kOnlineBrowseChips) {
        std::wstring label = FromUtf8(chip.label);
        SIZE sz{S(52), S(14)};
        if (dc) GetTextExtentPoint32W(dc, label.c_str(), (int)label.size(), &sz);
        const int w = std::max(S(46), (int)sz.cx + S(18));
        if (x + w > maxX) break;
        rects.push_back({x, y0, x + w, y0 + chipH});
        x += w + gapX;
    }
    if (dc) {
        SelectObject(dc, old);
        ReleaseDC(s_browse, dc);
    }
    return rects;
}

void EnsureBrowseVisible(int visIndex) {
    if (!s_browse || !sp || visIndex < 0) return;
    RECT rc{};
    GetClientRect(s_browse, &rc);
    const int count = (int)BrowseFilteredIndices().size();
    const int cw = BrowseContentWidth(rc.right, rc.bottom, count);
    RECT item = sp->browseGrid ? BrowseCardRect(visIndex, cw) : BrowseListRowRect(visIndex, cw);
    const int topBound = BrowseBodyTop();
    if (item.top < topBound) sp->browseScroll -= (topBound - item.top) + S(6);
    else if (item.bottom > rc.bottom) sp->browseScroll += (item.bottom - rc.bottom) + S(6);
    UpdateBrowseScroll();
}

void KickNextCoverWorker() {
    if (!sp || sp->shuttingDown || !s_browseOpen) return;
    for (size_t si = 0; si < kCoverWorkers && !sp->coverQueued.empty(); ++si) {
        CoverSlot& slot = sp->coverSlots[si];
        if (slot.busy.load()) continue;
        if (slot.worker.joinable()) slot.worker.join();

        std::string url;
        while (!sp->coverQueued.empty()) {
            std::string cand = std::move(sp->coverQueued.front());
            sp->coverQueued.erase(sp->coverQueued.begin());
            bool dup = false;
            for (const CoverEntry& c : sp->covers)
                if (c.url == cand) { dup = true; break; }
            for (const CoverSlot& other : sp->coverSlots)
                if (other.busy.load() && other.inFlightUrl == cand) { dup = true; break; }
            if (!dup) {
                url = std::move(cand);
                break;
            }
        }
        if (url.empty()) break;

        const uint64_t gen = sp->coverGen.Current();
        auto cancel = std::make_shared<online::Cancel>();
        slot.cancel = cancel;
        slot.inFlightUrl = url;
        slot.busy = true;
        const int decodePx = std::clamp(S(180), 112, 256);
        const HWND target = g.hwnd;
        CoverSlot* slotPtr = &slot;
        slot.worker = std::thread([gen, si, url = std::move(url), decodePx, cancel, target, slotPtr] {
            auto res = std::make_unique<CoverWorkerResult>();
            res->generation = gen;
            res->slot = si;
            res->url = url;
            if (!cancel->Stopped()) {
                const online::Reply r = online::Get(url, *cancel, 8000);
                if (!cancel->Stopped() && r.status == 200 && !r.body.empty()) {
                    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
                    IStream* stream =
                        SHCreateMemStream(reinterpret_cast<const BYTE*>(r.body.data()), (UINT)r.body.size());
                    if (stream) {
                        res->ok = DecodeImage(stream, decodePx, res->image, 4000000) && !res->image.Empty();
                        stream->Release();
                    }
                    if (SUCCEEDED(hr)) CoUninitialize();
                }
            }
            slotPtr->busy = false;
            if (!PostMessageW(target, WM_APP_ONLINE_SEARCH, 1, (LPARAM)res.get())) return;
            res.release();
        });
    }
}

const ArtImage* LookupOrRequestCover(const online::SearchTrack& track) {
    if (!sp || !s_browseOpen) return nullptr;
    const std::string url = track.ThumbnailUrl();
    if (url.empty()) return nullptr;
    ++sp->coverTick;
    for (CoverEntry& c : sp->covers) {
        if (c.url == url) {
            c.used = sp->coverTick;
            return (!c.failed && !c.image.Empty()) ? &c.image : nullptr;
        }
    }
    for (const CoverSlot& slot : sp->coverSlots)
        if (slot.busy.load() && slot.inFlightUrl == url) return nullptr;
    if (std::find(sp->coverQueued.begin(), sp->coverQueued.end(), url) == sp->coverQueued.end() &&
        sp->coverQueued.size() < 48) {
        sp->coverQueued.push_back(url);
        KickNextCoverWorker();
    }
    return nullptr;
}

// ---------------------------------------------------------------------------
// Playback / save resolution worker (shared by inline pane, browse tab, and picker).

struct ResolveJob {
    uint64_t generation = 0;
    ResolveAction action = ResolveAction::PlayNow;
    bool permanent = false;
    online::SearchTrack searchTrack;
    std::wstring root, dataDir;
    std::shared_ptr<online::Cancel> cancel;
    HWND target = nullptr;
};

void StartResolve(const online::SearchTrack& track, ResolveAction action) {
    OnlineSearchState& s = State();
    if (s.shuttingDown) return;
    if (track.isAlbum) action = ResolveAction::SaveAlbum;
    const bool isAlbum = action == ResolveAction::SaveAlbum;
    if (isAlbum && track.album.empty()) return;
    const std::wstring saveRoot = SaveFolder();
    const bool wantSavePermanent =
        action == ResolveAction::SaveToLibrary || (online::Config().searchSave == 1 && !saveRoot.empty());
    if ((action == ResolveAction::SaveToLibrary || isAlbum) && saveRoot.empty()) {
        ShowMessage(isAlbum ? L"Add a library folder outside Steam first, so the album has somewhere to stay."
                            : L"Add a library folder outside Steam first, so the song has somewhere to stay.");
        return;
    }

    if (!isAlbum) {
        const WebTrack wt = track.ToWebTrack();
        for (const OnlineRow& r : s.rows) {
            if (r.track.source == track.source && r.track.id == track.id && r.saved && r.savedId != kNone &&
                g_lib.Contains(r.savedId)) {
                if (action == ResolveAction::SaveToLibrary) {
                    ShowMessage(L"Already in your library: " + FromUtf8(track.title) + L".");
                    return;
                }
                if (action == ResolveAction::PlayNow) {
                    if (RadioPlaying()) RadioCancelPlayback();
                    const bool playing = g.playing != kNone || RadioPlaying();
                    QueueTracks({r.savedId}, true);
                    if (playing) Next();
                } else {
                    QueueTracks({r.savedId}, action == ResolveAction::PlayNext);
                }
                return;
            }
        }

        TrackId previewId = kNone;
        if (DiscoverFindPreview(wt.site, wt.id, previewId)) {
            if (action == ResolveAction::SaveToLibrary || wantSavePermanent) {
                if (!DiscoverKeepTrack(previewId)) {
                    if (action == ResolveAction::SaveToLibrary) return;
                } else {
                    for (OnlineRow& r : s.rows) {
                        if (r.track.source == track.source && r.track.id == track.id) {
                            r.saved = true;
                            r.savedId = previewId;
                        }
                    }
                    InvalidateOnlineViews();
                    if (action == ResolveAction::SaveToLibrary) return;
                }
            }
            QueueResolved(previewId, action);
            return;
        }
    }

    CancelResolveWorker();
    if (s.resolveWorkerBusy.load()) {
        s.hasPendingResolve = true;
        s.pendingTrack = track;
        s.pendingAction = action;
        return;
    }
    if (s.resolveWorker.joinable()) s.resolveWorker.join();

    auto job = std::make_unique<ResolveJob>();
    job->generation = s.resolveGen.Next();
    job->action = action;
    job->permanent = wantSavePermanent;
    job->searchTrack = track;
    wchar_t tag[48]{};
    swprintf_s(tag, L"\\preview\\%llu-%u", GetTickCount64(), ++s.previewSeq);
    job->root = wantSavePermanent ? saveRoot : g.dataDir + tag;
    job->dataDir = wantSavePermanent ? g.dataDir : g.dataDir + L"\\preview";
    job->cancel = std::make_shared<online::Cancel>();
    job->target = g.hwnd;
    s.resolveCancel = job->cancel;
    s.resolving = true;
    s.resolveWorkerBusy = true;

    ShowMessage(isAlbum ? (L"Looking up album " + FromUtf8(track.album) + L"...")
                        : ((action == ResolveAction::SaveToLibrary ? L"Saving " : L"Finding ") +
                           FromUtf8(track.title) + L"..."));
    InvalidateOnlineViews();

    OnlineSearchState* state = &s;
    s.resolveWorker = std::thread([job = std::move(job), state] {
        auto res = std::make_unique<ResolveWorkerResult>();
        res->generation = job->generation;
        res->action = job->action;
        res->permanent = job->permanent;
        res->dir = (job->action == ResolveAction::SaveAlbum || job->permanent) ? std::wstring() : job->root;

        if (job->action == ResolveAction::SaveAlbum) {
            res->ok = online::FetchSearchAlbum(job->searchTrack, *job->cancel, res->albumList, res->error);
        } else {
            WebFetchRun run;
            run.libraryRoot = job->root;
            run.dataDir = job->dataDir;
            run.cancel = &job->cancel->Flag();
            WebFetchTrackList list;
            list.title = "Search";
            list.tracks.push_back(job->searchTrack.ToWebTrack());
            list.playlist = false;
            run.importLists.push_back(std::move(list));
            std::vector<WebFetchItem> items;
            std::string error;
            if (RunWebFetch(run, items, error) && !items.empty() &&
                (items[0].state == WebState::Done || items[0].state == WebState::Exists) && !items[0].file.empty()) {
                res->ok = true;
                res->albumList.tracks.push_back(std::move(items[0].track));
                res->file = items[0].file;
            } else {
                res->error = !items.empty() && !items[0].why.empty() ? items[0].why : error;
                if (res->error.empty()) res->error = "could not find or download that song";
                if (!res->dir.empty()) RemoveTree(res->dir);
            }
        }
        state->resolveWorkerBusy = false;
        if (!PostMessageW(job->target, WM_APP_ONLINE_RESOLVE, 0, (LPARAM)res.get())) {
            if (!res->dir.empty()) RemoveTree(res->dir);
            return;
        }
        res.release();
    });
}

void ShowContextMenu(HWND owner, int row, POINT screenPt) {
    if (!sp || row < 0 || row >= (int)sp->rows.size()) return;
    const OnlineRow& r = sp->rows[row];
    enum { kPlay = 1, kNext, kQueue, kSave, kSaveAlbum, kArtist };
    HMENU m = CreatePopupMenu();
    if (r.track.isAlbum) {
        AppendMenuW(m, MF_STRING, kSaveAlbum, L"&Open album...\tEnter");
        SetMenuDefaultItem(m, kSaveAlbum, FALSE);
    } else {
        AppendMenuW(m, MF_STRING, kPlay, L"&Play now\tEnter");
        SetMenuDefaultItem(m, kPlay, FALSE);
        AppendMenuW(m, MF_STRING, kNext, L"Play ne&xt\tShift+Enter");
        AppendMenuW(m, MF_STRING, kQueue, L"Add to &queue\tCtrl+Q");
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(m, MF_STRING | (r.saved ? MF_GRAYED : MF_ENABLED), kSave,
                    r.saved ? L"&Saved in library" : L"&Save to library");
        AppendMenuW(m, MF_STRING | (r.track.album.empty() ? MF_GRAYED : MF_ENABLED), kSaveAlbum,
                    L"Save full &album to library...");
    }
    AppendMenuW(m, MF_STRING | (r.track.artist.empty() ? MF_GRAYED : MF_ENABLED), kArtist, L"&Go to artist");
    const int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, screenPt.x, screenPt.y, 0, owner, nullptr);
    DestroyMenu(m);
    if (!sp || row < 0 || row >= (int)sp->rows.size()) return;
    const online::SearchTrack track = sp->rows[row].track;
    switch (cmd) {
        case kPlay: StartResolve(track, ResolveAction::PlayNow); break;
        case kNext: StartResolve(track, ResolveAction::PlayNext); break;
        case kQueue: StartResolve(track, ResolveAction::AddToQueue); break;
        case kSave: StartResolve(track, ResolveAction::SaveToLibrary); break;
        case kSaveAlbum: StartResolve(track, ResolveAction::SaveAlbum); break;
        case kArtist: ShowArtistInfoFor(track.artist); break;
    }
}

void DrawPillButton(HDC dc, const RECT& r, const wchar_t* label, bool active, bool hot) {
    const Palette& p = P();
    const COLORREF bg = active ? Ref(p.accent) : Ref(hot ? p.hover : p.surface2);
    FillSolid(dc, r, bg);
    HGDIOBJ oldPen = SelectObject(dc, GetStockObject(DC_PEN));
    HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
    SetDCPenColor(dc, Ref(active ? p.accent : p.border));
    Rectangle(dc, r.left, r.top, r.right, r.bottom);
    SelectObject(dc, oldPen);
    SelectObject(dc, oldBrush);
    SetTextColor(dc, active ? Ref(TextOn(p.accent)) : TextColor());
    DrawCell(dc, label, r, DT_CENTER);
}

// ---------------------------------------------------------------------------
// Inline bottom online search pane painting and input.

void DrawInline(HDC dc, RECT rc) {
    const Palette& p = P();
    FillSolid(dc, rc, WindowBg());
    SetBkMode(dc, TRANSPARENT);
    FillSolid(dc, {0, 0, rc.right, 1}, Ref(p.border));
    OnlineSearchState& s = State();

    if (!online::Config().searchMusic) {
        HGDIOBJ old = SelectObject(dc, g.font);
        SetTextColor(dc, SubColor());
        DrawCell(dc, L"No local tracks match.", {S(12), 0, rc.right - S(148), rc.bottom});
        RECT btn = PromptButtonRect(rc);
        FillSolid(dc, btn, Ref(s.hoverPrompt ? p.hover : p.surface2));
        HGDIOBJ oldPen = SelectObject(dc, GetStockObject(DC_PEN));
        HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
        SetDCPenColor(dc, Ref(p.accent));
        Rectangle(dc, btn.left, btn.top, btn.right, btn.bottom);
        SelectObject(dc, oldPen);
        SelectObject(dc, oldBrush);
        SelectObject(dc, g.fontBold);
        SetTextColor(dc, Ref(p.accent));
        DrawCell(dc, L"Search online...", btn, DT_CENTER);
        SelectObject(dc, old);
        return;
    }

    const int hdrH = HeaderHeight();
    FillSolid(dc, {0, 1, rc.right, hdrH}, SurfaceColor());
    FillSolid(dc, {0, hdrH - 1, rc.right, hdrH}, Ref(p.border));

    const RECT fullBtn = InlineFullBtnRect(rc);
    const RECT browseBtn = InlineBrowseBtnRect(rc);
    const int statusRight = browseBtn.left - S(10);

    HGDIOBJ old = SelectObject(dc, g.fontBold);
    SetTextColor(dc, TextColor());
    const std::wstring headerTitle = s.modeLabel.empty() ? L"Online (not in your library)"
                                                         : (L"Online \x00B7 " + s.modeLabel);
    const int titleRight = std::max<int>(S(100), statusRight - S(120));
    DrawCell(dc, headerTitle.c_str(), {S(10), 1, titleRight, hdrH - 1});

    wchar_t countBuf[32]{};
    const wchar_t* rightText = s.status.c_str();
    if (s.status.empty()) {
        if (s.searching) rightText = L"Searching...";
        else if (!s.rows.empty()) {
            bool anyAlbum = false;
            for (const auto& r : s.rows) anyAlbum |= r.track.isAlbum;
            swprintf_s(countBuf, L"%zu %ls%ls", s.rows.size(), anyAlbum ? L"result" : L"song",
                       s.rows.size() == 1 ? L"" : L"s");
            rightText = countBuf;
        } else rightText = L"No online matches";
    }
    SelectObject(dc, g.font);
    SetTextColor(dc, SubColor());
    if (statusRight > titleRight)
        DrawCell(dc, rightText, {titleRight, 1, statusRight, hdrH - 1}, DT_RIGHT);

    DrawPillButton(dc, browseBtn, L"Browse", false, s.hoverBrowseBtn);
    DrawPillButton(dc, fullBtn, L"Fullscreen", false, s.hoverFullBtn);

    if (s.rows.empty()) {
        DrawCell(dc, s.searching ? L"Looking up songs online..." : rightText,
                 {S(12), hdrH + S(8), rc.right - S(12), rc.bottom}, DT_CENTER);
        SelectObject(dc, old);
        return;
    }

    HRGN clip = CreateRectRgn(0, hdrH, rc.right, rc.bottom);
    SelectClipRgn(dc, clip);

    const bool focused = GetFocus() == s_hwnd;
    const int rowH = RowHeight();
    const int count = (int)InlineVisibleCount();
    const int first = std::max(0, s.scroll / rowH);
    const int last = std::min<int>(count, (int)((s.scroll + (rc.bottom - hdrH) + rowH - 1) / rowH + 1));
    for (int i = first; i < last; ++i) {
        const OnlineRow& r = s.rows[i];
        const RECT rr = RowRect(i, rc);
        const bool sel = i == s.selected;
        const bool hot = !sel && i == s.hoverRow;
        const COLORREF bg = sel ? Ref(p.select) : hot ? Ref(p.hover) : i % 2 ? Ref(RowStripe(p)) : WindowBg();
        const COLORREF fg = sel ? Ref(p.selectText) : TextColor();
        const COLORREF sub = sel ? Ref(p.selectText) : SubColor();
        FillSolid(dc, rr, bg);

        const RECT saveRc = SaveRect(rr);
        const int durW = DurationColWidth();
        const int durRight = saveRc.left - S(8);
        const int avail = std::max(S(60), durRight - durW - S(16));
        const int titleW = avail * 42 / 100;
        const int artistW = avail * 32 / 100;
        const int albumW = avail - titleW - artistW;

        int x = S(10);
        SelectObject(dc, g.font);
        SetTextColor(dc, fg);
        DrawUtf8Cell(dc, r.track.title, {x, rr.top, x + titleW - S(8), rr.bottom});
        x += titleW;

        SetTextColor(dc, sub);
        DrawUtf8Cell(dc, r.track.artist, {x, rr.top, x + artistW - S(8), rr.bottom});
        x += artistW;

        const std::string albumCol = r.track.isAlbum
            ? (r.track.trackCount > 0 ? "Album \xC2\xB7 " + std::to_string(r.track.trackCount) +
                                            (r.track.trackCount == 1 ? " track" : " tracks")
                                      : std::string("Album"))
            : r.track.album;
        DrawUtf8Cell(dc, albumCol, {x, rr.top, x + albumW - S(8), rr.bottom});

        if (!r.track.isAlbum && r.track.durationSec > 0)
            DrawCell(dc, FormatDuration((double)r.track.durationSec).c_str(),
                     {durRight - durW, rr.top, durRight, rr.bottom}, DT_RIGHT);

        if (!r.track.isAlbum && r.saved) {
            SetTextColor(dc, sel ? Ref(p.selectText) : Ref(p.ok));
            DrawCell(dc, L"Saved", saveRc, DT_CENTER);
        } else {
            const bool saveHot = i == s.hoverRow && s.hoverSave;
            FillSolid(dc, saveRc, Ref(saveHot ? p.accent : sel ? p.surface2 : p.surface));
            SetTextColor(dc, Ref(saveHot ? TextOn(p.accent) : p.accent));
            DrawCell(dc, r.track.isAlbum ? L"Open" : L"Save", saveRc, DT_CENTER);
        }
        if (sel && focused && g.showFocusBoxes) {
            SetTextColor(dc, fg);
            SetBkColor(dc, bg);
            DrawFocusRect(dc, &rr);
        }
    }
    SelectClipRgn(dc, nullptr);
    DeleteObject(clip);
    SelectObject(dc, old);
}

LRESULT CALLBACK OnlineSearchProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_ERASEBKGND: return 1;
        case WM_PAINT:
            DoubleBufferedPaint(h, DrawInline);
            return 0;
        case WM_SIZE:
            ClampScroll();
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        case WM_MOUSEMOVE: {
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, h, 0};
            TrackMouseEvent(&tme);
            RECT rc{};
            GetClientRect(h, &rc);
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            OnlineSearchState& s = State();
            if (!online::Config().searchMusic) {
                const RECT btnRc = PromptButtonRect(rc);
                const bool over = PtInRect(&btnRc, pt) != FALSE;
                if (over != s.hoverPrompt) {
                    s.hoverPrompt = over;
                    InvalidateRect(h, nullptr, FALSE);
                }
                return 0;
            }
            const RECT browseBtn = InlineBrowseBtnRect(rc);
            const RECT fullBtn = InlineFullBtnRect(rc);
            const bool onBrowse = PtInRect(&browseBtn, pt) != FALSE;
            const bool onFull = PtInRect(&fullBtn, pt) != FALSE;
            bool onSave = false;
            const int row = HitRow(pt, rc, onSave);
            if (row != s.hoverRow || onSave != s.hoverSave || onBrowse != s.hoverBrowseBtn ||
                onFull != s.hoverFullBtn) {
                s.hoverRow = row;
                s.hoverSave = onSave;
                s.hoverBrowseBtn = onBrowse;
                s.hoverFullBtn = onFull;
                InvalidateRect(h, nullptr, FALSE);
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            if (sp) {
                sp->hoverRow = -1;
                sp->hoverSave = sp->hoverPrompt = sp->hoverBrowseBtn = sp->hoverFullBtn = false;
            }
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        case WM_LBUTTONDOWN: {
            RECT rc{};
            GetClientRect(h, &rc);
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            if (!online::Config().searchMusic) {
                const RECT btnRc = PromptButtonRect(rc);
                if (PtInRect(&btnRc, pt)) EnsureOnlineSearchEnabled();
                return 0;
            }
            const RECT browseBtn = InlineBrowseBtnRect(rc);
            const RECT fullBtn = InlineFullBtnRect(rc);
            if (PtInRect(&browseBtn, pt)) {
                ActivateOnlineBrowse(false);
                return 0;
            }
            if (PtInRect(&fullBtn, pt)) {
                ActivateOnlineBrowse(true);
                return 0;
            }
            SetFocus(h);
            bool onSave = false;
            const int row = HitRow(pt, rc, onSave);
            if (row >= 0 && sp) {
                sp->selected = row;
                InvalidateRect(h, nullptr, FALSE);
                if (onSave && !sp->rows[row].saved) StartResolve(sp->rows[row].track, ResolveAction::SaveToLibrary);
            }
            return 0;
        }
        case WM_LBUTTONDBLCLK: {
            if (!online::Config().searchMusic || !sp) return 0;
            RECT rc{};
            GetClientRect(h, &rc);
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            if (pt.y < HeaderHeight()) {
                ActivateOnlineBrowse(false);
                return 0;
            }
            bool onSave = false;
            const int row = HitRow(pt, rc, onSave);
            if (row >= 0 && !onSave) {
                sp->selected = row;
                StartResolve(sp->rows[row].track, ResolveAction::PlayNow);
            }
            return 0;
        }
        case WM_RBUTTONUP: {
            if (!online::Config().searchMusic || !sp) return 0;
            RECT rc{};
            GetClientRect(h, &rc);
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            bool onSave = false;
            const int row = HitRow(pt, rc, onSave);
            if (row >= 0) {
                sp->selected = row;
                InvalidateRect(h, nullptr, FALSE);
                ClientToScreen(h, &pt);
                ShowContextMenu(h, row, pt);
            }
            return 0;
        }
        case WM_MOUSEWHEEL: {
            if (!sp) return 0;
            const int delta = GET_WHEEL_DELTA_WPARAM(wp);
            sp->scroll -= MulDiv(delta, RowHeight() * 3, WHEEL_DELTA);
            ClampScroll();
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        case WM_KEYDOWN: {
            if (!online::Config().searchMusic) {
                if (wp == VK_RETURN || wp == VK_SPACE) EnsureOnlineSearchEnabled();
                else if (wp == VK_ESCAPE) SetFocus(g.search);
                return 0;
            }
            if (!sp) return 0;
            OnlineSearchState& s = *sp;
            const int n = (int)InlineVisibleCount();
            if (wp == VK_ESCAPE) {
                SetFocus(g.search);
                return 0;
            }
            if (wp == VK_F11) {
                ActivateOnlineBrowse(true);
                return 0;
            }
            if (!n) return 0;
            if (wp == VK_UP && s.selected <= 0) {
                SetFocus(!g.view.empty() ? (CanvasActive() ? g.libView : g.list) : g.search);
                return 0;
            }
            const int moveTo = wp == VK_UP ? s.selected - 1 : wp == VK_DOWN ? s.selected + 1
                             : wp == VK_HOME ? 0 : wp == VK_END ? n - 1 : -1;
            if (moveTo >= 0) {
                s.selected = std::clamp(moveTo, 0, n - 1);
                EnsureVisible(s.selected);
                InvalidateRect(h, nullptr, FALSE);
                return 0;
            }
            if (wp == VK_RETURN && s.selected >= 0 && s.selected < n) {
                StartResolve(s.rows[s.selected].track,
                             GetKeyState(VK_SHIFT) < 0 ? ResolveAction::PlayNext : ResolveAction::PlayNow);
                return 0;
            }
            if (wp == 'Q' && GetKeyState(VK_CONTROL) < 0 && s.selected >= 0 && s.selected < n) {
                StartResolve(s.rows[s.selected].track, ResolveAction::AddToQueue);
                return 0;
            }
            if ((wp == VK_APPS || (wp == VK_F10 && GetKeyState(VK_SHIFT) < 0)) && s.selected >= 0 && s.selected < n) {
                RECT rc{};
                GetClientRect(h, &rc);
                RECT rr = RowRect(s.selected, rc);
                POINT pt{rr.left + S(24), rr.bottom};
                ClientToScreen(h, &pt);
                ShowContextMenu(h, s.selected, pt);
                return 0;
            }
            return 0;
        }
        case WM_SETFOCUS:
        case WM_KILLFOCUS:
            InvalidateRect(h, nullptr, FALSE);
            return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

// ---------------------------------------------------------------------------
// Dedicated Online browse tab painting, input, and tab-strip close box.

RECT OnlineTabCloseRect(HWND h) {
    RECT r{};
    GetClientRect(h, &r);
    r.left = std::max(r.left, r.right - S(22));
    r.right -= S(3);
    InflateRect(&r, 0, -S(3));
    return r;
}

LRESULT CALLBACK OnlineTabSubclass(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
    static bool pressed = false;
    POINT point{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    RECT close = OnlineTabCloseRect(h);
    if (msg == WM_LBUTTONDOWN && PtInRect(&close, point)) {
        pressed = true;
        SetCapture(h);
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    if (msg == WM_LBUTTONUP && pressed) {
        pressed = false;
        ReleaseCapture();
        if (PtInRect(&close, point)) CloseOnlineBrowse();
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    if (msg == WM_MBUTTONUP || (msg == WM_KEYDOWN && wp == VK_DELETE)) {
        CloseOnlineBrowse();
        return 0;
    }
    if (msg == WM_CAPTURECHANGED || msg == WM_CANCELMODE) pressed = false;
    if (msg == WM_MOUSEMOVE) {
        TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, h, 0};
        TrackMouseEvent(&track);
    }
    if (msg == WM_MOUSEMOVE || msg == WM_MOUSELEAVE || msg == WM_CAPTURECHANGED)
        InvalidateRect(h, nullptr, FALSE);
    if (msg == WM_NCDESTROY) RemoveWindowSubclass(h, OnlineTabSubclass, 0);
    return DefSubclassProc(h, msg, wp, lp);
}

void RunBrowseChip(int index) {
    if (index < 0 || index >= (int)std::size(ui::kOnlineBrowseChips)) return;
    if (!EnsureOnlineSearchEnabled()) return;
    std::wstring q = FromUtf8(ui::kOnlineBrowseChips[index].query);
    OnlineSearchState& s = State();
    s.browseQuery = q;
    g.restoringView = true;
    SetTextIfChanged(g.search, q);
    g.restoringView = false;
    OnlineSearchQueryChanged(q);
    OnlineSearchTimer();
    UpdateStatus();
    if (s_browse) SetFocus(s_browse);
}

void DrawBrowse(HDC dc, RECT rc) {
    const Palette& p = P();
    FillSolid(dc, rc, WindowBg());
    SetBkMode(dc, TRANSPARENT);
    OnlineSearchState& s = State();

    // Header toolbar.
    const int hdrH = BrowseHeaderHeight();
    FillSolid(dc, {0, 0, rc.right, hdrH}, SurfaceColor());
    FillSolid(dc, {0, hdrH - 1, rc.right, hdrH}, Ref(p.border));
    const BrowseHeaderLayout hdr = LayoutBrowseHeader(rc);
    const std::vector<int> filtered = BrowseFilteredIndices();

    HGDIOBJ old = SelectObject(dc, g.fontBold);
    SetTextColor(dc, TextColor());
    std::wstring title = L"Online browse";
    if (!s.modeLabel.empty()) title = s.modeLabel;
    else if (!s.browseQuery.empty()) title = s.browseQuery;
    if (!filtered.empty() && !s.searching) {
        wchar_t suffix[40]{};
        bool anyAlb = false;
        for (int idx : filtered) anyAlb |= s.rows[idx].track.isAlbum;
        swprintf_s(suffix, L"  \x00B7  %zu %ls%ls", filtered.size(),
                   s.filter == BrowseFilter::Albums ? L"album" : (anyAlb ? L"result" : L"song"),
                   filtered.size() == 1 ? L"" : L"s");
        title += suffix;
    } else if (s.searching) {
        title += L"  \x00B7  Searching...";
    }
    DrawCell(dc, title.c_str(), {S(12), 0, hdr.titleRight, hdrH - 1});

    SelectObject(dc, g.font);
    if (hdr.filterAll.right > hdr.filterAll.left) {
        DrawPillButton(dc, hdr.filterAll, L"All", s.filter == BrowseFilter::All, s.browseHoverHdr == 1);
        DrawPillButton(dc, hdr.filterSongs, L"Songs", s.filter == BrowseFilter::Songs, s.browseHoverHdr == 2);
        DrawPillButton(dc, hdr.filterAlbums, L"Albums", s.filter == BrowseFilter::Albums, s.browseHoverHdr == 3);
    }
    DrawPillButton(dc, hdr.viewToggle, s.browseGrid ? L"List" : L"Grid", false, s.browseHoverHdr == 4);
    DrawPillButton(dc, hdr.fullToggle, s_browseExpanded ? L"Exit full" : L"Fullscreen", s_browseExpanded,
                   s.browseHoverHdr == 5);

    if (!online::Config().searchMusic) {
        RECT msgRc{S(16), hdrH + S(28), rc.right - S(16), hdrH + S(72)};
        SetTextColor(dc, SubColor());
        DrawTextW(dc, L"Online search is off. Turn it on to browse songs, genres, decades and album covers.", -1,
                  &msgRc, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);
        RECT btn{S(16), hdrH + S(82), S(168), hdrH + S(112)};
        DrawPillButton(dc, btn, L"Turn on online search...", true, s.hoverPrompt);
        SelectObject(dc, old);
        return;
    }

    // Always-available single-row quick-mix discovery chip bar.
    const int bodyTop = BrowseBodyTop();
    FillSolid(dc, {0, hdrH, rc.right, bodyTop}, SurfaceColor());
    FillSolid(dc, {0, bodyTop - 1, rc.right, bodyTop}, Ref(p.border));
    const auto chips = LayoutBrowseChipBar(rc);
    const std::string curQueryNorm = online::NormalizeSearchQuery(s.browseQuery);
    for (size_t i = 0; i < chips.size(); ++i) {
        std::wstring lbl = FromUtf8(ui::kOnlineBrowseChips[i].label);
        const bool active = _stricmp(curQueryNorm.c_str(), ui::kOnlineBrowseChips[i].query) == 0;
        DrawPillButton(dc, chips[i], lbl.c_str(), active, s.browseHoverChip == (int)i);
    }

    if (s.browseQuery.empty() || (filtered.empty() && !s.searching && !online::SearchableQuery(s.browseQuery))) {
        SetTextColor(dc, SubColor());
        RECT hintRc{S(16), bodyTop + S(22), rc.right - S(16), bodyTop + S(74)};
        DrawTextW(dc,
                  L"Pick a mix above or search for anything — try \"rap songs\", \"best rock music from 1980s\", "
                  L"\"songs like Daft Punk\", \"best Queen songs\", or \"music for studying\".",
                  -1, &hintRc, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);
        SelectObject(dc, old);
        return;
    }

    if (filtered.empty()) {
        SetTextColor(dc, SubColor());
        const wchar_t* msg = s.searching ? L"Looking up songs online..."
                                         : (s.status.empty() ? L"No online matches for this search." : s.status.c_str());
        DrawCell(dc, msg, {S(16), bodyTop + S(24), rc.right - S(16), bodyTop + S(60)}, DT_CENTER);
        SelectObject(dc, old);
        return;
    }

    const int contentW = BrowseContentWidth(rc.right, rc.bottom, (int)filtered.size());
    HRGN clip = CreateRectRgn(0, bodyTop, contentW, rc.bottom);
    SelectClipRgn(dc, clip);
    const bool focused = GetFocus() == s_browse;

    if (s.browseGrid) {
        const int cols = BrowseColumns(contentW);
        const int cw = BrowseCardWidth(contentW, cols);
        const int stride = BrowseCardHeight(cw) + S(10);
        const int firstRow = std::max(0, (s.browseScroll - S(10)) / std::max(1, stride));
        const int lastRow = (s.browseScroll + (rc.bottom - bodyTop)) / std::max(1, stride) + 1;
        const int first = std::max(0, firstRow * cols);
        const int last = std::min<int>((int)filtered.size(), (lastRow + 1) * cols);

        for (int vi = first; vi < last; ++vi) {
            const OnlineRow& r = s.rows[filtered[vi]];
            const RECT card = BrowseCardRect(vi, contentW);
            if (card.bottom <= bodyTop || card.top >= rc.bottom) continue;
            const bool sel = vi == s.browseSelected;
            const bool hot = !sel && vi == s.browseHover;
            const COLORREF bg = sel ? Ref(p.select) : hot ? Ref(p.hover) : Ref(p.surface);
            const COLORREF fg = sel ? Ref(p.selectText) : TextColor();
            const COLORREF sub = sel ? Ref(p.selectText) : SubColor();
            FillSolid(dc, card, bg);
            HGDIOBJ oldPen = SelectObject(dc, GetStockObject(DC_PEN));
            HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
            SetDCPenColor(dc, Ref(sel ? p.accent : hot ? p.sub : p.border));
            Rectangle(dc, card.left, card.top, card.right, card.bottom);
            SelectObject(dc, oldPen);
            SelectObject(dc, oldBrush);

            const RECT art = BrowseCardArtRect(card);
            if (const ArtImage* img = LookupOrRequestCover(r.track)) DrawCoverArt(dc, art, *img);
            else DrawCoverPlaceholder(dc, art, FromUtf8(r.track.album.empty() ? r.track.title : r.track.album));
            DrawCoverFrame(dc, art);

            if (r.track.isAlbum) {
                RECT badge{art.left + S(5), art.top + S(5), art.left + S(48), art.top + S(21)};
                FillSolid(dc, badge, Ref(p.accent));
                SetTextColor(dc, Ref(TextOn(p.accent)));
                SelectObject(dc, g.fontBold);
                DrawCell(dc, L"Album", badge, DT_CENTER);
            }

            if (hot || sel) {
                const RECT playRc = BrowseCardPlayRect(art);
                const bool playHot = vi == s.browseHover && s.browseHoverPlay;
                FillSolid(dc, playRc, Ref(playHot ? p.text : p.accent));
                SetTextColor(dc, Ref(playHot ? TextOn(p.text) : TextOn(p.accent)));
                SelectObject(dc, g.fontBold);
                DrawCell(dc, r.track.isAlbum ? L"\x25B8" : L"\x25B6", playRc, DT_CENTER);
            }

            const int tx0 = card.left + S(8), tx1 = card.right - S(8);
            int ty = art.bottom + S(6);
            SelectObject(dc, g.fontBold);
            SetTextColor(dc, fg);
            DrawUtf8Cell(dc, r.track.title, {tx0, ty, tx1, ty + S(18)});
            ty += S(18);
            SelectObject(dc, g.font);
            SetTextColor(dc, sub);
            DrawUtf8Cell(dc, r.track.artist, {tx0, ty, tx1, ty + S(16)});

            const RECT saveRc = BrowseCardSaveRect(card);
            std::wstring meta;
            if (r.track.isAlbum) {
                meta = r.track.trackCount ? (std::to_wstring(r.track.trackCount) + L" tracks") : L"Album";
            } else if (r.track.durationSec > 0) {
                meta = FormatDuration((double)r.track.durationSec);
            } else if (!r.track.album.empty()) {
                meta = FromUtf8(r.track.album);
            }
            DrawCell(dc, meta.c_str(), {tx0, saveRc.top, saveRc.left - S(4), saveRc.bottom});

            if (!r.track.isAlbum && r.saved) {
                SetTextColor(dc, sel ? Ref(p.selectText) : Ref(p.ok));
                DrawCell(dc, L"Saved", saveRc, DT_CENTER);
            } else {
                const bool saveHot = vi == s.browseHover && s.browseHoverSave;
                FillSolid(dc, saveRc, Ref(saveHot ? p.accent : sel ? p.surface2 : p.bg));
                SetTextColor(dc, Ref(saveHot ? TextOn(p.accent) : p.accent));
                DrawCell(dc, r.track.isAlbum ? L"Open" : L"Save", saveRc, DT_CENTER);
            }
            if (sel && focused && g.showFocusBoxes) {
                RECT fr = card;
                InflateRect(&fr, -S(2), -S(2));
                SetTextColor(dc, fg);
                SetBkColor(dc, bg);
                DrawFocusRect(dc, &fr);
            }
        }
    } else {
        const int rh = BrowseListRowHeight();
        const int first = std::max(0, (s.browseScroll - S(4)) / rh);
        const int last = std::min<int>((int)filtered.size(), (s.browseScroll + (rc.bottom - bodyTop)) / rh + 2);
        for (int vi = first; vi < last; ++vi) {
            const OnlineRow& r = s.rows[filtered[vi]];
            const RECT rr = BrowseListRowRect(vi, contentW);
            if (rr.bottom <= bodyTop || rr.top >= rc.bottom) continue;
            const bool sel = vi == s.browseSelected;
            const bool hot = !sel && vi == s.browseHover;
            const COLORREF bg = sel ? Ref(p.select) : hot ? Ref(p.hover) : vi % 2 ? Ref(RowStripe(p)) : WindowBg();
            const COLORREF fg = sel ? Ref(p.selectText) : TextColor();
            const COLORREF sub = sel ? Ref(p.selectText) : SubColor();
            FillSolid(dc, rr, bg);

            const int artSz = S(36);
            const RECT art{S(10), rr.top + (rh - artSz) / 2, S(10) + artSz, rr.top + (rh - artSz) / 2 + artSz};
            if (const ArtImage* img = LookupOrRequestCover(r.track)) DrawCoverArt(dc, art, *img);
            else DrawCoverPlaceholder(dc, art, FromUtf8(r.track.album.empty() ? r.track.title : r.track.album));
            DrawCoverFrame(dc, art);

            const RECT saveRc = BrowseListSaveRect(rr);
            const int durW = DurationColWidth();
            const int durRight = saveRc.left - S(10);
            const int x0 = art.right + S(10);
            const int avail = std::max(S(80), durRight - durW - x0 - S(10));
            const int mainW = avail * 58 / 100;
            const int albumW = avail - mainW;

            SelectObject(dc, g.fontBold);
            SetTextColor(dc, fg);
            DrawUtf8Cell(dc, r.track.title, {x0, rr.top + S(5), x0 + mainW - S(8), rr.top + S(24)});
            SelectObject(dc, g.font);
            SetTextColor(dc, sub);
            DrawUtf8Cell(dc, r.track.artist, {x0, rr.top + S(24), x0 + mainW - S(8), rr.bottom - S(4)});

            const std::string albumCol = r.track.isAlbum
                ? (r.track.trackCount > 0 ? "Album \xC2\xB7 " + std::to_string(r.track.trackCount) +
                                                (r.track.trackCount == 1 ? " track" : " tracks")
                                          : std::string("Album"))
                : r.track.album;
            DrawUtf8Cell(dc, albumCol, {x0 + mainW, rr.top, x0 + mainW + albumW - S(8), rr.bottom});

            if (!r.track.isAlbum && r.track.durationSec > 0)
                DrawCell(dc, FormatDuration((double)r.track.durationSec).c_str(),
                         {durRight - durW, rr.top, durRight, rr.bottom}, DT_RIGHT);

            if (!r.track.isAlbum && r.saved) {
                SetTextColor(dc, sel ? Ref(p.selectText) : Ref(p.ok));
                DrawCell(dc, L"Saved", saveRc, DT_CENTER);
            } else {
                const bool saveHot = vi == s.browseHover && s.browseHoverSave;
                FillSolid(dc, saveRc, Ref(saveHot ? p.accent : sel ? p.surface2 : p.surface));
                SetTextColor(dc, Ref(saveHot ? TextOn(p.accent) : p.accent));
                DrawCell(dc, r.track.isAlbum ? L"Open" : L"Save", saveRc, DT_CENTER);
            }
            if (sel && focused && g.showFocusBoxes) {
                SetTextColor(dc, fg);
                SetBkColor(dc, bg);
                DrawFocusRect(dc, &rr);
            }
        }
    }

    SelectClipRgn(dc, nullptr);
    DeleteObject(clip);

    // Custom themed scrollbar (replaces the unthemed white Win32 scrollbar).
    const RECT thumb = BrowseThumbRect(rc, (int)filtered.size());
    if (thumb.bottom > thumb.top) {
        const RECT track = BrowseScrollbarRect(rc);
        FillSolid(dc, track, SurfaceColor());
        RECT bar = thumb;
        InflateRect(&bar, -S(2), 0);
        FillSolid(dc, bar, Ref(s.browseDragSb ? p.accent : s.browseHoverSb ? p.sub : p.border));
    }

    SelectObject(dc, old);
}

int HitBrowseHeader(POINT pt, const RECT& rc) {
    if (pt.y >= BrowseHeaderHeight()) return 0;
    const BrowseHeaderLayout h = LayoutBrowseHeader(rc);
    if (PtInRect(&h.filterAll, pt)) return 1;
    if (PtInRect(&h.filterSongs, pt)) return 2;
    if (PtInRect(&h.filterAlbums, pt)) return 3;
    if (PtInRect(&h.viewToggle, pt)) return 4;
    if (PtInRect(&h.fullToggle, pt)) return 5;
    return 0;
}

int HitBrowseItem(POINT pt, const RECT& rc, const std::vector<int>& filtered, bool& onSave, bool& onPlay) {
    onSave = onPlay = false;
    const int bodyTop = BrowseBodyTop();
    const int contentW = BrowseContentWidth(rc.right, rc.bottom, (int)filtered.size());
    if (!sp || pt.y < bodyTop || pt.y >= rc.bottom || pt.x >= contentW || filtered.empty()) return -1;
    if (sp->browseGrid) {
        for (int vi = 0; vi < (int)filtered.size(); ++vi) {
            const RECT card = BrowseCardRect(vi, contentW);
            if (card.bottom <= bodyTop || card.top >= rc.bottom) continue;
            if (!PtInRect(&card, pt)) continue;
            const RECT saveRc = BrowseCardSaveRect(card);
            const RECT playRc = BrowseCardPlayRect(BrowseCardArtRect(card));
            onSave = PtInRect(&saveRc, pt) != FALSE;
            onPlay = !onSave && PtInRect(&playRc, pt) != FALSE;
            return vi;
        }
        return -1;
    }
    const int vi = (pt.y - bodyTop - S(4) + sp->browseScroll) / BrowseListRowHeight();
    if (vi < 0 || vi >= (int)filtered.size()) return -1;
    const RECT rr = BrowseListRowRect(vi, contentW);
    const RECT saveRc = BrowseListSaveRect(rr);
    onSave = PtInRect(&saveRc, pt) != FALSE;
    return vi;
}

LRESULT CALLBACK OnlineBrowseProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_ERASEBKGND: return 1;
        case WM_PAINT:
            DoubleBufferedPaint(h, DrawBrowse);
            return 0;
        case WM_SIZE:
            UpdateBrowseScroll();
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        case WM_MOUSEMOVE: {
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, h, 0};
            TrackMouseEvent(&tme);
            RECT rc{};
            GetClientRect(h, &rc);
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            OnlineSearchState& s = State();
            const auto filtered = BrowseFilteredIndices();
            if (s.browseDragSb) {
                const int max = BrowseMaxScroll(rc.right, rc.bottom, (int)filtered.size());
                const RECT track = BrowseScrollbarRect(rc);
                const RECT thumb = BrowseThumbRect(rc, (int)filtered.size());
                const int travel = std::max(1, (int)((track.bottom - track.top) - (thumb.bottom - thumb.top)));
                const int rel = std::clamp((int)pt.y - (int)track.top - s.browseDragOffset, 0, travel);
                s.browseScroll = MulDiv(rel, max, travel);
                UpdateBrowseScroll();
                InvalidateRect(h, nullptr, FALSE);
                return 0;
            }
            const int hdrHit = HitBrowseHeader(pt, rc);
            int chipHit = -1;
            bool promptHit = false;
            bool sbHit = false;
            int itemHit = -1;
            bool onSave = false, onPlay = false;
            if (!online::Config().searchMusic) {
                RECT btn{S(16), BrowseHeaderHeight() + S(82), S(168), BrowseHeaderHeight() + S(112)};
                promptHit = PtInRect(&btn, pt) != FALSE;
            } else {
                const auto chips = LayoutBrowseChipBar(rc);
                for (size_t i = 0; i < chips.size(); ++i)
                    if (PtInRect(&chips[i], pt)) {
                        chipHit = (int)i;
                        break;
                    }
                const RECT sb = BrowseScrollbarRect(rc);
                sbHit = BrowseMaxScroll(rc.right, rc.bottom, (int)filtered.size()) > 0 && PtInRect(&sb, pt) != FALSE;
                if (chipHit < 0 && !sbHit && !filtered.empty())
                    itemHit = HitBrowseItem(pt, rc, filtered, onSave, onPlay);
            }
            if (hdrHit != s.browseHoverHdr || chipHit != s.browseHoverChip || promptHit != s.hoverPrompt ||
                sbHit != s.browseHoverSb || itemHit != s.browseHover || onSave != s.browseHoverSave ||
                onPlay != s.browseHoverPlay) {
                s.browseHoverHdr = hdrHit;
                s.browseHoverChip = chipHit;
                s.hoverPrompt = promptHit;
                s.browseHoverSb = sbHit;
                s.browseHover = itemHit;
                s.browseHoverSave = onSave;
                s.browseHoverPlay = onPlay;
                InvalidateRect(h, nullptr, FALSE);
            }
            return 0;
        }
        case WM_LBUTTONUP:
        case WM_CAPTURECHANGED:
            if (sp && sp->browseDragSb) {
                sp->browseDragSb = false;
                if (GetCapture() == h) ReleaseCapture();
                InvalidateRect(h, nullptr, FALSE);
            }
            return 0;
        case WM_MOUSELEAVE:
            if (sp) {
                sp->browseHoverHdr = 0;
                sp->browseHoverChip = -1;
                sp->browseHover = -1;
                sp->browseHoverSave = sp->browseHoverPlay = sp->hoverPrompt = sp->browseHoverSb = false;
            }
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        case WM_LBUTTONDOWN: {
            SetFocus(h);
            RECT rc{};
            GetClientRect(h, &rc);
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            OnlineSearchState& s = State();
            if (const int hdrHit = HitBrowseHeader(pt, rc)) {
                if (hdrHit == 1) s.filter = BrowseFilter::All;
                else if (hdrHit == 2) s.filter = BrowseFilter::Songs;
                else if (hdrHit == 3) s.filter = BrowseFilter::Albums;
                else if (hdrHit == 4) s.browseGrid = !s.browseGrid;
                else if (hdrHit == 5) {
                    ToggleOnlineBrowseExpanded();
                    return 0;
                }
                s.browseScroll = 0;
                s.browseSelected = BrowseFilteredIndices().empty() ? -1 : 0;
                UpdateBrowseScroll();
                InvalidateRect(h, nullptr, FALSE);
                return 0;
            }
            if (!online::Config().searchMusic) {
                RECT btn{S(16), BrowseHeaderHeight() + S(82), S(168), BrowseHeaderHeight() + S(112)};
                if (PtInRect(&btn, pt)) EnsureOnlineSearchEnabled();
                return 0;
            }
            const auto chips = LayoutBrowseChipBar(rc);
            for (size_t i = 0; i < chips.size(); ++i) {
                if (PtInRect(&chips[i], pt)) {
                    RunBrowseChip((int)i);
                    return 0;
                }
            }
            const auto filtered = BrowseFilteredIndices();
            const int maxScroll = BrowseMaxScroll(rc.right, rc.bottom, (int)filtered.size());
            const RECT sb = BrowseScrollbarRect(rc);
            if (maxScroll > 0 && PtInRect(&sb, pt)) {
                const RECT thumb = BrowseThumbRect(rc, (int)filtered.size());
                if (PtInRect(&thumb, pt)) {
                    s.browseDragSb = true;
                    s.browseDragOffset = pt.y - thumb.top;
                    SetCapture(h);
                } else {
                    const int trackH = std::max(1, (int)(sb.bottom - sb.top));
                    s.browseScroll = MulDiv(pt.y - sb.top, maxScroll, trackH);
                    UpdateBrowseScroll();
                }
                InvalidateRect(h, nullptr, FALSE);
                return 0;
            }
            bool onSave = false, onPlay = false;
            const int vi = HitBrowseItem(pt, rc, filtered, onSave, onPlay);
            if (vi >= 0) {
                s.browseSelected = vi;
                InvalidateRect(h, nullptr, FALSE);
                const OnlineRow& row = s.rows[filtered[vi]];
                if (onSave && (row.track.isAlbum || !row.saved))
                    StartResolve(row.track, ResolveAction::SaveToLibrary);
                else if (onPlay)
                    StartResolve(row.track, ResolveAction::PlayNow);
            }
            return 0;
        }
        case WM_LBUTTONDBLCLK: {
            RECT rc{};
            GetClientRect(h, &rc);
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            if (pt.y < BrowseHeaderHeight() && !HitBrowseHeader(pt, rc)) {
                ToggleOnlineBrowseExpanded();
                return 0;
            }
            if (!online::Config().searchMusic || !sp) return 0;
            const auto filtered = BrowseFilteredIndices();
            bool onSave = false, onPlay = false;
            const int vi = HitBrowseItem(pt, rc, filtered, onSave, onPlay);
            if (vi >= 0 && !onSave) {
                sp->browseSelected = vi;
                StartResolve(sp->rows[filtered[vi]].track, ResolveAction::PlayNow);
            }
            return 0;
        }
        case WM_RBUTTONUP: {
            if (!online::Config().searchMusic || !sp) return 0;
            RECT rc{};
            GetClientRect(h, &rc);
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            const auto filtered = BrowseFilteredIndices();
            bool onSave = false, onPlay = false;
            const int vi = HitBrowseItem(pt, rc, filtered, onSave, onPlay);
            if (vi >= 0) {
                sp->browseSelected = vi;
                InvalidateRect(h, nullptr, FALSE);
                ClientToScreen(h, &pt);
                ShowContextMenu(h, filtered[vi], pt);
            }
            return 0;
        }
        case WM_MOUSEWHEEL: {
            if (!sp) return 0;
            const int delta = GET_WHEEL_DELTA_WPARAM(wp);
            const int step = sp->browseGrid ? S(90) : BrowseListRowHeight() * 3;
            sp->browseScroll -= MulDiv(delta, step, WHEEL_DELTA);
            UpdateBrowseScroll();
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        case WM_VSCROLL: {
            if (!sp) return 0;
            RECT rc{};
            GetClientRect(h, &rc);
            const int bodyH = std::max(S(60), (int)rc.bottom - BrowseHeaderHeight());
            const int line = sp->browseGrid ? S(64) : BrowseListRowHeight();
            switch (LOWORD(wp)) {
                case SB_LINEUP: sp->browseScroll -= line; break;
                case SB_LINEDOWN: sp->browseScroll += line; break;
                case SB_PAGEUP: sp->browseScroll -= bodyH; break;
                case SB_PAGEDOWN: sp->browseScroll += bodyH; break;
                case SB_THUMBTRACK:
                case SB_THUMBPOSITION: {
                    SCROLLINFO si{sizeof(si), SIF_TRACKPOS};
                    GetScrollInfo(h, SB_VERT, &si);
                    sp->browseScroll = si.nTrackPos;
                    break;
                }
            }
            UpdateBrowseScroll();
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        case WM_GETDLGCODE: return DLGC_WANTARROWS | DLGC_WANTCHARS;
        case WM_KEYDOWN: {
            if (!sp) return 0;
            OnlineSearchState& s = *sp;
            if (wp == VK_F11) {
                ToggleOnlineBrowseExpanded();
                return 0;
            }
            if (wp == VK_ESCAPE) {
                if (s_browseExpanded) ToggleOnlineBrowseExpanded();
                else SetFocus(g.search);
                return 0;
            }
            if (wp == VK_SPACE) {
                TogglePause();
                return 0;
            }
            const auto filtered = BrowseFilteredIndices();
            const int n = (int)filtered.size();
            if (!n) return 0;
            RECT rc{};
            GetClientRect(h, &rc);
            const int contentW = BrowseContentWidth(rc.right, rc.bottom, n);
            const int cols = s.browseGrid ? BrowseColumns(contentW) : 1;
            int next = -1;
            if (wp == VK_LEFT) next = std::max(0, s.browseSelected - 1);
            else if (wp == VK_RIGHT) next = std::min(n - 1, s.browseSelected + 1);
            else if (wp == VK_UP) next = std::max(0, s.browseSelected - cols);
            else if (wp == VK_DOWN) next = std::min(n - 1, s.browseSelected + cols);
            else if (wp == VK_HOME) next = 0;
            else if (wp == VK_END) next = n - 1;
            else if (wp == VK_PRIOR) next = std::max(0, s.browseSelected - cols * 3);
            else if (wp == VK_NEXT) next = std::min(n - 1, s.browseSelected + cols * 3);
            if (next >= 0) {
                s.browseSelected = next;
                EnsureBrowseVisible(s.browseSelected);
                InvalidateRect(h, nullptr, FALSE);
                return 0;
            }
            const int sel = std::clamp(s.browseSelected, 0, n - 1);
            if (wp == VK_RETURN) {
                StartResolve(s.rows[filtered[sel]].track,
                             GetKeyState(VK_SHIFT) < 0 ? ResolveAction::PlayNext : ResolveAction::PlayNow);
                return 0;
            }
            if (wp == 'S' && GetKeyState(VK_CONTROL) >= 0) {
                const OnlineRow& row = s.rows[filtered[sel]];
                if (row.track.isAlbum || !row.saved) StartResolve(row.track, ResolveAction::SaveToLibrary);
                return 0;
            }
            if (wp == 'Q' && GetKeyState(VK_CONTROL) < 0) {
                StartResolve(s.rows[filtered[sel]].track, ResolveAction::AddToQueue);
                return 0;
            }
            if (wp == VK_APPS || (wp == VK_F10 && GetKeyState(VK_SHIFT) < 0)) {
                RECT item = s.browseGrid ? BrowseCardRect(sel, contentW) : BrowseListRowRect(sel, contentW);
                POINT pt{item.left + S(24), item.bottom};
                ClientToScreen(h, &pt);
                ShowContextMenu(h, filtered[sel], pt);
                return 0;
            }
            return 0;
        }
        case WM_SETFOCUS:
        case WM_KILLFOCUS:
            InvalidateRect(h, nullptr, FALSE);
            return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

}  // namespace

void CreateOnlineSearch(HWND parent) {
    RegisterAppClass(kOnlineSearchClass, OnlineSearchProc, CS_DBLCLKS, false);
    s_hwnd = CreateWindowExW(0, kOnlineSearchClass, L"Online search results", WS_CHILD | WS_TABSTOP, 0, 0, 0, 0,
                             parent, nullptr, g.inst, nullptr);
    RegisterAppClass(kOnlineBrowseClass, OnlineBrowseProc, CS_DBLCLKS, false);
    s_tab = CreateWindowExW(0, WC_BUTTONW, L"Online", WS_CHILD | WS_TABSTOP | BS_OWNERDRAW, 0, 0, 0, 0, parent,
                            (HMENU)(INT_PTR)IDC_ONLINE_TAB, g.inst, nullptr);
    SetWindowSubclass(s_tab, OnlineTabSubclass, 0, 0);
    s_browse = CreateWindowExW(0, kOnlineBrowseClass,
                               L"Online browse. Arrow keys move, Enter plays, S saves, F11 toggles fullscreen.",
                               WS_CHILD | WS_TABSTOP, 0, 0, 0, 0, parent, nullptr, g.inst, nullptr);
    s_browseOpen = s_browseTabOpen = s_browseExpanded = false;
    if (sp) sp->shuttingDown = false;
}

HWND OnlineSearchWindow() { return s_hwnd; }
HWND OnlineBrowseTab() { return s_tab; }
HWND OnlineBrowseView() { return s_browse; }

bool OnlineBrowseActive() { return s_browseOpen; }
bool OnlineBrowseTabOpen() { return s_browseTabOpen; }
bool OnlineBrowseExpanded() { return s_browseOpen && s_browseExpanded; }
size_t OnlineBrowseCount() { return sp ? BrowseFilteredIndices().size() : 0; }

void OnlineBrowseUnloadVisuals() {
    CancelCoverWorker();
    if (!sp) return;
    sp->covers.clear();
    sp->covers.shrink_to_fit();
    sp->coverQueued.clear();
    sp->coverQueued.shrink_to_fit();
}

void ActivateOnlineBrowse(bool expand) {
    if (g.size >= ViewSize::Spotlight) SetViewSize(ViewSize::Normal);
    LeaveRadio();
    LeaveShelf();
    OnlineSearchState& s = State();
    const bool already = s_browseOpen;
    const std::wstring carryQuery = (!already && !g.filter.empty()) ? g.filter : std::wstring();
    s_browseTabOpen = true;
    if (expand) s_browseExpanded = true;
    if (already) {
        Layout();
        UpdateBrowseScroll();
        InvalidateOnlineViews();
        if (s_browse) SetFocus(s_browse);
        return;
    }
    CapturePlaylistPosition();
    s_browseOpen = true;
    if (!carryQuery.empty()) s.browseQuery = carryQuery;
    TabCtrl_SetCurSel(g.tabs, -1);
    g.restoringView = true;
    SetTextIfChanged(g.search, s.browseQuery);
    g.restoringView = false;
    UpdateSearchCue();
    if (!s.browseQuery.empty() && online::Config().searchMusic && s.query != s.browseQuery) {
        OnlineSearchQueryChanged(s.browseQuery);
        OnlineSearchTimer();
    } else if (!s.rows.empty() && s.browseSelected < 0) {
        s.browseSelected = 0;
    }
    Layout();
    UpdateBrowseScroll();
    UpdateStatus();
    InvalidateRect(g.tabs, nullptr, FALSE);
    InvalidateOnlineViews();
    if (s_browse) SetFocus(s.browseQuery.empty() ? g.search : s_browse);
}

void LeaveOnlineBrowse() {
    if (!s_browseOpen) return;
    if (sp) sp->browseQuery = WindowText(g.search);
    s_browseOpen = false;
    s_browseExpanded = false;
    OnlineBrowseUnloadVisuals();
    g.statsDirty = true;
    if (s_tab) InvalidateRect(s_tab, nullptr, FALSE);
}

void CloseOnlineBrowse() {
    const bool focusTabs = s_browseOpen || GetFocus() == s_tab;
    s_browseTabOpen = false;
    s_browseExpanded = false;
    OnlineBrowseUnloadVisuals();
    if (sp) {
        sp->browseQuery.clear();
        sp->browseScroll = 0;
        sp->browseSelected = -1;
        sp->filter = BrowseFilter::All;
        if (s_browseOpen && g.filter.empty()) {
            CancelSearchWorker();
            sp->rows.clear();
            sp->rows.shrink_to_fit();
            sp->modeLabel.clear();
            sp->status.clear();
            sp->query.clear();
            sp->ownedRevision = UINT32_MAX;
            sp->owned = import::OwnedIndex();
        }
    }
    if (s_browseOpen) {
        s_browseOpen = false;
        ActivatePlaylist(g.active);
    } else {
        Layout();
    }
    if (focusTabs) SetFocus(g.tabs);
    ShowMessage(L"Online tab closed. Ctrl+Shift+B reopens it.");
}

void ToggleOnlineBrowseExpanded() {
    if (!s_browseOpen) {
        ActivateOnlineBrowse(true);
        return;
    }
    s_browseExpanded = !s_browseExpanded;
    Layout();
    UpdateBrowseScroll();
    InvalidateOnlineViews();
}

void OnlineBrowseSearchChanged() {
    if (!s_browseOpen) return;
    OnlineSearchState& s = State();
    s.browseQuery = WindowText(g.search);
    OnlineSearchQueryChanged(s.browseQuery);
    UpdateStatus();
}

void OnlineBrowseSearchNow() {
    if (!s_browseOpen) return;
    OnlineSearchState& s = State();
    s.browseQuery = WindowText(g.search);
    if (!online::SearchableQuery(s.browseQuery)) {
        OnlineSearchQueryChanged(s.browseQuery);
        return;
    }
    if (!EnsureOnlineSearchEnabled()) return;
    if (s.query == s.browseQuery && !s.searching && !s.rows.empty()) {
        const auto filtered = BrowseFilteredIndices();
        if (!filtered.empty()) {
            const int idx = std::clamp(s.browseSelected, 0, (int)filtered.size() - 1);
            StartResolve(s.rows[filtered[idx]].track, ResolveAction::PlayNow);
            return;
        }
    }
    s.query = s.browseQuery;
    OnlineSearchTimer();
}

void OnlineBrowseFocus() {
    if (!s_browseOpen || !s_browse) return;
    SetFocus(s_browse);
    if (sp && sp->browseSelected < 0 && !BrowseFilteredIndices().empty()) sp->browseSelected = 0;
    InvalidateRect(s_browse, nullptr, FALSE);
}

void OnlineBrowseFonts() {
    if (s_tab) SendMessageW(s_tab, WM_SETFONT, (WPARAM)g.font, TRUE);
    OnlineBrowseUnloadVisuals();
    InvalidateOnlineViews();
}

void DrawOnlineBrowseTab(const DRAWITEMSTRUCT* di) {
    RECT r = di->rcItem;
    FillSolid(di->hDC, r, Ref(s_browseOpen ? P().surface2 : P().surface));
    FillSolid(di->hDC, {r.left, r.bottom - S(1), r.right, r.bottom}, Ref(P().border));
    FillSolid(di->hDC, {r.left, r.top + S(5), r.left + 1, r.bottom - S(5)}, Ref(P().border));
    if (s_browseOpen) FillSolid(di->hDC, {r.left + S(6), r.bottom - S(2), r.right - S(6), r.bottom}, Ref(P().accent));
    SetBkMode(di->hDC, TRANSPARENT);
    HGDIOBJ old = SelectObject(di->hDC, g.font);
    RECT close = OnlineTabCloseRect(di->hwndItem);
    const int dot = std::max(4, S(5)), dy = (r.top + r.bottom - dot) / 2, dx = r.left + S(9);
    const bool busy = sp && (sp->searching || sp->resolving);
    FillSolid(di->hDC, {dx, dy, dx + dot, dy + dot}, Ref(busy ? P().playing : s_browseOpen ? P().accent : P().faint));
    SetTextColor(di->hDC, Ref(s_browseOpen ? P().text : P().sub));
    RECT tr{dx + dot + S(5), r.top, r.right - S(18), r.bottom};
    DrawTextW(di->hDC, L"Online", -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    POINT point{};
    GetCursorPos(&point);
    ScreenToClient(di->hwndItem, &point);
    RECT all{};
    GetClientRect(di->hwndItem, &all);
    if (PtInRect(&all, point)) {
        const bool hover = PtInRect(&close, point) != FALSE;
        if (hover) FillSolid(di->hDC, close, Ref(P().hover));
        SetTextColor(di->hDC, Ref(hover ? P().text : P().sub));
        DrawTextW(di->hDC, L"\x00D7", 1, &close, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }
    if ((di->itemState & ODS_FOCUS) && g.showFocusBoxes) {
        InflateRect(&r, -S(3), -S(3));
        DrawFocusRect(di->hDC, &r);
    }
    SelectObject(di->hDC, old);
}

bool OnlineSearchVisible() {
    if (!s_hwnd || RadioActive() || s_browseOpen || g.filter.empty()) return false;
    if (!online::SearchableQuery(g.filter)) return false;
    return online::Config().searchMusic || g.view.empty();
}

int OnlineSearchWantedHeight(int availH) {
    if (!OnlineSearchVisible() || availH <= 0) return 0;
    if (!online::Config().searchMusic) return std::min(availH, S(34));
    const int rows = std::max(1, (int)InlineVisibleCount());
    const int desired = HeaderHeight() + rows * RowHeight() + S(4);
    const int minH = std::min(availH, HeaderHeight() + RowHeight() * 2);
    const int maxH = g.view.empty() ? std::max(minH, availH - S(72)) : std::max(minH, availH * 45 / 100);
    return std::clamp(desired, minH, maxH);
}

void OnlineSearchQueryChanged(const std::wstring& query) {
    if (!sp && !online::SearchableQuery(query)) {
        UpdateLayoutIfNeeded();
        return;
    }
    OnlineSearchState& s = State();
    s.query = query;
    CancelSearchWorker();
    if (!online::SearchableQuery(query)) {
        s.rows.clear();
        s.modeLabel.clear();
        s.status.clear();
        s.selected = -1;
        s.browseSelected = -1;
        s.scroll = 0;
        s.browseScroll = 0;
        s.filter = BrowseFilter::All;
        OnlineBrowseUnloadVisuals();
        if (query.empty()) {
            s.ownedRevision = UINT32_MAX;
            s.owned = import::OwnedIndex();
        }
        UpdateBrowseScroll();
        UpdateLayoutIfNeeded();
        return;
    }
    if (online::Config().searchMusic) {
        s.status = L"Searching...";
        s.searching = true;
        if (!SetTimer(g.hwnd, kOnlineSearchTimer, 400, nullptr)) OnlineSearchTimer();
    }
    UpdateLayoutIfNeeded();
}

void OnlineSearchTimer() {
    KillTimer(g.hwnd, kOnlineSearchTimer);
    if (!sp) {
        UpdateLayoutIfNeeded();
        return;
    }
    OnlineSearchState& s = *sp;
    if (s.shuttingDown || !online::Config().searchMusic || !online::SearchableQuery(s.query)) {
        s.searching = false;
        UpdateLayoutIfNeeded();
        return;
    }
    if (s.searchWorkerBusy.load()) {
        SetTimer(g.hwnd, kOnlineSearchTimer, 80, nullptr);
        return;
    }
    if (s.searchWorker.joinable()) s.searchWorker.join();

    RefreshOwnedSnapshot();
    const std::string qUtf8 = online::NormalizeSearchQuery(s.query);
    if (qUtf8.size() < 2) {
        s.searching = false;
        UpdateLayoutIfNeeded();
        return;
    }
    const uint64_t gen = s.searchGen.Next();
    auto cancel = std::make_shared<online::Cancel>();
    s.searchCancel = cancel;
    s.searching = true;
    s.searchWorkerBusy = true;
    s.status = L"Searching...";
    InvalidateOnlineViews();

    const HWND target = g.hwnd;
    const std::wstring queryW = s.query;
    import::OwnedIndex ownedCopy = s.owned;
    OnlineSearchState* state = &s;
    s.searchWorker = std::thread([gen, queryW, qUtf8, ownedCopy = std::move(ownedCopy), cancel, target, state] {
        auto res = std::make_unique<SearchWorkerResult>();
        res->generation = gen;
        res->query = queryW;
        res->reply = online::SearchTracks(qUtf8, ownedCopy, *cancel, kMaxSearchResults);
        state->searchWorkerBusy = false;
        if (!PostMessageW(target, WM_APP_ONLINE_SEARCH, 0, (LPARAM)res.get())) return;
        res.release();
    });
}

void OnlineSearchViewUpdated() { UpdateLayoutIfNeeded(); }

void OnlineSearchSettingChanged() {
    SpotifyOnlineChanged();
    if (!online::Config().searchMusic) {
        CancelSearchWorker();
        OnlineBrowseUnloadVisuals();
        if (sp) {
            sp->rows.clear();
            sp->modeLabel.clear();
            sp->status.clear();
            sp->selected = -1;
            sp->browseSelected = -1;
            sp->scroll = 0;
            sp->browseScroll = 0;
        }
        UpdateBrowseScroll();
        UpdateLayoutIfNeeded();
    } else if (sp && online::SearchableQuery(s_browseOpen ? sp->browseQuery : sp->query)) {
        OnlineSearchQueryChanged(s_browseOpen ? sp->browseQuery : sp->query);
    } else {
        UpdateLayoutIfNeeded();
    }
}

void OnlineSearchTrimMemory() {
    OnlineBrowseUnloadVisuals();
    if (sp) {
        sp->ownedRevision = UINT32_MAX;
        sp->owned = import::OwnedIndex();
    }
    online::ClearSearchCache();
}

bool OnlineSearchFocus() {
    if (s_browseOpen) {
        OnlineBrowseFocus();
        return true;
    }
    if (!OnlineSearchVisible() || !s_hwnd) return false;
    SetFocus(s_hwnd);
    if (online::Config().searchMusic && sp && !sp->rows.empty() && sp->selected < 0) {
        sp->selected = 0;
        EnsureVisible(0);
    }
    InvalidateRect(s_hwnd, nullptr, FALSE);
    return true;
}

bool OnlineSearchActivateDefault() {
    if (s_browseOpen) {
        OnlineBrowseSearchNow();
        return true;
    }
    if (!OnlineSearchVisible()) return false;
    if (!online::Config().searchMusic) return EnsureOnlineSearchEnabled();
    if (!sp || sp->rows.empty()) return false;
    const int count = (int)InlineVisibleCount();
    const int idx = (sp->selected >= 0 && sp->selected < count) ? sp->selected : 0;
    StartResolve(sp->rows[idx].track, ResolveAction::PlayNow);
    return true;
}

void OnlineSearchPlay(const online::SearchTrack& track, bool next, bool queueEnd) {
    StartResolve(track, queueEnd ? ResolveAction::AddToQueue
                                 : (next ? ResolveAction::PlayNext : ResolveAction::PlayNow));
}

void OnlineSearchSave(const online::SearchTrack& track) { StartResolve(track, ResolveAction::SaveToLibrary); }

void OnlineSearchSaveAlbum(const online::SearchTrack& track) { StartResolve(track, ResolveAction::SaveAlbum); }

const import::OwnedIndex& OnlineSearchOwnedSnapshot() {
    RefreshOwnedSnapshot();
    return State().owned;
}

void OnOnlineSearchMessage(WPARAM wp, LPARAM lp) {
    if (wp == 1) {
        std::unique_ptr<CoverWorkerResult> res(reinterpret_cast<CoverWorkerResult*>(lp));
        if (!res || !sp) return;
        OnlineSearchState& s = *sp;
        if (s.shuttingDown || !s_browseOpen || !s.coverGen.Accepts(res->generation)) return;
        if (res->slot < kCoverWorkers) s.coverSlots[res->slot].inFlightUrl.clear();
        for (CoverEntry& ce : s.covers) {
            if (ce.url == res->url) {
                ce.used = ++s.coverTick;
                KickNextCoverWorker();
                return;
            }
        }
        if (s.covers.size() >= kMaxCachedCovers) {
            auto oldest = std::min_element(s.covers.begin(), s.covers.end(),
                                           [](const CoverEntry& a, const CoverEntry& b) { return a.used < b.used; });
            if (oldest != s.covers.end()) s.covers.erase(oldest);
        }
        ++s.coverTick;
        s.covers.push_back({std::move(res->url), std::move(res->image), s.coverTick, !res->ok});
        if (s_browse) InvalidateRect(s_browse, nullptr, FALSE);
        KickNextCoverWorker();
        return;
    }

    std::unique_ptr<SearchWorkerResult> res(reinterpret_cast<SearchWorkerResult*>(lp));
    if (!res || !sp) return;
    OnlineSearchState& s = *sp;
    if (s.shuttingDown || !s.searchGen.Accepts(res->generation)) return;
    s.searching = false;
    s.rows.clear();
    s.modeLabel = FromUtf8(res->reply.modeLabel);
    s.selected = -1;
    s.browseSelected = -1;
    s.scroll = 0;
    s.browseScroll = 0;
    s.filter = BrowseFilter::All;
    CancelCoverWorker();
    if (!res->reply.ok) {
        s.status = FromUtf8(res->reply.error);
        UpdateBrowseScroll();
        UpdateLayoutIfNeeded();
        if (s_browseOpen) UpdateStatus();
        return;
    }
    for (const auto& t : res->reply.tracks) s.rows.push_back({t});
    s.status.clear();
    if (!s.rows.empty()) {
        s.selected = 0;
        s.browseSelected = 0;
    }
    UpdateBrowseScroll();
    UpdateLayoutIfNeeded();
    if (s_browseOpen) UpdateStatus();
}

void OnOnlineResolveMessage(WPARAM, LPARAM lp) {
    std::unique_ptr<ResolveWorkerResult> res(reinterpret_cast<ResolveWorkerResult*>(lp));
    if (!sp) {
        if (res && !res->dir.empty()) RemoveTree(res->dir);
        return;
    }
    OnlineSearchState& s = *sp;
    auto runPending = [&] {
        if (!s.shuttingDown && s.hasPendingResolve) {
            s.hasPendingResolve = false;
            online::SearchTrack nextTrack = std::move(s.pendingTrack);
            ResolveAction nextAction = s.pendingAction;
            StartResolve(nextTrack, nextAction);
        }
    };
    if (!res) return;
    if (s.shuttingDown || !s.resolveGen.Accepts(res->generation)) {
        if (!res->dir.empty()) RemoveTree(res->dir);
        runPending();
        return;
    }
    s.resolving = false;
    if (res->action == ResolveAction::SaveAlbum) {
        if (!res->ok || res->albumList.tracks.empty()) {
            ShowMessage(L"Couldn't get album: " + FromUtf8(res->error.empty() ? "no tracks found" : res->error) + L".");
        } else {
            ShowWebFetchLists({std::move(res->albumList)});
        }
        InvalidateOnlineViews();
        runPending();
        return;
    }
    if (!res->ok || res->albumList.tracks.empty()) {
        if (!res->dir.empty()) RemoveTree(res->dir);
        ShowMessage(L"Couldn't get song: " + FromUtf8(res->error) + L".");
        InvalidateOnlineViews();
        runPending();
        return;
    }
    WebTrack& resolved = res->albumList.tracks[0];
    const TrackId id = DiscoverAddTrack(res->file, resolved, res->permanent, res->dir);
    if (id == kInvalidTrack) {
        ShowMessage(L"Couldn't open downloaded song.");
        return;
    }
    if (res->permanent) {
        for (OnlineRow& r : s.rows) {
            if (r.track.source == resolved.site && r.track.id == resolved.id) {
                r.saved = true;
                r.savedId = id;
            }
        }
        if (res->action == ResolveAction::SaveToLibrary)
            ShowMessage(L"Saved to your library: " + FromUtf8(resolved.title) + L".");
    } else {
        for (OnlineRow& r : s.rows) {
            if (r.track.source == resolved.site && r.track.id == resolved.id) r.previewId = id;
        }
    }

    QueueResolved(id, res->action);
    InvalidateOnlineViews();
    runPending();
}

void StopOnlineSearch() {
    if (sp) sp->shuttingDown = true;
    CancelSearchWorker();
    CancelResolveWorker();
    CancelCoverWorker();
    if (sp) {
        sp->hasPendingResolve = false;
        if (sp->searchWorker.joinable()) sp->searchWorker.join();
        if (sp->resolveWorker.joinable()) sp->resolveWorker.join();
        for (CoverSlot& slot : sp->coverSlots)
            if (slot.worker.joinable()) slot.worker.join();
    }
    if (g.hwnd) {
        MSG pending{};
        while (PeekMessageW(&pending, g.hwnd, WM_APP_ONLINE_SEARCH, WM_APP_ONLINE_SEARCH, PM_REMOVE)) {
            if (pending.wParam == 1) delete reinterpret_cast<CoverWorkerResult*>(pending.lParam);
            else delete reinterpret_cast<SearchWorkerResult*>(pending.lParam);
        }
        while (PeekMessageW(&pending, g.hwnd, WM_APP_ONLINE_RESOLVE, WM_APP_ONLINE_RESOLVE, PM_REMOVE)) {
            auto* r = reinterpret_cast<ResolveWorkerResult*>(pending.lParam);
            if (r && !r->dir.empty()) RemoveTree(r->dir);
            delete r;
        }
    }
    s_browseOpen = s_browseTabOpen = s_browseExpanded = false;
    delete sp;
    sp = nullptr;
    online::ClearSearchCache();
}

void OnlineSearchRemapTracks(const std::vector<TrackId>& mapping) {
    if (!sp) return;
    auto remap = [&](TrackId& id) {
        if (id == kNone) return;
        id = id < mapping.size() ? mapping[id] : kNone;
    };
    for (OnlineRow& r : sp->rows) {
        remap(r.savedId);
        remap(r.previewId);
    }
}

size_t OnlineSearchRowCount() { return sp ? sp->rows.size() : 0; }
size_t OnlineBrowseCoverCacheSize() { return sp ? sp->covers.size() : 0; }

void SetOnlineSearchTestRows(const std::vector<online::SearchTrack>& rows, const std::string& modeLabel) {
    OnlineSearchState& s = State();
    s.rows.clear();
    s.modeLabel = FromUtf8(modeLabel);
    s.searching = false;
    s.status.clear();
    for (const auto& t : rows) s.rows.push_back({t});
    s.selected = s.rows.empty() ? -1 : 0;
    s.browseSelected = s.rows.empty() ? -1 : 0;
    s.scroll = 0;
    s.browseScroll = 0;
    s.filter = BrowseFilter::All;
    UpdateBrowseScroll();
    UpdateLayoutIfNeeded();
}

void SetOnlineBrowseTestCover(const std::string& url) {
    OnlineSearchState& s = State();
    ArtImage img;
    img.width = img.height = 4;
    img.pixels.assign(16, 0x004488CCu);
    ++s.coverTick;
    s.covers.push_back({url, std::move(img), s.coverTick, false});
}

}  // namespace app
