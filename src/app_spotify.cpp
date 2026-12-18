// Spotify-style stream-and-download theme (app_spotify.h): left "Your Library" rail, top
// Home/Search/Downloads bar, scrollable Home canvas with atmospheric gradient, filter pills,
// 2x4 Jump back in cards, and floating borderless cover shelves, plus in-place Album / Artist /
// Playlist / Search / Downloads pages with Back/Forward history, background next-track
// pre-resolving, Heart-to-own previews, and inline download progress rings.
#include "app.h"

#include "release_radar.h"
#include "theme_win.h"

#include <objbase.h>
#include <shlwapi.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <mutex>
#include <thread>

namespace app {
bool PushDownloadItem(online::SearchTrack tr, std::string albKey, std::string plTitle, bool fav);
namespace {

const wchar_t kSpotifyNavClass[] = L"CordinalSpotifyNav";
const wchar_t kSpotifyViewClass[] = L"CordinalSpotifyView";
constexpr size_t kMaxCovers = 128;
constexpr size_t kCoverWorkers = 4;
constexpr size_t kMaxHistory = 32;

enum class JobKind : uint8_t { Cover, Home, Album, Artist, Playlist, Genre, Search, Play, PreResolve, Download };

enum class PageKind : int {
    Home = 0, Search, Album, Artist, Playlist, Downloads,
    LibTracks, LibAlbums, LibArtists, Radio, Shelf,
};

enum class CardAction : uint8_t {
    LocalAlbum, OnlineAlbum, Artist, LocalPlaylist, Mix, OnlinePlaylist, DiscoverWeekly, GenreChip, Track,
};

struct Card {
    online::SearchTrack t;
    CardAction action = CardAction::LocalAlbum;
    TrackId coverTrack = kNone;
    int playlistIndex = -1;
    MixPreset mix = MixPreset::Favorites;
    bool owned = false;
    bool circular = false;
    bool likedStyle = false;
    bool editorialBadge = false;
    Rgb tint = kNoRgb;
};

struct TrackRow {
    online::SearchTrack t;
    TrackId localId = kNone;
    unsigned trackNo = 0;
    bool owned = false;
    bool favorite = false;
};

struct PageEntry {
    PageKind kind = PageKind::Home;
    std::string title, artist, album, query, coverUrl;
    uint64_t onlineId = 0;
    TrackId coverTrack = kNone;
    int playlistIndex = -1;
    MixPreset mix = MixPreset::Favorites;
    uint8_t flags = 0;  // 1=online, 2=discoverWeekly, 4=genre
    std::string source;
};

struct CoverEntry {
    std::string key;
    ArtImage image;
    double hue = -1;
    uint64_t used = 0;
    bool failed = false;
};

struct CoverSlot {
    std::shared_ptr<online::Cancel> cancel;
    std::atomic<bool> busy{false};
    std::string inFlightKey;
    std::thread worker;
};

enum class DlState : uint8_t { Queued = 0, Downloading, Done, Failed };
struct DownloadItem {
    uint64_t id = 0;
    online::SearchTrack track;
    std::string albumKey, playlistTitle, error;
    bool favoriteOnFinish = false;
    DlState state = DlState::Queued;
    int percent = 0;
    TrackId savedId = kNone;
};

struct HitZone {
    enum Kind : uint8_t {
        HomeFilter, SearchTab, CardOpen, CardPlay, CardDownload, ShelfLeft, ShelfRight,
        RowPlay, RowDownload, RowHeart, HeroPlay, HeroDownload, HeroShuffle, HeroArtist,
        EnableOnline, DlCancelAll, DlClearDone, DlRetry, DlPlay,
    };
    RECT rc{};
    Kind kind = CardOpen;
    int a = 0, b = 0;
};

struct NavHit {
    RECT rc{};
    uint8_t kind = 0;  // 0=NavPage, 1=Liked, 2=Mix, 3=Playlist, 4=Album, 5=Artist, 6=NewPlaylist, 7=RailFilter
    int index = 0;
};

struct SpotifyMsg {
    JobKind kind = JobKind::Cover;
    uint64_t gen = 0;
    uint64_t dlId = 0;
    size_t slot = 0;
    size_t ctxIdx = 0;
    bool ok = false;
    DlState dlState = DlState::Downloading;
    int dlPercent = 0;
    std::string key, error, trackKey;
    std::wstring file, dir;
    ArtImage img;
    double hue = -1;
    online::HomeFeed home;
    WebFetchTrackList albumList;
    online::ArtistProfile artist;
    online::PlaylistDetail playlist;
    online::SearchReply search;
    std::vector<online::SearchArtist> searchArtists;
    std::vector<online::SearchPlaylist> searchPlaylists;
    WebTrack resolved;
};

struct WorkerJob {
    JobKind kind = JobKind::Cover;
    uint64_t gen = 0;
    uint64_t id = 0;
    size_t slot = 0;
    size_t ctxIdx = 0;
    int px = 220;
    HWND target = nullptr;
    std::shared_ptr<online::Cancel> cancel;
    std::atomic<bool>* busyFlag = nullptr;
    std::string key, query, artist;
    std::wstring localPath, root, dataDir;
    online::SearchTrack track;
    std::vector<std::string> seeds;
    import::OwnedIndex owned;
};

struct SpotifyState {
    HWND nav = nullptr, view = nullptr;
    bool active = false, shuttingDown = false, trackingMouse = false;
    bool searchStyleSaved = false;
    LONG_PTR savedSearchExStyle = 0;
    HFONT fontH1 = nullptr, fontH2 = nullptr, fontCard = nullptr, fontSmall = nullptr;

    RECT topBar{}, railFrame{}, mainFrame{}, bottomBar{};
    RECT btnBack{}, btnFwd{}, btnHome{}, searchFrame{}, btnBrowse{}, btnDownloads{}, btnEq{};
    RECT btnHeart{}, btnLyrics{}, btnQueue{};
    int hoverChrome = 0;  // 1=back, 2=fwd, 3=home, 4=heart, 5=lyrics, 6=queue, 7=browse, 8=downloads, 9=eq

    std::vector<PageEntry> history;
    int histPos = -1, navScroll = 0, navContentH = 0, navHover = -1, navFilter = 0;  // 0=All, 1=Playlists, 2=Artists, 3=Albums
    std::vector<NavHit> navHits;
    std::vector<Card> navAlbums;
    std::vector<Card> navArtists;

    int scroll = 0, contentH = 0;
    POINT mouse{-1, -1};
    std::vector<HitZone> hits;

    int homeFilter = 0, searchTab = 0;
    bool homeLoading = false, homeFetched = false;
    online::HomeFeed homeFeed;
    int shelfOffset[8]{};

    std::vector<Card> jumpCards;
    std::wstring shelfTitles[8];
    std::vector<Card> shelfCards[8];
    int shelfCount = 0;

    bool pageLoading = false, pageAllOwned = false;
    std::wstring pageError, heroTitle, heroSub, heroMeta;
    std::string heroArtistName, heroCoverKey;
    TrackId heroCoverTrack = kNone;
    double heroHue = -1;
    std::vector<TrackRow> pageTracks;
    WebFetchTrackList loadedAlbumList;
    std::wstring searchQuery;

    // Parallel bounded cover cache (unloaded immediately when hidden/inactive).
    std::vector<CoverEntry> covers;
    std::vector<std::string> coverQueue;
    std::vector<std::pair<std::string, std::wstring>> coverLocalPaths;
    uint64_t coverTick = 0;
    online::Generation coverGen;
    CoverSlot coverSlots[kCoverWorkers];

    // Background workers for Home, Page/Search, Play, PreResolve, Download.
    online::Generation homeGen, pageGen, playGen, preGen;
    std::shared_ptr<online::Cancel> homeCancel, pageCancel, playCancel, preCancel, dlCancel;
    std::thread homeWorker, pageWorker, playWorker, preWorker, dlWorker;

    // Playback context for Trick #1 (background next-track pre-resolve).
    std::vector<online::SearchTrack> playContext;
    size_t playContextIdx = 0, preResolvedIdx = SIZE_MAX;
    TrackId preResolvedTrackId = kNone;
    std::atomic<unsigned> previewSeq{0};

    // Inline download queue for Trick #3 (no modal dialogs).
    std::vector<DownloadItem> downloads;
    std::vector<DownloadItem> dlPending;
    std::mutex dlMx;
    std::atomic<bool> dlBusy{false};
    uint64_t nextDlId = 1;
};

SpotifyState* s_sp = nullptr;
bool s_showCordinalUi = false;
bool s_cordinalUiLoaded = false;

SpotifyState& Sp() {
    if (!s_sp) s_sp = new SpotifyState();
    return *s_sp;
}

// ---------------------------------------------------------------------------
// Compact helpers

Rgb BlendRgb(Rgb a, Rgb b, double t) {
    auto ch = [t](int x, int y) { return std::clamp((int)std::lround(x + (y - x) * t), 0, 255); };
    return (Rgb)(ch((a >> 16) & 0xFF, (b >> 16) & 0xFF) << 16 |
                 ch((a >> 8) & 0xFF, (b >> 8) & 0xFF) << 8 |
                 ch(a & 0xFF, b & 0xFF));
}

bool SameLoose(std::string_view a, std::string_view b) {
    const std::string la = online::LooseTitle(a), lb = online::LooseTitle(b);
    return !la.empty() && la == lb;
}

std::string LowerAscii(std::string_view s) {
    std::string out(s);
    for (char& c : out) if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
    return out;
}

uint16_t TrackYear(const Track& t) {
    if (!t.date) return 0;
    std::string_view d = g_lib.View(t.date);
    if (d.size() < 4) return 0;
    uint16_t y = 0;
    for (int i = 0; i < 4; ++i) {
        if (d[i] < '0' || d[i] > '9') return 0;
        y = (uint16_t)(y * 10 + (d[i] - '0'));
    }
    return y;
}

std::string TrackAlbumArtist(const Track& t) {
    if (t.albumArtist) return std::string(g_lib.View(t.albumArtist));
    if (t.artist) return std::string(g_lib.View(t.artist));
    return {};
}

std::string MakeAlbumKey(std::string_view artist, std::string_view album) {
    return LowerAscii(artist) + "\x1f" + LowerAscii(album);
}

std::string TrackKey(const online::SearchTrack& t) { return t.source + ":" + t.id; }

std::wstring FormatSec(unsigned sec) {
    if (!sec) return L"";
    wchar_t buf[24]{};
    if (sec >= 3600) swprintf_s(buf, L"%u:%02u:%02u", sec / 3600, (sec / 60) % 60, sec % 60);
    else swprintf_s(buf, L"%u:%02u", sec / 60, sec % 60);
    return buf;
}

std::string CardCoverKey(const Card& c) {
    if (c.coverTrack != kNone) return "local:" + std::to_string(c.coverTrack);
    if (!c.t.artworkUrl.empty()) {
        std::string u = c.t.ThumbnailUrl();
        if (!u.empty()) return "url:" + u;
    }
    return {};
}

TrackId FirstMixTrack(MixPreset mix) {
    AutoPlaylist ap;
    std::string rules = MixRules(mix);
    std::vector<TrackId> items;
    if (!rules.empty() && ParseAutoPlaylist(rules, ap)) EvaluateAutoPlaylist(ap, items, 1);
    for (TrackId id : items)
        if (g_lib.Contains(id) && g_lib[id].InLibrary()) return id;
    return kNone;
}

TrackId FirstPlaylistTrack(const Playlist& pl, size_t* countOut = nullptr) {
    if (pl.kind == PlaylistKind::Auto && !pl.rules.empty()) {
        AutoPlaylist ap;
        std::vector<TrackId> items;
        if (ParseAutoPlaylist(pl.rules, ap)) EvaluateAutoPlaylist(ap, items, 1);
        if (countOut) *countOut = items.size();
        for (TrackId id : items)
            if (g_lib.Contains(id)) return id;
        return kNone;
    }
    if (countOut) *countOut = pl.items.size();
    for (TrackId id : pl.items)
        if (g_lib.Contains(id)) return id;
    return kNone;
}

TrackId FindOwnedTrack(std::string_view artist, std::string_view title) {
    if (title.empty()) return kNone;
    const std::string wt = online::LooseTitle(title), wa = online::LooseTitle(artist);
    for (TrackId id = 0; id < (TrackId)g_lib.Count(); ++id) {
        const Track& t = g_lib[id];
        if (!t.InLibrary() || (t.flags & (Track::kMissing | Track::kExcluded | Track::kOriginal)) || !t.title) continue;
        if (online::LooseTitle(g_lib.View(t.title)) != wt) continue;
        if (wa.empty() || !t.artist || online::LooseTitle(g_lib.View(t.artist)) == wa) return id;
    }
    return kNone;
}

bool HasOwnedAlbum(std::string_view artist, std::string_view album) {
    if (album.empty()) return false;
    const std::string walb = online::LooseTitle(album), wart = online::LooseTitle(artist);
    for (TrackId id = 0; id < (TrackId)g_lib.Count(); ++id) {
        const Track& t = g_lib[id];
        if (!t.InLibrary() || (t.flags & (Track::kMissing | Track::kExcluded | Track::kOriginal)) || !t.album) continue;
        if (online::LooseTitle(g_lib.View(t.album)) != walb) continue;
        if (wart.empty() || online::LooseTitle(TrackAlbumArtist(t)) == wart ||
            (t.artist && online::LooseTitle(g_lib.View(t.artist)) == wart))
            return true;
    }
    return false;
}

std::vector<TrackId> LocalAlbumTracks(std::string_view artist, std::string_view album) {
    std::vector<TrackId> out;
    if (album.empty()) return out;
    const std::string walb = online::LooseTitle(album), wart = online::LooseTitle(artist);
    for (TrackId id = 0; id < (TrackId)g_lib.Count(); ++id) {
        const Track& t = g_lib[id];
        if (!t.InLibrary() || (t.flags & (Track::kMissing | Track::kExcluded | Track::kOriginal)) || !t.album) continue;
        if (online::LooseTitle(g_lib.View(t.album)) != walb) continue;
        if (!wart.empty() && online::LooseTitle(TrackAlbumArtist(t)) != wart &&
            (!t.artist || online::LooseTitle(g_lib.View(t.artist)) != wart))
            continue;
        out.push_back(id);
    }
    for (size_t i = 1; i < out.size(); ++i) {
        for (size_t j = i; j > 0; --j) {
            const Track& a = g_lib[out[j - 1]], &b = g_lib[out[j]];
            if (a.disc < b.disc || (a.disc == b.disc && a.trackNo <= b.trackNo)) break;
            std::swap(out[j - 1], out[j]);
        }
    }
    return out;
}

void RecentLocalAlbums(std::vector<Card>& out, size_t limit) {
    out.clear();
    std::vector<uint32_t> scores;
    for (TrackId id = 0; id < (TrackId)g_lib.Count(); ++id) {
        const Track& t = g_lib[id];
        if (!t.InLibrary() || (t.flags & (Track::kMissing | Track::kExcluded | Track::kOriginal)) || !t.album) continue;
        std::string alb(g_lib.View(t.album)), art = TrackAlbumArtist(t);
        const uint32_t ts = std::max(t.lastPlayed, t.added);
        int found = -1;
        for (size_t i = 0; i < out.size(); ++i) {
            if (SameLoose(out[i].t.album, alb) && (art.empty() || SameLoose(out[i].t.artist, art))) {
                found = (int)i;
                break;
            }
        }
        if (found >= 0) {
            if (ts > scores[found]) scores[found] = ts;
            continue;
        }
        if (out.size() >= limit * 4) continue;
        Card c;
        c.action = CardAction::LocalAlbum;
        c.t.title = alb;
        c.t.album = std::move(alb);
        c.t.artist = art.empty() ? "Local album" : std::move(art);
        c.t.year = TrackYear(t);
        c.coverTrack = id;
        c.owned = true;
        out.push_back(std::move(c));
        scores.push_back(ts);
    }
    for (size_t i = 1; i < out.size(); ++i) {
        for (size_t j = i; j > 0 && scores[j - 1] < scores[j]; --j) {
            std::swap(scores[j - 1], scores[j]);
            std::swap(out[j - 1], out[j]);
        }
    }
    if (out.size() > limit) out.resize(limit);
}

void TopLocalArtists(std::vector<Card>& out, size_t limit) {
    out.clear();
    for (const radar::Artist& ra : radar::TopArtists(g_lib, limit)) {
        TrackId rep = kNone;
        for (TrackId id = 0; id < (TrackId)g_lib.Count(); ++id) {
            const Track& t = g_lib[id];
            if (!t.InLibrary() || (t.flags & (Track::kMissing | Track::kExcluded | Track::kOriginal))) continue;
            if (SameLoose(TrackAlbumArtist(t), ra.name)) { rep = id; break; }
        }
        Card c;
        c.action = CardAction::Artist;
        c.t.title = ra.name;
        c.t.artist = "Artist";
        c.coverTrack = rep;
        c.circular = true;
        c.owned = true;
        out.push_back(std::move(c));
    }
}

void InvalidateSpotify() {
    if (!s_sp) return;
    if (s_sp->view && IsWindowVisible(s_sp->view)) InvalidateRect(s_sp->view, nullptr, FALSE);
    if (s_sp->nav && IsWindowVisible(s_sp->nav)) InvalidateRect(s_sp->nav, nullptr, FALSE);
    if (g.hwnd && SpotifyMode()) InvalidateRect(g.hwnd, nullptr, FALSE);
}

void EnsureSpotifyFonts() {
    if (!s_sp) return;
    for (HFONT* f : {&s_sp->fontH1, &s_sp->fontH2, &s_sp->fontCard, &s_sp->fontSmall}) {
        if (*f) { DeleteObject(*f); *f = nullptr; }
    }
    LOGFONTW lf{};
    if (g.font && GetObjectW(g.font, sizeof(lf), &lf)) {
        lf.lfWeight = FW_BOLD;
        lf.lfHeight = -S(28);
        s_sp->fontH1 = CreateFontIndirectW(&lf);
        lf.lfHeight = -S(21);
        s_sp->fontH2 = CreateFontIndirectW(&lf);
        lf.lfWeight = FW_SEMIBOLD;
        lf.lfHeight = -S(13);
        s_sp->fontCard = CreateFontIndirectW(&lf);
        lf.lfWeight = FW_NORMAL;
        lf.lfHeight = -S(12);
        s_sp->fontSmall = CreateFontIndirectW(&lf);
    }
}

// ---------------------------------------------------------------------------
// Unified worker entry point

void WorkerEntry(WorkerJob* raw) {
    std::unique_ptr<WorkerJob> job(raw);
    auto msg = std::make_unique<SpotifyMsg>();
    msg->kind = job->kind;
    msg->gen = job->gen;
    msg->dlId = job->id;
    msg->slot = job->slot;
    msg->ctxIdx = job->ctxIdx;
    msg->key = job->key;
    msg->trackKey = TrackKey(job->track);
    online::Cancel& cancel = *job->cancel;

    if (!cancel.Stopped()) {
        switch (job->kind) {
            case JobKind::Cover: {
                HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
                if (!job->localPath.empty()) {
                    msg->ok = LoadAlbumArt(job->localPath, job->px, msg->img) && !msg->img.Empty();
                } else if (job->key.starts_with("url:https://")) {
                    const online::Reply r = online::Get(job->key.substr(4), cancel, 8000);
                    if (!cancel.Stopped() && r.status == 200 && !r.body.empty()) {
                        IStream* st = SHCreateMemStream(reinterpret_cast<const BYTE*>(r.body.data()), (UINT)r.body.size());
                        if (st) {
                            msg->ok = DecodeImage(st, job->px, msg->img, 4000000) && !msg->img.Empty();
                            st->Release();
                        }
                    }
                }
                if (msg->ok && !msg->img.Empty())
                    msg->hue = CoverHue(reinterpret_cast<const uint8_t*>(msg->img.pixels.data()), msg->img.pixels.size(), true);
                if (SUCCEEDED(hr)) CoUninitialize();
                break;
            }
            case JobKind::Home:
                msg->ok = online::FetchHomeFeed(job->seeds, job->owned, cancel, msg->home);
                break;
            case JobKind::Album:
                msg->ok = online::FetchSearchAlbum(job->track, cancel, msg->albumList, msg->error);
                break;
            case JobKind::Artist:
                msg->ok = online::FetchArtistProfile(job->artist, job->id, cancel, msg->artist, msg->error);
                break;
            case JobKind::Playlist:
                msg->ok = online::FetchOnlinePlaylist(job->id, cancel, msg->playlist, msg->error);
                break;
            case JobKind::Genre: {
                import::OwnedIndex empty;
                online::SearchReply rep = online::SearchTracks(job->query, empty, cancel, 30);
                msg->ok = rep.ok;
                msg->playlist.title = rep.modeLabel.empty() ? job->query : rep.modeLabel;
                msg->playlist.creator = "Online mix";
                for (auto& t : rep.tracks) if (!t.isAlbum) msg->playlist.tracks.push_back(std::move(t));
                if (!msg->playlist.tracks.empty()) msg->playlist.coverUrl = msg->playlist.tracks[0].ThumbnailUrl();
                msg->error = rep.error;
                break;
            }
            case JobKind::Search: {
                import::OwnedIndex empty;
                msg->search = online::SearchTracks(job->query, empty, cancel, 30);
                msg->ok = msg->search.ok;
                if (!cancel.Stopped()) {
                    const online::Reply ar = online::Get("https://api.deezer.com/search/artist?limit=8&q=" +
                                                         online::UrlEncode(job->query), cancel, 6000);
                    if (ar.status == 200) msg->searchArtists = online::ParseDeezerSearchArtists(ar.body);
                }
                if (!cancel.Stopped()) {
                    const online::Reply pr = online::Get("https://api.deezer.com/search/playlist?limit=8&q=" +
                                                         online::UrlEncode(job->query), cancel, 6000);
                    if (pr.status == 200) msg->searchPlaylists = online::ParseDeezerSearchPlaylists(pr.body);
                }
                break;
            }
            case JobKind::Play:
            case JobKind::PreResolve:
            case JobKind::Download: {
                const bool isDl = job->kind == JobKind::Download;
                if (!isDl) msg->dir = job->root;
                WebFetchRun run;
                run.libraryRoot = job->root;
                run.dataDir = job->dataDir;
                run.cancel = &cancel.Flag();
                WebFetchTrackList list;
                list.title = isDl ? "Download" : "Stream";
                list.tracks.push_back(job->track.ToWebTrack());
                list.playlist = false;
                run.importLists.push_back(std::move(list));
                if (isDl) {
                    const uint64_t dlId = job->id;
                    const HWND tgt = job->target;
                    run.updated = [dlId, tgt](size_t, const WebFetchItem& item) {
                        auto p = std::make_unique<SpotifyMsg>();
                        p->kind = JobKind::Download;
                        p->dlId = dlId;
                        p->dlState = DlState::Downloading;
                        p->dlPercent = item.percent >= 0 ? std::clamp(item.percent, 0, 99)
                                                         : (item.state == WebState::Saving ? 92 : 35);
                        if (PostMessageW(tgt, WM_APP_SPOTIFY, 0, (LPARAM)p.get())) p.release();
                    };
                }
                std::vector<WebFetchItem> items;
                std::string err;
                if (RunWebFetch(run, items, err) && !items.empty() &&
                    (items[0].state == WebState::Done || items[0].state == WebState::Exists) && !items[0].file.empty()) {
                    msg->ok = true;
                    msg->dlState = DlState::Done;
                    msg->dlPercent = 100;
                    msg->file = items[0].file;
                    msg->resolved = std::move(items[0].track);
                } else {
                    msg->dlState = DlState::Failed;
                    msg->error = !items.empty() && !items[0].why.empty() ? items[0].why : (err.empty() ? "failed" : err);
                    if (!isDl && !msg->dir.empty()) { DiscoverRemoveTree(msg->dir); msg->dir.clear(); }
                }
                break;
            }
        }
    } else if ((job->kind == JobKind::Play || job->kind == JobKind::PreResolve) && !job->root.empty()) {
        DiscoverRemoveTree(job->root);
    }

    if (job->busyFlag) *job->busyFlag = false;
    if (!PostMessageW(job->target, WM_APP_SPOTIFY, 0, (LPARAM)msg.get())) {
        if (!msg->dir.empty()) DiscoverRemoveTree(msg->dir);
        return;
    }
    msg.release();
}

void LaunchWorker(std::thread& slot, std::shared_ptr<online::Cancel>& cancelSlot, WorkerJob* job) {
    if (cancelSlot) cancelSlot->Stop();
    if (slot.joinable()) slot.join();
    cancelSlot = std::make_shared<online::Cancel>();
    job->cancel = cancelSlot;
    job->target = g.hwnd;
    slot = std::thread(WorkerEntry, job);
}

// ---------------------------------------------------------------------------
// Parallel bounded cover cache (4 concurrent workers, 128 cached covers)

void CancelCoverWorkers() {
    if (!s_sp) return;
    s_sp->coverGen.Next();
    for (CoverSlot& sl : s_sp->coverSlots) {
        if (sl.cancel) { sl.cancel->Stop(); sl.cancel.reset(); }
        sl.inFlightKey.clear();
    }
    s_sp->coverQueue.clear();
}

void KickCoverWorkers() {
    if (!s_sp || s_sp->shuttingDown || !s_sp->active || s_sp->coverQueue.empty()) return;
    if (!s_sp->coverGen.Current()) s_sp->coverGen.Next();
    for (size_t si = 0; si < kCoverWorkers && !s_sp->coverQueue.empty(); ++si) {
        CoverSlot& sl = s_sp->coverSlots[si];
        if (sl.busy.load()) continue;
        if (sl.worker.joinable()) sl.worker.join();

        std::string key;
        std::wstring localPath;
        while (!s_sp->coverQueue.empty()) {
            std::string cand = std::move(s_sp->coverQueue.front());
            s_sp->coverQueue.erase(s_sp->coverQueue.begin());
            bool dup = false;
            for (const CoverEntry& e : s_sp->covers) if (e.key == cand) { dup = true; break; }
            for (const CoverSlot& o : s_sp->coverSlots) if (o.busy.load() && o.inFlightKey == cand) { dup = true; break; }
            if (dup) continue;
            if (cand.starts_with("local:")) {
                localPath.clear();
                for (const auto& kv : s_sp->coverLocalPaths)
                    if (kv.first == cand) { localPath = kv.second; break; }
                if (localPath.empty()) continue;
            }
            key = std::move(cand);
            break;
        }
        if (key.empty()) break;

        auto* job = new WorkerJob();
        job->kind = JobKind::Cover;
        job->gen = s_sp->coverGen.Current();
        job->slot = si;
        job->key = key;
        job->localPath = std::move(localPath);
        job->px = std::clamp(S(200), 144, 256);
        job->busyFlag = &sl.busy;
        sl.inFlightKey = key;
        sl.busy = true;
        sl.cancel = std::make_shared<online::Cancel>();
        job->cancel = sl.cancel;
        job->target = g.hwnd;
        sl.worker = std::thread(WorkerEntry, job);
    }
}

const ArtImage* LookupCover(const std::string& key, TrackId localTrack = kNone, double* hueOut = nullptr) {
    if (!s_sp || !s_sp->active || key.empty()) return nullptr;
    ++s_sp->coverTick;
    for (CoverEntry& c : s_sp->covers) {
        if (c.key == key) {
            c.used = s_sp->coverTick;
            if (hueOut) *hueOut = c.hue;
            return (!c.failed && !c.image.Empty()) ? &c.image : nullptr;
        }
    }
    if (key.starts_with("local:") && localTrack != kNone && g_lib.Contains(localTrack)) {
        bool has = false;
        for (auto& kv : s_sp->coverLocalPaths) if (kv.first == key) { has = true; break; }
        if (!has) s_sp->coverLocalPaths.push_back({key, g_lib.Path(localTrack)});
    }
    for (const CoverSlot& sl : s_sp->coverSlots)
        if (sl.busy.load() && sl.inFlightKey == key) return nullptr;
    for (const std::string& q : s_sp->coverQueue) if (q == key) return nullptr;
    if (s_sp->coverQueue.size() < 96) {
        s_sp->coverQueue.push_back(key);
        KickCoverWorkers();
    }
    return nullptr;
}

// ---------------------------------------------------------------------------
// Inline download queue (Trick #3)

bool FindDownloadState(const std::string& key, DlState& stOut, int& pctOut) {
    if (!s_sp || key.empty()) return false;
    for (int i = (int)s_sp->downloads.size() - 1; i >= 0; --i) {
        const DownloadItem& d = s_sp->downloads[i];
        if (TrackKey(d.track) == key || (!d.albumKey.empty() && d.albumKey == key)) {
            stOut = d.state;
            pctOut = d.percent;
            return true;
        }
    }
    return false;
}

int ActiveDownloadCount() {
    if (!s_sp) return 0;
    int n = 0;
    for (const DownloadItem& d : s_sp->downloads)
        if (d.state == DlState::Queued || d.state == DlState::Downloading) ++n;
    return n;
}

void KickDownloadWorker() {
    if (!s_sp || s_sp->shuttingDown || s_sp->dlBusy.load()) return;
    DownloadItem next;
    {
        std::lock_guard lock(s_sp->dlMx);
        if (s_sp->dlPending.empty()) return;
        next = std::move(s_sp->dlPending.front());
        s_sp->dlPending.erase(s_sp->dlPending.begin());
    }
    const std::wstring root = SaveFolder();
    if (root.empty()) {
        ShowMessage(L"Add a library folder outside Steam first, so downloads have somewhere to stay.");
        {
            std::lock_guard lock(s_sp->dlMx);
            s_sp->dlPending.clear();
        }
        for (auto& d : s_sp->downloads)
            if (d.state == DlState::Queued || d.state == DlState::Downloading) {
                d.state = DlState::Failed;
                d.error = "no library folder";
            }
        InvalidateSpotify();
        return;
    }
    auto* job = new WorkerJob();
    job->kind = JobKind::Download;
    job->id = next.id;
    job->track = next.track;
    job->root = root;
    job->dataDir = g.dataDir;
    job->busyFlag = &s_sp->dlBusy;
    s_sp->dlBusy = true;
    LaunchWorker(s_sp->dlWorker, s_sp->dlCancel, job);
}

// ---------------------------------------------------------------------------
// Background next-track pre-resolve & playback (Trick #1)

void ResetResolveContext() {
    if (!s_sp) return;
    if (s_sp->preCancel) s_sp->preCancel->Stop();
    s_sp->preGen.Next();
    s_sp->playContext.clear();
    s_sp->playContextIdx = 0;
    s_sp->preResolvedTrackId = kNone;
    s_sp->preResolvedIdx = SIZE_MAX;
}

void StartResolveWorker(const online::SearchTrack& track, bool isPre, size_t ctxIdx) {
    if (!s_sp || s_sp->shuttingDown) return;
    TrackId ready = FindOwnedTrack(track.artist, track.title);
    if (ready == kNone) DiscoverFindPreview(track.source, track.id, ready);
    if (ready != kNone) {
        if (!isPre) {
            if (RadioPlaying()) RadioCancelPlayback();
            const bool playing = g.playing != kNone || RadioPlaying();
            QueueTracks({ready}, true);
            if (playing) Next();
            if (ctxIdx + 1 < s_sp->playContext.size())
                StartResolveWorker(s_sp->playContext[ctxIdx + 1], true, ctxIdx + 1);
        } else {
            s_sp->preResolvedTrackId = ready;
            s_sp->preResolvedIdx = ctxIdx;
            if (g.queue.empty() || g.queue.front() != ready) QueueTracks({ready}, true);
            RefreshNext();
        }
        return;
    }

    auto* job = new WorkerJob();
    job->kind = isPre ? JobKind::PreResolve : JobKind::Play;
    job->gen = isPre ? s_sp->preGen.Next() : s_sp->playGen.Next();
    job->ctxIdx = ctxIdx;
    job->track = track;
    wchar_t tag[48]{};
    swprintf_s(tag, L"\\preview\\sp-%llu-%u", GetTickCount64(), ++s_sp->previewSeq);
    job->root = g.dataDir + tag;
    job->dataDir = g.dataDir + L"\\preview";
    if (!isPre) ShowMessage(L"Loading " + FromUtf8(track.title) + L"...");
    LaunchWorker(isPre ? s_sp->preWorker : s_sp->playWorker, isPre ? s_sp->preCancel : s_sp->playCancel, job);
}

void PlayFromPageTracks(size_t startIdx, bool shuffle = false) {
    if (!s_sp || startIdx >= s_sp->pageTracks.size()) return;
    bool allLocal = true;
    std::vector<TrackId> localIds;
    for (const TrackRow& r : s_sp->pageTracks) {
        if (r.localId == kNone || !g_lib.Contains(r.localId)) { allLocal = false; break; }
        localIds.push_back(r.localId);
    }
    uint32_t seed = (uint32_t)GetTickCount64();
    ResetResolveContext();
    if (allLocal && !localIds.empty()) {
        if (shuffle && localIds.size() > 1) {
            for (size_t i = localIds.size() - 1; i > 0; --i) {
                seed = seed * 1664525u + 1013904223u;
                std::swap(localIds[i], localIds[seed % (i + 1)]);
            }
            startIdx = 0;
        }
        PlayList(localIds, (int)startIdx);
        InvalidateSpotify();
        return;
    }
    for (const TrackRow& r : s_sp->pageTracks) s_sp->playContext.push_back(r.t);
    if (s_sp->playContext.empty()) return;
    if (shuffle && s_sp->playContext.size() > 1) {
        for (size_t i = s_sp->playContext.size() - 1; i > 0; --i) {
            seed = seed * 1664525u + 1013904223u;
            std::swap(s_sp->playContext[i], s_sp->playContext[seed % (i + 1)]);
        }
        startIdx = 0;
    }
    if (startIdx >= s_sp->playContext.size()) startIdx = 0;
    s_sp->playContextIdx = startIdx;
    s_sp->preResolvedTrackId = kNone;
    s_sp->preResolvedIdx = SIZE_MAX;
    StartResolveWorker(s_sp->playContext[startIdx], false, startIdx);
}

// ---------------------------------------------------------------------------
// Home & Page state builders

const PageEntry* CurrentPage() {
    if (!s_sp || s_sp->histPos < 0 || s_sp->histPos >= (int)s_sp->history.size()) return nullptr;
    return &s_sp->history[s_sp->histPos];
}

bool IsNativeCanvasPage(PageKind k) {
    return k == PageKind::LibTracks || k == PageKind::LibAlbums || k == PageKind::LibArtists ||
           k == PageKind::Radio || k == PageKind::Shelf;
}

void RefreshPageOwnership() {
    if (!s_sp) return;
    bool allOwned = !s_sp->pageTracks.empty();
    for (TrackRow& r : s_sp->pageTracks) {
        if (r.localId == kNone || !g_lib.Contains(r.localId))
            r.localId = FindOwnedTrack(r.t.artist, r.t.title);
        r.owned = r.localId != kNone && g_lib.Contains(r.localId) && g_lib[r.localId].InLibrary();
        r.favorite = r.localId != kNone && g_lib.Contains(r.localId) && g_lib.Favorite(r.localId);
        if (!r.owned) allOwned = false;
    }
    s_sp->pageAllOwned = allOwned;
}

void PushTrackCard(std::vector<Card>& dst, const online::SearchTrack& t, CardAction act, bool owned = false,
                   bool circ = false, Rgb tint = kNoRgb, bool editorial = false) {
    Card c;
    c.t = t;
    c.action = act;
    c.owned = owned;
    c.circular = circ;
    c.tint = tint;
    c.editorialBadge = editorial;
    dst.push_back(std::move(c));
}

void RebuildHomeShelves() {
    SpotifyState& s = Sp();
    if (!online::Config().searchMusic) {
        // Turning online discovery off must not leave previously fetched shelves visible.
        s.homeFeed = online::HomeFeed{};
        s.homeFetched = false;
    }
    RecentLocalAlbums(s.navAlbums, 12);
    TopLocalArtists(s.navArtists, 6);

    // 2x4 "Jump back in" (up to 8 compact cards: Liked Songs, On Repeat, user playlists, recent local albums)
    s.jumpCards.clear();
    {
        Card c; c.action = CardAction::Mix; c.mix = MixPreset::Favorites; c.t.title = "Liked Songs";
        c.owned = true; c.likedStyle = true; s.jumpCards.push_back(std::move(c));
    }
    {
        Card c; c.action = CardAction::Mix; c.mix = MixPreset::OnRepeat; c.t.title = "On Repeat";
        c.coverTrack = FirstMixTrack(MixPreset::OnRepeat);
        c.owned = true; c.tint = 0x1E6E46; s.jumpCards.push_back(std::move(c));
    }
    for (int i = 1; i < (int)g.playlists.size() && s.jumpCards.size() < 4; ++i) {
        const Playlist& pl = g.playlists[i];
        if (pl.kind == PlaylistKind::NowPlaying || pl.name == L"Favorites") continue;
        Card c; c.action = CardAction::LocalPlaylist; c.playlistIndex = i;
        c.t.title = ToUtf8(pl.name); c.owned = true;
        c.coverTrack = FirstPlaylistTrack(pl);
        s.jumpCards.push_back(std::move(c));
    }
    for (size_t i = 0; i < s.navAlbums.size() && s.jumpCards.size() < 8; ++i) s.jumpCards.push_back(s.navAlbums[i]);

    for (int i = 0; i < 8; ++i) { s.shelfTitles[i].clear(); s.shelfCards[i].clear(); }
    s.shelfCount = 0;
    const int f = s.homeFilter;  // 0=All, 1=NewReleases, 2=Charts, 3=Discover, 4=Genres
    auto addShelf = [&](const std::wstring& title) -> std::vector<Card>* {
        if (s.shelfCount >= 8) return nullptr;
        s.shelfTitles[s.shelfCount] = title;
        return &s.shelfCards[s.shelfCount++];
    };

    // 1. Made for you (Discover Weekly + Local Mixes with real covers & Spotify-style mix badges)
    if (f == 0 || f == 3) {
        if (auto* cards = addShelf(L"Made for you")) {
            if (!s.homeFeed.discoverWeekly.empty()) {
                online::SearchTrack dw;
                dw.title = "Discover Weekly";
                dw.artist = "Your shortcut to hidden gems and new artists";
                dw.artworkUrl = s.homeFeed.discoverWeekly[0].artworkUrl;
                dw.source = s.homeFeed.discoverWeekly[0].source;
                PushTrackCard(*cards, dw, CardAction::DiscoverWeekly, false, false, 0xE83E8C, true);
            }
            static const struct { MixPreset m; const char* sub; Rgb tint; } kMixes[] = {
                {MixPreset::OnRepeat, "Songs you play most lately", 0x1DB954},
                {MixPreset::Forgotten, "Favorites you haven't heard in a while", 0x9B59B6},
                {MixPreset::RecentlyAdded, "Fresh additions to your library", 0x2E86DE},
                {MixPreset::Favorites, "All your hearted tracks in one place", 0x5B3CE6},
            };
            for (const auto& md : kMixes) {
                Card c; c.action = CardAction::Mix; c.mix = md.m;
                c.t.title = ToUtf8(MixName(md.m)); c.t.artist = md.sub;
                c.owned = true; c.tint = md.tint;
                if (md.m == MixPreset::Favorites) {
                    c.likedStyle = true;
                } else {
                    c.coverTrack = FirstMixTrack(md.m);
                    c.editorialBadge = true;
                }
                cards->push_back(std::move(c));
            }
        }
    }
    // 2. New releases for you
    if ((f == 0 || f == 1) && !s.homeFeed.newReleases.empty()) {
        if (auto* cards = addShelf(L"New releases for you")) {
            for (const auto& a : s.homeFeed.newReleases)
                PushTrackCard(*cards, a, CardAction::OnlineAlbum, HasOwnedAlbum(a.artist, a.title));
        }
    }
    // 3. Because you listen to [Artist]
    if (f == 0 || f == 3) {
        for (const auto& bs : s.homeFeed.becauseShelves) {
            if (bs.artists.empty()) continue;
            if (auto* cards = addShelf(FromUtf8(bs.title))) {
                for (const auto& art : bs.artists) {
                    online::SearchTrack st;
                    st.source = "deezer"; st.title = art.name; st.artist = "Artist";
                    st.albumId = art.id; st.artworkUrl = art.pictureUrl;
                    PushTrackCard(*cards, st, CardAction::Artist, false, true);
                }
            }
        }
    }
    // 4. Trending / Charts
    if (f == 0 || f == 2) {
        if (!s.homeFeed.chartAlbums.empty()) {
            if (auto* cards = addShelf(L"Trending albums"))
                for (const auto& a : s.homeFeed.chartAlbums)
                    PushTrackCard(*cards, a, CardAction::OnlineAlbum, HasOwnedAlbum(a.artist, a.title));
        }
        if (!s.homeFeed.chartTracks.empty()) {
            if (auto* cards = addShelf(L"Top chart songs"))
                for (const auto& t : s.homeFeed.chartTracks)
                    PushTrackCard(*cards, t, CardAction::Track, FindOwnedTrack(t.artist, t.title) != kNone);
        }
        if (!s.homeFeed.chartPlaylists.empty()) {
            if (auto* cards = addShelf(L"Curated playlists")) {
                for (const auto& p : s.homeFeed.chartPlaylists) {
                    online::SearchTrack st;
                    st.source = "deezer"; st.title = p.title; st.artist = p.creator.empty() ? "Playlist" : p.creator;
                    st.albumId = p.id; st.artworkUrl = p.coverUrl;
                    PushTrackCard(*cards, st, CardAction::OnlinePlaylist);
                }
            }
        }
    }
    // 5. Genres & moods
    if (f == 0 || f == 4) {
        if (auto* cards = addShelf(L"Genres & moods")) {
            static constexpr Rgb kTints[] = {0x8D67AB, 0x1E3264, 0xE8115B, 0x148A08, 0xBC5900, 0x0D73EC, 0x503750, 0x477D95};
            for (size_t i = 0; i < std::size(ui::kOnlineBrowseChips); ++i) {
                online::SearchTrack st;
                st.title = ui::kOnlineBrowseChips[i].label; st.artist = "Browse mix"; st.id = ui::kOnlineBrowseChips[i].query;
                PushTrackCard(*cards, st, CardAction::GenreChip, false, false, kTints[i % std::size(kTints)]);
            }
        }
    }
    if (f == 0 && !s.navAlbums.empty()) {
        if (auto* cards = addShelf(L"From your library")) *cards = s.navAlbums;
    }
}

void StartHomeFetch() {
    if (!s_sp || s_sp->shuttingDown || !online::Config().searchMusic || s_sp->homeLoading) return;
    s_sp->homeLoading = true;
    auto* job = new WorkerJob();
    job->kind = JobKind::Home;
    job->gen = s_sp->homeGen.Next();
    for (const radar::Artist& a : radar::TopArtists(g_lib, 4)) job->seeds.push_back(a.name);
    for (TrackId id = 0; id < (TrackId)g_lib.Count(); ++id) {
        const Track& t = g_lib[id];
        if (!t.InLibrary() || (t.flags & (Track::kMissing | Track::kExcluded | Track::kOriginal))) continue;
        if (t.artist && t.title) job->owned.Add(g_lib.View(t.artist), g_lib.View(t.title), g_lib.Path(id));
    }
    LaunchWorker(s_sp->homeWorker, s_sp->homeCancel, job);
}

void LoadPage(const PageEntry& entry);

void NavigateTo(PageEntry entry) {
    SpotifyState& s = Sp();
    if (s.histPos >= 0 && s.histPos + 1 < (int)s.history.size())
        s.history.erase(s.history.begin() + s.histPos + 1, s.history.end());
    s.history.push_back(std::move(entry));
    if (s.history.size() > kMaxHistory) s.history.erase(s.history.begin());
    s.histPos = (int)s.history.size() - 1;
    LoadPage(s.history[s.histPos]);
}

void NavigateBack() { if (s_sp && s_sp->histPos > 0) LoadPage(s_sp->history[--s_sp->histPos]); }
void NavigateForward() { if (s_sp && s_sp->histPos + 1 < (int)s_sp->history.size()) LoadPage(s_sp->history[++s_sp->histPos]); }

void FillLocalTrackRow(TrackRow& r, TrackId id, unsigned num) {
    const Track& t = g_lib[id];
    r.localId = id;
    r.t.source = "local";
    r.t.id = std::to_string(id);
    r.t.title = std::string(g_lib.View(t.title));
    r.t.artist = std::string(g_lib.View(t.artist));
    r.t.album = std::string(g_lib.View(t.album));
    r.t.durationSec = (t.durationMs + 500) / 1000;
    r.trackNo = num ? num : t.trackNo;
    r.owned = t.InLibrary();
    r.favorite = g_lib.Favorite(id);
}

void LoadPage(const PageEntry& e) {
    SpotifyState& s = Sp();
    if (g.hwnd) KillTimer(g.hwnd, kSpotifySearchTimer);
    if (s.pageCancel) s.pageCancel->Stop();
    s.pageGen.Next();
    s.scroll = 0;
    s.pageLoading = false;
    s.pageError.clear();
    s.pageAllOwned = false;
    s.pageTracks.clear();
    for (int i = 0; i < 8; ++i) { s.shelfTitles[i].clear(); s.shelfCards[i].clear(); s.shelfOffset[i] = 0; }
    s.shelfCount = 0;
    s.loadedAlbumList = {};
    s.heroTitle = FromUtf8(e.title);
    s.heroSub.clear();
    s.heroMeta.clear();
    s.heroArtistName = e.artist;
    s.heroCoverKey = e.coverTrack != kNone ? "local:" + std::to_string(e.coverTrack)
                                           : (e.coverUrl.empty() ? "" : "url:" + e.coverUrl);
    s.heroCoverTrack = e.coverTrack;
    s.heroHue = -1;

    if (e.kind == PageKind::Radio) { if (!RadioActive()) ActivateRadio(); }
    else if (RadioActive()) LeaveRadio();
    if (e.kind == PageKind::Shelf) { if (!ShelfActive()) ActivateShelf(); }
    else if (ShelfActive()) LeaveShelf();
    if (e.kind == PageKind::LibTracks) { if (!LibraryActive()) ActivatePlaylist(0); SetLibraryMode(LibraryMode::Tracks); }
    else if (e.kind == PageKind::LibAlbums) { if (!LibraryActive()) ActivatePlaylist(0); SetLibraryMode(LibraryMode::Albums); }
    else if (e.kind == PageKind::LibArtists) { if (!LibraryActive()) ActivatePlaylist(0); SetLibraryMode(LibraryMode::Artists); }

    if (IsNativeCanvasPage(e.kind)) {
        SpotifyUnloadVisuals();
        Layout();
        InvalidateSpotify();
        return;
    }

    if (e.kind == PageKind::Home) {
        RebuildHomeShelves();
        if (online::Config().searchMusic && !s.homeFetched && !s.homeLoading) StartHomeFetch();
    } else if (e.kind == PageKind::Album) {
        s.heroTitle = FromUtf8(e.album.empty() ? e.title : e.album);
        s.heroSub = FromUtf8(e.artist);
        std::vector<TrackId> local = LocalAlbumTracks(e.artist, e.album);
        if (!local.empty() && !(e.flags & 1)) {
            unsigned totalSec = 0;
            uint16_t yr = 0;
            for (TrackId id : local) {
                TrackRow r;
                FillLocalTrackRow(r, id, 0);
                totalSec += r.t.durationSec;
                if (!yr) yr = TrackYear(g_lib[id]);
                s.pageTracks.push_back(std::move(r));
            }
            s.heroCoverTrack = local[0];
            s.heroCoverKey = "local:" + std::to_string(local[0]);
            s.heroMeta = (yr ? std::to_wstring(yr) + L" \x2022 " : L"") +
                         std::to_wstring(local.size()) + L" songs \x2022 " + FormatSec(totalSec);
            s.pageAllOwned = true;
        } else if (online::Config().searchMusic) {
            s.pageLoading = true;
            auto* job = new WorkerJob();
            job->kind = JobKind::Album;
            job->gen = s.pageGen.Current();
            job->track.source = e.source.empty() ? "deezer" : e.source;
            job->track.artist = e.artist;
            job->track.album = e.album;
            job->track.albumId = e.onlineId;
            job->track.artworkUrl = e.coverUrl;
            LaunchWorker(s.pageWorker, s.pageCancel, job);
        } else {
            s.pageError = L"Turn on online search in Preferences > Online to browse online albums.";
        }
    } else if (e.kind == PageKind::Artist) {
        s.heroTitle = FromUtf8(e.artist);
        s.heroSub = L"Artist";
        std::vector<TrackId> localTracks;
        s.shelfTitles[0] = L"Discography";
        s.shelfCount = 2;
        s.shelfTitles[1] = L"Fans also like";
        for (TrackId id = 0; id < (TrackId)g_lib.Count(); ++id) {
            const Track& t = g_lib[id];
            if (!t.InLibrary() || (t.flags & (Track::kMissing | Track::kExcluded | Track::kOriginal))) continue;
            if (!SameLoose(TrackAlbumArtist(t), e.artist) && (!t.artist || !SameLoose(g_lib.View(t.artist), e.artist))) continue;
            localTracks.push_back(id);
            if (t.album) {
                std::string alb(g_lib.View(t.album));
                bool dup = false;
                for (const Card& ex : s.shelfCards[0]) if (SameLoose(ex.t.album, alb)) { dup = true; break; }
                if (!dup) {
                    Card c; c.action = CardAction::LocalAlbum; c.t.title = alb; c.t.album = std::move(alb);
                    c.t.artist = e.artist; c.t.year = TrackYear(t); c.coverTrack = id; c.owned = true;
                    s.shelfCards[0].push_back(std::move(c));
                }
            }
        }
        for (size_t i = 1; i < localTracks.size(); ++i)
            for (size_t j = i; j > 0 && g_lib[localTracks[j - 1]].playCount < g_lib[localTracks[j]].playCount; --j)
                std::swap(localTracks[j - 1], localTracks[j]);
        for (size_t i = 0; i < localTracks.size() && i < 10; ++i) {
            TrackRow r;
            FillLocalTrackRow(r, localTracks[i], (unsigned)(i + 1));
            s.pageTracks.push_back(std::move(r));
        }
        if (!localTracks.empty() && s.heroCoverKey.empty()) {
            s.heroCoverTrack = localTracks[0];
            s.heroCoverKey = "local:" + std::to_string(localTracks[0]);
        }
        s.heroMeta = std::to_wstring(localTracks.size()) + L" songs in your library";
        if (online::Config().searchMusic) {
            s.pageLoading = true;
            auto* job = new WorkerJob();
            job->kind = JobKind::Artist;
            job->gen = s.pageGen.Current();
            job->artist = e.artist;
            job->id = e.onlineId;
            LaunchWorker(s.pageWorker, s.pageCancel, job);
        }
    } else if (e.kind == PageKind::Playlist) {
        if (e.flags & 2) {
            s.heroTitle = L"Discover Weekly";
            s.heroSub = L"Made for you from artists you like";
            for (size_t i = 0; i < s.homeFeed.discoverWeekly.size(); ++i) {
                TrackRow r; r.t = s.homeFeed.discoverWeekly[i]; r.trackNo = (unsigned)(i + 1);
                s.pageTracks.push_back(std::move(r));
            }
            if (!s.pageTracks.empty() && !s.pageTracks[0].t.ThumbnailUrl().empty())
                s.heroCoverKey = "url:" + s.pageTracks[0].t.ThumbnailUrl();
            RefreshPageOwnership();
            s.heroMeta = std::to_wstring(s.pageTracks.size()) + L" songs";
        } else if (e.flags & 4) {
            s.heroSub = L"Genre & mood mix";
            if (online::Config().searchMusic) {
                s.pageLoading = true;
                auto* job = new WorkerJob();
                job->kind = JobKind::Genre;
                job->gen = s.pageGen.Current();
                job->query = e.query;
                LaunchWorker(s.pageWorker, s.pageCancel, job);
            } else {
                s.pageError = L"Turn on online search to stream genre mixes.";
            }
        } else if ((e.flags & 1) && e.onlineId) {
            s.heroSub = L"Curated playlist";
            if (online::Config().searchMusic) {
                s.pageLoading = true;
                auto* job = new WorkerJob();
                job->kind = JobKind::Playlist;
                job->gen = s.pageGen.Current();
                job->id = e.onlineId;
                LaunchWorker(s.pageWorker, s.pageCancel, job);
            } else {
                s.pageError = L"Turn on online search in Preferences > Online to browse online playlists.";
            }
        } else {
            std::vector<TrackId> items;
            if (e.playlistIndex >= 0 && e.playlistIndex < (int)g.playlists.size()) {
                const Playlist& pl = g.playlists[e.playlistIndex];
                s.heroTitle = pl.name;
                s.heroSub = pl.kind == PlaylistKind::Auto ? L"Auto-playlist" : L"Playlist";
                items = pl.items;
                if (pl.kind == PlaylistKind::Auto && !pl.rules.empty()) {
                    AutoPlaylist ap;
                    if (ParseAutoPlaylist(pl.rules, ap)) EvaluateAutoPlaylist(ap, items, 1);
                }
            } else {
                s.heroTitle = e.title.empty() ? MixName(e.mix) : FromUtf8(e.title);
                s.heroSub = L"Made for you";
                AutoPlaylist ap;
                std::string rules = MixRules(e.mix);
                if (!rules.empty() && ParseAutoPlaylist(rules, ap)) EvaluateAutoPlaylist(ap, items, 1);
            }
            unsigned totalSec = 0;
            for (size_t i = 0; i < items.size(); ++i) {
                if (!g_lib.Contains(items[i])) continue;
                TrackRow r;
                FillLocalTrackRow(r, items[i], (unsigned)(i + 1));
                totalSec += r.t.durationSec;
                s.pageTracks.push_back(std::move(r));
            }
            if (!s.pageTracks.empty()) {
                s.heroCoverTrack = s.pageTracks[0].localId;
                s.heroCoverKey = "local:" + std::to_string(s.heroCoverTrack);
            }
            s.heroMeta = std::to_wstring(s.pageTracks.size()) + L" songs \x2022 " + FormatSec(totalSec);
            s.pageAllOwned = true;
        }
    } else if (e.kind == PageKind::Search) {
        s.searchQuery = FromUtf8(e.query);
        s.shelfTitles[0] = L"Albums";
        s.shelfTitles[1] = L"Artists";
        s.shelfTitles[2] = L"Playlists";
        s.shelfCount = 3;
        const std::string qLow = LowerAscii(e.query);
        if (qLow.size() < 2) {
            s.shelfTitles[0] = L"Browse all";
            s.shelfCount = 1;
            static constexpr Rgb kTints[] = {0x8D67AB, 0x1E3264, 0xE8115B, 0x148A08, 0xBC5900, 0x0D73EC, 0x503750, 0x477D95};
            for (size_t i = 0; i < std::size(ui::kOnlineBrowseChips); ++i) {
                online::SearchTrack st;
                st.title = ui::kOnlineBrowseChips[i].label; st.artist = "Browse mix"; st.id = ui::kOnlineBrowseChips[i].query;
                PushTrackCard(s.shelfCards[0], st, CardAction::GenreChip, false, false, kTints[i % std::size(kTints)]);
            }
        } else {
            for (TrackId id = 0; id < (TrackId)g_lib.Count(); ++id) {
                const Track& t = g_lib[id];
                if (!t.InLibrary() || (t.flags & (Track::kMissing | Track::kExcluded | Track::kOriginal))) continue;
                std::string ti(g_lib.View(t.title)), ar(g_lib.View(t.artist)), al(g_lib.View(t.album));
                if (LowerAscii(ti).find(qLow) == std::string::npos && LowerAscii(ar).find(qLow) == std::string::npos &&
                    LowerAscii(al).find(qLow) == std::string::npos) continue;
                if (s.pageTracks.size() < 20) {
                    TrackRow r; FillLocalTrackRow(r, id, (unsigned)(s.pageTracks.size() + 1));
                    s.pageTracks.push_back(std::move(r));
                }
                if (!al.empty() && s.shelfCards[0].size() < 10) {
                    bool dup = false;
                    for (const Card& ex : s.shelfCards[0]) if (SameLoose(ex.t.album, al)) { dup = true; break; }
                    if (!dup) {
                        Card c; c.action = CardAction::LocalAlbum; c.t.title = al; c.t.album = std::move(al);
                        c.t.artist = ar; c.coverTrack = id; c.owned = true;
                        s.shelfCards[0].push_back(std::move(c));
                    }
                }
            }
            if (online::Config().searchMusic) {
                s.pageLoading = true;
                auto* job = new WorkerJob();
                job->kind = JobKind::Search;
                job->gen = s.pageGen.Current();
                job->query = e.query;
                LaunchWorker(s.pageWorker, s.pageCancel, job);
            }
        }
    }

    Layout();
    InvalidateSpotify();
}

void OpenCard(const Card& c) {
    PageEntry p;
    p.title = c.t.title;
    p.coverTrack = c.coverTrack;
    p.coverUrl = c.t.ThumbnailUrl();
    switch (c.action) {
        case CardAction::LocalAlbum:
            p.kind = PageKind::Album; p.artist = c.t.artist; p.album = c.t.album;
            NavigateTo(std::move(p));
            break;
        case CardAction::OnlineAlbum:
            p.kind = PageKind::Album; p.artist = c.t.artist;
            p.album = c.t.album.empty() ? c.t.title : c.t.album;
            p.onlineId = c.t.albumId; p.source = c.t.source;
            if (!HasOwnedAlbum(p.artist, p.album)) p.flags = 1;
            NavigateTo(std::move(p));
            break;
        case CardAction::Artist:
            p.kind = PageKind::Artist; p.artist = c.t.title; p.onlineId = c.t.albumId;
            NavigateTo(std::move(p));
            break;
        case CardAction::LocalPlaylist:
            p.kind = PageKind::Playlist; p.playlistIndex = c.playlistIndex;
            NavigateTo(std::move(p));
            break;
        case CardAction::Mix:
            p.kind = PageKind::Playlist; p.mix = c.mix;
            NavigateTo(std::move(p));
            break;
        case CardAction::DiscoverWeekly:
            p.kind = PageKind::Playlist; p.flags = 2;
            NavigateTo(std::move(p));
            break;
        case CardAction::OnlinePlaylist:
            p.kind = PageKind::Playlist; p.onlineId = c.t.albumId; p.flags = 1;
            NavigateTo(std::move(p));
            break;
        case CardAction::GenreChip:
            p.kind = PageKind::Playlist; p.query = c.t.id; p.flags = 4;
            NavigateTo(std::move(p));
            break;
        case CardAction::Track:
            if (s_sp) {
                ResetResolveContext();
                s_sp->playContext = {c.t};
                s_sp->playContextIdx = 0;
                StartResolveWorker(c.t, false, 0);
            }
            break;
    }
}

void PlayCardDirectly(const Card& c) {
    if (c.action == CardAction::LocalAlbum) {
        auto ids = LocalAlbumTracks(c.t.artist, c.t.album);
        if (!ids.empty()) PlayList(ids, 0);
        return;
    }
    if (c.action == CardAction::Mix) {
        AutoPlaylist ap; std::vector<TrackId> ids;
        std::string rules = MixRules(c.mix);
        if (!rules.empty() && ParseAutoPlaylist(rules, ap)) EvaluateAutoPlaylist(ap, ids, 1);
        if (!ids.empty()) PlayList(ids, 0);
        return;
    }
    if (c.action == CardAction::LocalPlaylist && c.playlistIndex >= 0 && c.playlistIndex < (int)g.playlists.size()) {
        const Playlist& pl = g.playlists[c.playlistIndex];
        std::vector<TrackId> ids = pl.items;
        if (pl.kind == PlaylistKind::Auto && !pl.rules.empty()) {
            AutoPlaylist ap;
            if (ParseAutoPlaylist(pl.rules, ap)) EvaluateAutoPlaylist(ap, ids, 1);
        }
        if (!ids.empty()) PlayList(ids, 0);
        return;
    }
    OpenCard(c);
}

// ---------------------------------------------------------------------------
// Crisp antialiased GDI drawing helpers

void DrawTxt(HDC dc, const wchar_t* text, RECT r, UINT flags, Rgb col, HFONT font = nullptr) {
    SetTextColor(dc, Ref(col));
    HGDIOBJ of = font ? SelectObject(dc, font) : nullptr;
    DrawTextW(dc, text, -1, &r, flags | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
    if (of) SelectObject(dc, of);
}

void DrawTxtWrap(HDC dc, const wchar_t* text, RECT r, Rgb col, HFONT font = nullptr) {
    SetTextColor(dc, Ref(col));
    HGDIOBJ of = font ? SelectObject(dc, font) : nullptr;
    DrawTextW(dc, text, -1, &r, DT_LEFT | DT_TOP | DT_WORDBREAK | DT_END_ELLIPSIS | DT_NOPREFIX);
    if (of) SelectObject(dc, of);
}

void FillRoundRect(HDC dc, RECT r, int rad, COLORREF fill, COLORREF border = CLR_INVALID) {
    HBRUSH br = CreateSolidBrush(fill);
    HPEN pen = border == CLR_INVALID ? (HPEN)GetStockObject(NULL_PEN) : CreatePen(PS_SOLID, 1, border);
    HGDIOBJ ob = SelectObject(dc, br), op = SelectObject(dc, pen);
    RoundRect(dc, r.left, r.top, r.right + 1, r.bottom + 1, rad, rad);
    SelectObject(dc, ob); SelectObject(dc, op);
    DeleteObject(br);
    if (border != CLR_INVALID) DeleteObject(pen);
}

// Smooth antialiased filled circle blended over `bgRgb` (no jagged Win32 Ellipse edges).
void FillAACircle(HDC dc, RECT r, Rgb fillRgb, Rgb bgRgb) {
    const int side = std::min<int>(r.right - r.left, r.bottom - r.top);
    if (side <= 0) return;
    const int left = (r.left + r.right - side) / 2, top = (r.top + r.bottom - side) / 2;
    const int bgR = (int)((bgRgb >> 16) & 0xFF), bgG = (int)((bgRgb >> 8) & 0xFF), bgB = (int)(bgRgb & 0xFF);
    const int fgR = (int)((fillRgb >> 16) & 0xFF), fgG = (int)((fillRgb >> 8) & 0xFF), fgB = (int)(fillRgb & 0xFF);
    const float c = (side - 1) * 0.5f, rad = side * 0.5f - 0.6f;
    std::vector<uint32_t> px((size_t)side * (size_t)side);
    for (int y = 0; y < side; ++y) {
        const float dy = y - c;
        for (int x = 0; x < side; ++x) {
            const float dx = x - c;
            const float a = std::clamp(rad + 0.5f - std::sqrt(dx * dx + dy * dy), 0.0f, 1.0f);
            const int cr = bgR + (int)std::lround((fgR - bgR) * a);
            const int cg = bgG + (int)std::lround((fgG - bgG) * a);
            const int cb = bgB + (int)std::lround((fgB - bgB) * a);
            px[(size_t)y * (size_t)side + (size_t)x] = ((uint32_t)cr << 16) | ((uint32_t)cg << 8) | (uint32_t)cb;
        }
    }
    BITMAPINFO bi{};
    bi.bmiHeader = {sizeof(BITMAPINFOHEADER), side, -side, 1, 32, BI_RGB};
    StretchDIBits(dc, left, top, side, side, 0, 0, side, side, px.data(), &bi, DIB_RGB_COLORS, SRCCOPY);
}

void DrawPlayTri(HDC dc, RECT r, COLORREF col) {
    const int cx = (r.left + r.right) / 2 + S(1), cy = (r.top + r.bottom) / 2;
    const int sz = std::max(S(5), (int)(r.bottom - r.top) / 4);
    POINT pts[3] = {{cx - sz + S(1), cy - sz}, {cx + sz, cy}, {cx - sz + S(1), cy + sz}};
    HBRUSH br = CreateSolidBrush(col);
    HPEN pen = CreatePen(PS_SOLID, 1, col);
    HGDIOBJ ob = SelectObject(dc, br), op = SelectObject(dc, pen);
    Polygon(dc, pts, 3);
    SelectObject(dc, ob); SelectObject(dc, op);
    DeleteObject(br); DeleteObject(pen);
}

// Spotify's signature diagonal purple-to-lavender Liked Songs tile with a centered white heart.
void DrawLikedSongsArt(HDC dc, RECT r) {
    const int w = std::max(1, (int)(r.right - r.left)), h = std::max(1, (int)(r.bottom - r.top));
    std::vector<uint32_t> px((size_t)w * (size_t)h);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const double t = std::clamp((x / (double)w + y / (double)h) * 0.5, 0.0, 1.0);
            const Rgb c = t < 0.55 ? BlendRgb(0x450AF5, 0x7A6FF0, t / 0.55)
                                   : BlendRgb(0x7A6FF0, 0xB8E3D8, (t - 0.55) / 0.45);
            px[(size_t)y * (size_t)w + (size_t)x] = c;
        }
    }
    BITMAPINFO bi{};
    bi.bmiHeader = {sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB};
    StretchDIBits(dc, r.left, r.top, w, h, 0, 0, w, h, px.data(), &bi, DIB_RGB_COLORS, SRCCOPY);
    HFONT hf = (h >= S(100) && s_sp && s_sp->fontH1) ? s_sp->fontH1 : (s_sp && s_sp->fontH2 ? s_sp->fontH2 : g.fontBold);
    DrawTxt(dc, L"\x2665", r, DT_CENTER, 0xFFFFFF, hf);
}

void DrawMagnifierIcon(HDC dc, RECT r, COLORREF col) {
    const int cx = (r.left + r.right) / 2 - S(1), cy = (r.top + r.bottom) / 2 - S(1);
    const int rad = S(5);
    HPEN pen = CreatePen(PS_SOLID, std::max(1, S(2)), col);
    HGDIOBJ op = SelectObject(dc, pen), ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
    Ellipse(dc, cx - rad, cy - rad, cx + rad + 1, cy + rad + 1);
    MoveToEx(dc, cx + S(4), cy + S(4), nullptr);
    LineTo(dc, cx + S(8), cy + S(8));
    SelectObject(dc, op); SelectObject(dc, ob);
    DeleteObject(pen);
}

void DrawProgressRing(HDC dc, RECT r, int percent) {
    const int w = std::max(2, S(2));
    HPEN pBg = CreatePen(PS_SOLID, w, Ref(P().border));
    HGDIOBJ op = SelectObject(dc, pBg), ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
    Ellipse(dc, r.left + 1, r.top + 1, r.right - 1, r.bottom - 1);
    SelectObject(dc, op); DeleteObject(pBg);

    const double frac = std::clamp(percent, 5, 100) / 100.0;
    const double cx = (r.left + r.right) * 0.5, cy = (r.top + r.bottom) * 0.5;
    const double rad = std::max(3.0, (r.right - r.left - 2) * 0.5);
    const double a0 = -1.5707963, a1 = a0 + frac * 6.2831853;
    HPEN pFg = CreatePen(PS_SOLID, w, Ref(P().accent));
    op = SelectObject(dc, pFg);
    if (frac >= 0.99) Ellipse(dc, r.left + 1, r.top + 1, r.right - 1, r.bottom - 1);
    else Arc(dc, r.left + 1, r.top + 1, r.right - 1, r.bottom - 1,
             (int)std::lround(cx + rad * std::cos(a1)), (int)std::lround(cy + rad * std::sin(a1)),
             (int)std::lround(cx + rad * std::cos(a0)), (int)std::lround(cy + rad * std::sin(a0)));
    SelectObject(dc, op); SelectObject(dc, ob); DeleteObject(pFg);
}

void DrawArtBox(HDC dc, RECT r, const std::string& coverKey, TrackId tr, const std::wstring& name,
                bool circular = false, Rgb tint = kNoRgb, bool likedStyle = false, bool editorial = false, int radius = 6) {
    const int saved = SaveDC(dc);
    HRGN rgn = circular ? CreateEllipticRgn(r.left, r.top, r.right, r.bottom)
                        : CreateRoundRectRgn(r.left, r.top, r.right + 1, r.bottom + 1, S(radius) * 2, S(radius) * 2);
    if (rgn) SelectClipRgn(dc, rgn);

    if (likedStyle) {
        DrawLikedSongsArt(dc, r);
    } else {
        const ArtImage* img = LookupCover(coverKey, tr);
        if (img && !img->Empty()) {
            DrawCoverArt(dc, r, *img);
        } else if (tint != kNoRgb) {
            // Subtle diagonal gradient tile when no cover image is available yet
            const int h = std::max(1, (int)(r.bottom - r.top));
            const Rgb hi = BlendRgb(tint, 0xFFFFFF, 0.14);
            const Rgb lo = BlendRgb(tint, 0x000000, 0.30);
            for (int b = 0; b < 8; ++b)
                FillSolid(dc, {r.left, r.top + h * b / 8, r.right, r.top + h * (b + 1) / 8}, Ref(BlendRgb(hi, lo, b / 7.0)));
            std::wstring ini = CoverInitial(name);
            DrawTxt(dc, ini.c_str(), r, DT_CENTER, TextOn(tint), s_sp && s_sp->fontH2 ? s_sp->fontH2 : g.fontBold);
        } else {
            DrawCoverPlaceholder(dc, r, name);
        }
        // Spotify-style colored bottom strip + bold label on Made For You mixes
        if (editorial && (r.bottom - r.top) >= S(90)) {
            const Rgb barCol = tint != kNoRgb ? tint : P().accent;
            RECT scrim{r.left, r.bottom - S(34), r.right, r.bottom};
            FillSolid(dc, scrim, Ref(BlendRgb(0x000000, barCol, 0.25)));
            FillSolid(dc, {r.left, r.bottom - S(5), r.right, r.bottom}, Ref(barCol));
            RECT lbl{r.left + S(8), r.bottom - S(32), r.right - S(8), r.bottom - S(7)};
            DrawTxt(dc, name.c_str(), lbl, DT_LEFT | DT_END_ELLIPSIS, 0xFFFFFF, s_sp && s_sp->fontCard ? s_sp->fontCard : g.fontBold);
        }
    }

    RestoreDC(dc, saved);
    if (rgn) DeleteObject(rgn);
}

void DrawPill(HDC dc, RECT r, const wchar_t* label, bool active, bool hover, bool translucent = false) {
    Rgb bg = active ? P().text : hover ? 0x3A3A3A : (translucent ? 0x2A2A2A : P().surface2);
    FillRoundRect(dc, r, r.bottom - r.top, Ref(bg));
    DrawTxt(dc, label, r, DT_CENTER, active ? P().bg : P().text, active ? g.fontBold : g.font);
}

int MeasureTextW(HDC dc, const wchar_t* text, HFONT f) {
    HGDIOBJ of = f ? SelectObject(dc, f) : nullptr;
    SIZE sz{};
    GetTextExtentPoint32W(dc, text, (int)wcslen(text), &sz);
    if (of) SelectObject(dc, of);
    return sz.cx;
}

// ---------------------------------------------------------------------------
// Paint Left Rail ("Your Library" — matches Spotify Desktop closely)

void PaintNavLibItem(HDC dc, RECT row, const wchar_t* title, const wchar_t* sub, const std::string& ck, TrackId tr,
                     Rgb tint, bool active, bool hov, bool circular = false, bool likedStyle = false, bool pinned = false) {
    if (active || hov) FillRoundRect(dc, row, S(6), Ref(active ? P().select : P().hover));
    const int artSz = S(46);
    RECT art{row.left + S(8), row.top + (row.bottom - row.top - artSz) / 2,
             row.left + S(8) + artSz, row.top + (row.bottom - row.top + artSz) / 2};
    DrawArtBox(dc, art, ck, tr, title, circular, tint, likedStyle, false, 4);
    const int tx = art.right + S(12);
    DrawTxt(dc, title, {tx, row.top + S(7), row.right - S(8), row.top + S(27)},
            DT_LEFT | DT_END_ELLIPSIS, active ? P().playing : P().text,
            s_sp && s_sp->fontCard ? s_sp->fontCard : g.fontBold);
    int sx = tx;
    if (pinned) {
        DrawTxt(dc, L"\x2605", {sx, row.top + S(27), sx + S(14), row.bottom - S(6)}, DT_LEFT, P().accent,
                s_sp && s_sp->fontSmall ? s_sp->fontSmall : g.font);
        sx += S(15);
    }
    DrawTxt(dc, sub, {sx, row.top + S(27), row.right - S(8), row.bottom - S(6)},
            DT_LEFT | DT_END_ELLIPSIS, P().sub, s_sp && s_sp->fontSmall ? s_sp->fontSmall : g.font);
}

void PaintSpotifyNav(HDC dc, RECT rc) {
    SpotifyState& s = Sp();
    FillSolid(dc, rc, Ref(P().bg));
    SetBkMode(dc, TRANSPARENT);
    s.navHits.clear();
    const PageEntry* cur = CurrentPage();
    const PageKind ck = cur ? cur->kind : PageKind::Home;
    const int pad = S(14);
    int y = S(14) - s.navScroll;
    const int startY = y;

    // Header: "Your Library" + "+" (New playlist)
    {
        DrawTxt(dc, L"Your Library", {pad, y, rc.right - S(46), y + S(28)}, DT_LEFT, P().text,
                s.fontCard ? s.fontCard : g.fontBold);
        RECT addBtn{rc.right - S(38), y, rc.right - S(10), y + S(28)};
        const int idx = (int)s.navHits.size();
        if (s.navHover == idx) FillAACircle(dc, addBtn, P().hover, P().bg);
        DrawTxt(dc, L"+", addBtn, DT_CENTER, s.navHover == idx ? P().text : P().sub, s.fontH2 ? s.fontH2 : g.fontBold);
        s.navHits.push_back({addBtn, 6, 0});
        y += S(38);
    }

    // Filter pills: Pure Spotify shows Playlists / Artists / Albums (filtering the rail in place);
    // Show cordinal UI details switches to cordinal's native Albums / Artists / Tracks / Radio / Shelf tabs.
    const bool cordinalUi = SpotifyShowCordinalUi();
    int cx = pad, cy = y;
    if (!cordinalUi) {
        static const struct { const wchar_t* name; int filter; } kSpChips[] = {
            {L"Playlists", 1}, {L"Artists", 2}, {L"Albums", 3},
        };
        for (const auto& ch : kSpChips) {
            const int cw = MeasureTextW(dc, ch.name, g.font) + S(24);
            RECT cr{cx, cy, cx + cw, cy + S(28)};
            DrawPill(dc, cr, ch.name, s.navFilter == ch.filter, s.navHover == (int)s.navHits.size());
            s.navHits.push_back({cr, 7, ch.filter});
            cx += cw + S(6);
        }
        y = cy + S(38);
    } else {
        static const struct { const wchar_t* name; PageKind pk; } kChips[] = {
            {L"Albums", PageKind::LibAlbums}, {L"Artists", PageKind::LibArtists},
            {L"Tracks", PageKind::LibTracks}, {L"Radio", PageKind::Radio}, {L"Shelf", PageKind::Shelf},
        };
        for (const auto& ch : kChips) {
            const int cw = MeasureTextW(dc, ch.name, g.font) + S(22);
            if (cx > pad && cx + cw > rc.right - pad) { cx = pad; cy += S(30); }
            RECT cr{cx, cy, cx + cw, cy + S(26)};
            DrawPill(dc, cr, ch.name, ck == ch.pk, s.navHover == (int)s.navHits.size());
            s.navHits.push_back({cr, 0, (int)ch.pk});
            cx += cw + S(6);
        }
        y = cy + S(36);
    }

    size_t favCount = 0;
    for (TrackId id = 0; id < (TrackId)g_lib.Count(); ++id)
        if (g_lib[id].InLibrary() && g_lib.Favorite(id)) ++favCount;
    std::wstring favSub = L"Playlist \x2022 " + std::to_wstring(favCount) + L" songs";

    const int rowH = S(58);
    auto pushItem = [&](const wchar_t* title, const wchar_t* sub, const std::string& cov, TrackId tr, Rgb tint,
                        bool active, uint8_t kind, int idx, bool circ = false, bool liked = false, bool pinned = false) {
        if (y + rowH >= 0 && y <= rc.bottom) {
            RECT row{S(6), y, rc.right - S(6), y + rowH};
            PaintNavLibItem(dc, row, title, sub, cov, tr, tint, active, s.navHover == (int)s.navHits.size(), circ, liked, pinned);
            s.navHits.push_back({row, kind, idx});
        }
        y += rowH + S(2);
    };

    const bool showPlaylists = cordinalUi || s.navFilter == 0 || s.navFilter == 1;
    const bool showArtists = cordinalUi || s.navFilter == 0 || s.navFilter == 2;
    const bool showAlbums = cordinalUi || s.navFilter == 0 || s.navFilter == 3;

    // 1. Pinned Liked Songs
    if (showPlaylists) {
        pushItem(L"Liked Songs", favSub.c_str(), "", kNone, 0x5B3CE6,
                 cur && cur->kind == PageKind::Playlist && cur->playlistIndex < 0 && cur->mix == MixPreset::Favorites && !cur->flags,
                 1, 0, false, true, true);
    }

    // 2. Top local artists (circular portraits, just like Spotify's Your Library!)
    if (showArtists) {
        const size_t maxArt = (!cordinalUi && s.navFilter == 2) ? s.navArtists.size() : 3;
        for (size_t i = 0; i < s.navArtists.size() && i < maxArt; ++i) {
            const Card& art = s.navArtists[i];
            std::wstring wt = FromUtf8(art.t.title);
            pushItem(wt.c_str(), L"Artist", CardCoverKey(art), art.coverTrack, kNoRgb,
                     cur && cur->kind == PageKind::Artist && SameLoose(cur->artist, art.t.title), 5, (int)i, true);
        }
    }

    // 3. On Repeat mix & User/Auto playlists
    if (showPlaylists) {
        TrackId repMix = FirstMixTrack(MixPreset::OnRepeat);
        pushItem(L"On Repeat", cordinalUi ? L"Mix \x2022 Made for you" : L"Playlist \x2022 Made for you",
                 repMix != kNone ? "local:" + std::to_string(repMix) : "", repMix, 0x1A6B4A,
                 cur && cur->kind == PageKind::Playlist && cur->playlistIndex < 0 && cur->mix == MixPreset::OnRepeat && !cur->flags,
                 2, (int)MixPreset::OnRepeat);

        for (int i = 1; i < (int)g.playlists.size(); ++i) {
            const Playlist& pl = g.playlists[i];
            if (pl.kind == PlaylistKind::NowPlaying || pl.name == L"Favorites") continue;
            size_t cnt = 0;
            TrackId rep = FirstPlaylistTrack(pl, &cnt);
            std::wstring sub = (cordinalUi && pl.kind == PlaylistKind::Auto) ? L"Auto-playlist" : L"Playlist";
            if (cnt > 0) sub += L" \x2022 " + std::to_wstring(cnt) + L" songs";
            pushItem(pl.name.c_str(), sub.c_str(), rep != kNone ? "local:" + std::to_string(rep) : "", rep, kNoRgb,
                     cur && cur->kind == PageKind::Playlist && cur->playlistIndex == i, 3, i);
        }
    }

    // 4. Recent local albums
    if (showAlbums) {
        for (int i = 0; i < (int)s.navAlbums.size(); ++i) {
            const Card& alb = s.navAlbums[i];
            std::wstring wt = FromUtf8(alb.t.title);
            std::wstring wa = L"Album \x2022 " + FromUtf8(alb.t.artist);
            pushItem(wt.c_str(), wa.c_str(), CardCoverKey(alb), alb.coverTrack, kNoRgb,
                     cur && cur->kind == PageKind::Album && SameLoose(cur->album, alb.t.album), 4, i);
        }
    }
    s.navContentH = (y - startY) + S(16);
}

// ---------------------------------------------------------------------------
// Paint Main Canvas (Spotify Home, Album, Artist, Playlist, Search, Downloads)

void PaintCard(HDC dc, RECT r, const Card& c, int shelfIdx, int cardIdx) {
    SpotifyState& s = Sp();
    const bool hov = PtInRect(&r, s.mouse) != FALSE;
    // Borderless at rest (just like Spotify!), smooth rounded surface lift on hover.
    if (hov) FillRoundRect(dc, r, S(8), Ref(P().hover));
    const int pad = S(10), artSz = (int)(r.right - r.left) - 2 * pad;
    RECT art{r.left + pad, r.top + pad, r.left + pad + artSz, r.top + pad + artSz};
    std::wstring wt = FromUtf8(c.t.title), ws = FromUtf8(c.t.artist);
    if (c.t.year && (c.action == CardAction::OnlineAlbum || c.action == CardAction::LocalAlbum))
        ws += L" \x2022 " + std::to_wstring(c.t.year);
    DrawArtBox(dc, art, CardCoverKey(c), c.coverTrack, wt, c.circular, c.tint, c.likedStyle, c.editorialBadge, 6);
    s.hits.push_back({r, HitZone::CardOpen, shelfIdx, cardIdx});

    DlState dlSt = DlState::Queued; int dlPct = 0;
    const std::string dKey = c.action == CardAction::OnlineAlbum ? MakeAlbumKey(c.t.artist, c.t.title) : TrackKey(c.t);
    const bool hasDl = (c.action == CardAction::OnlineAlbum || c.action == CardAction::Track) &&
                       FindDownloadState(dKey, dlSt, dlPct);
    const Rgb circleBg = hov ? P().hover : P().bg;
    if (hasDl && (dlSt == DlState::Queued || dlSt == DlState::Downloading)) {
        RECT ring{art.right - S(28), art.top + S(6), art.right - S(6), art.top + S(28)};
        FillAACircle(dc, ring, P().surface, circleBg);
        DrawProgressRing(dc, {ring.left + S(2), ring.top + S(2), ring.right - S(2), ring.bottom - S(2)}, dlPct);
    } else if (hov && c.owned && (c.action == CardAction::OnlineAlbum || c.action == CardAction::Track)) {
        RECT chk{art.right - S(24), art.top + S(6), art.right - S(6), art.top + S(24)};
        FillAACircle(dc, chk, P().accent, circleBg);
        DrawTxt(dc, L"\x2713", chk, DT_CENTER, TextOn(P().accent), s.fontSmall ? s.fontSmall : g.fontBold);
    } else if (hov && !c.owned && (c.action == CardAction::OnlineAlbum || c.action == CardAction::Track)) {
        RECT dlBtn{art.right - S(30), art.top + S(6), art.right - S(6), art.top + S(30)};
        FillAACircle(dc, dlBtn, PtInRect(&dlBtn, s.mouse) ? P().select : P().surface, circleBg);
        DrawTxt(dc, L"\x2193", dlBtn, DT_CENTER, P().text, g.fontBold);
        s.hits.push_back({dlBtn, HitZone::CardDownload, shelfIdx, cardIdx});
    }

    if (hov && c.action != CardAction::Artist && c.action != CardAction::GenreChip) {
        const int pb = S(42);
        RECT playRc{art.right - pb - S(8), art.bottom - pb - S(8), art.right - S(8), art.bottom - S(8)};
        FillAACircle(dc, playRc, PtInRect(&playRc, s.mouse) ? P().accent2 : P().accent, circleBg);
        DrawPlayTri(dc, playRc, Ref(TextOn(P().accent)));
        s.hits.push_back({playRc, HitZone::CardPlay, shelfIdx, cardIdx});
    }

    DrawTxt(dc, wt.c_str(), {r.left + pad, art.bottom + S(10), r.right - pad, art.bottom + S(29)},
            DT_LEFT | DT_END_ELLIPSIS, P().text, s.fontCard ? s.fontCard : g.fontBold);
    DrawTxtWrap(dc, ws.c_str(), {r.left + pad, art.bottom + S(31), r.right - pad, r.bottom - S(6)},
                P().sub, s.fontSmall ? s.fontSmall : g.font);
}

void PaintShelf(HDC dc, int& y, int w, int pad, int si, const wchar_t* eyebrow = nullptr) {
    SpotifyState& s = Sp();
    const auto& cards = s.shelfCards[si];
    if (cards.empty()) return;
    const int cardW = S(176), cardH = S(238), gap = S(8);
    const int perRow = std::max(1, (std::max(cardW, w - 2 * pad) + gap) / (cardW + gap));
    const int maxOff = std::max(0, (int)cards.size() - perRow);
    s.shelfOffset[si] = std::clamp(s.shelfOffset[si], 0, maxOff);

    if (eyebrow) {
        DrawTxt(dc, eyebrow, {pad, y, w - pad, y + S(16)}, DT_LEFT, P().sub, s.fontSmall ? s.fontSmall : g.font);
        y += S(17);
    }
    DrawTxt(dc, s.shelfTitles[si].c_str(), {pad, y, w - pad - S(70), y + S(30)}, DT_LEFT | DT_END_ELLIPSIS,
            P().text, s.fontH2 ? s.fontH2 : g.fontBold);
    if (maxOff > 0) {
        RECT rR{w - pad - S(28), y + S(2), w - pad, y + S(30)};
        RECT rL{rR.left - S(32), y + S(2), rR.left - S(4), y + S(30)};
        FillAACircle(dc, rL, s.shelfOffset[si] > 0 ? P().surface2 : P().bg, P().bg);
        FillAACircle(dc, rR, s.shelfOffset[si] < maxOff ? P().surface2 : P().bg, P().bg);
        DrawTxt(dc, L"\x2039", rL, DT_CENTER, s.shelfOffset[si] > 0 ? P().text : P().faint, g.fontBold);
        DrawTxt(dc, L"\x203A", rR, DT_CENTER, s.shelfOffset[si] < maxOff ? P().text : P().faint, g.fontBold);
        if (s.shelfOffset[si] > 0) s.hits.push_back({rL, HitZone::ShelfLeft, si, 0});
        if (s.shelfOffset[si] < maxOff) s.hits.push_back({rR, HitZone::ShelfRight, si, 0});
    }
    y += S(34);
    int x = pad - S(10);  // align cover art flush with heading pad
    for (int i = s.shelfOffset[si]; i < (int)cards.size() && x + cardW <= w - pad + S(24); ++i) {
        PaintCard(dc, {x, y, x + cardW, y + cardH}, cards[i], si, i);
        x += cardW + gap;
    }
    y += cardH + S(22);
}

void PaintTrackTable(HDC dc, int& y, int w, int pad) {
    SpotifyState& s = Sp();
    const int rowH = S(48);
    HFONT sm = s.fontSmall ? s.fontSmall : g.font;
    DrawTxt(dc, L"#", {pad + S(8), y, pad + S(36), y + S(22)}, DT_CENTER, P().faint, sm);
    DrawTxt(dc, L"Title", {pad + S(44), y, w - pad - S(132), y + S(22)}, DT_LEFT, P().faint, sm);
    DrawTxt(dc, L"Time", {w - pad - S(58), y, w - pad - S(8), y + S(22)}, DT_RIGHT, P().faint, sm);
    y += S(24);
    FillSolid(dc, {pad, y, w - pad, y + 1}, Ref(P().border));
    y += S(8);

    const bool showAlbum = !CurrentPage() || CurrentPage()->kind != PageKind::Album;
    for (size_t i = 0; i < s.pageTracks.size(); ++i) {
        const TrackRow& r = s.pageTracks[i];
        RECT rr{pad, y, w - pad, y + rowH};
        const bool hov = PtInRect(&rr, s.mouse) != FALSE;
        const bool isPlay = g.playing != kNone &&
                            ((r.localId != kNone && g.playing == r.localId) ||
                             (r.localId == kNone && g_lib.Contains(g.playing) && SameLoose(g_lib.View(g_lib[g.playing].title), r.t.title)));
        if (hov) FillRoundRect(dc, rr, S(6), Ref(P().hover));

        RECT cNum{rr.left + S(8), rr.top, rr.left + S(36), rr.bottom};
        RECT cHeart{rr.right - S(116), rr.top + S(12), rr.right - S(92), rr.bottom - S(12)};
        RECT cDl{rr.right - S(86), rr.top + S(12), rr.right - S(62), rr.bottom - S(12)};
        RECT cTime{rr.right - S(58), rr.top, rr.right - S(10), rr.bottom};
        std::wstring num = (hov || isPlay) ? L"\x25B6" : std::to_wstring(r.trackNo ? r.trackNo : (unsigned)(i + 1));
        DrawTxt(dc, num.c_str(), cNum, DT_CENTER, isPlay ? P().playing : hov ? P().text : P().sub, isPlay || hov ? g.fontBold : g.font);
        std::wstring wt = FromUtf8(r.t.title), wa = FromUtf8(r.t.artist);
        if (showAlbum && !r.t.album.empty()) wa += (wa.empty() ? L"" : L" \x2022 ") + FromUtf8(r.t.album);
        DrawTxt(dc, wt.c_str(), {cNum.right + S(8), rr.top + S(5), cHeart.left - S(10), rr.top + S(25)},
                DT_LEFT | DT_END_ELLIPSIS, isPlay ? P().playing : P().text, s.fontCard ? s.fontCard : g.fontBold);
        DrawTxt(dc, wa.c_str(), {cNum.right + S(8), rr.top + S(25), cHeart.left - S(10), rr.bottom - S(5)},
                DT_LEFT | DT_END_ELLIPSIS, P().sub, sm);
        DrawTxt(dc, r.favorite ? L"\x2665" : L"\x2661", cHeart, DT_CENTER,
                r.favorite ? P().accent : hov ? P().text : P().faint, g.fontBold);

        DlState dlSt = DlState::Queued; int dlPct = 0;
        const bool hasDl = !r.t.id.empty() && FindDownloadState(TrackKey(r.t), dlSt, dlPct);
        if (hasDl && (dlSt == DlState::Queued || dlSt == DlState::Downloading))
            DrawProgressRing(dc, {cDl.left + S(2), cDl.top + S(2), cDl.right - S(2), cDl.bottom - S(2)}, dlPct);
        else if (r.owned) DrawTxt(dc, L"\x2713", cDl, DT_CENTER, P().ok, g.fontBold);
        else if (hov || hasDl) DrawTxt(dc, L"\x2193", cDl, DT_CENTER, dlSt == DlState::Failed ? P().error : P().sub, g.fontBold);

        std::wstring dur = FormatSec(r.t.durationSec);
        DrawTxt(dc, dur.c_str(), cTime, DT_RIGHT, P().sub, g.font);

        s.hits.push_back({rr, HitZone::RowPlay, (int)i, 0});
        s.hits.push_back({cHeart, HitZone::RowHeart, (int)i, 0});
        if (!r.owned) s.hits.push_back({cDl, HitZone::RowDownload, (int)i, 0});
        y += rowH;
    }
}

void PaintHero(HDC dc, int& y, int w, int pad, const wchar_t* badge, bool circularArt, bool showDl, const wchar_t* dlLabel) {
    SpotifyState& s = Sp();
    double hue = s.heroHue;
    LookupCover(s.heroCoverKey, s.heroCoverTrack, &hue);
    if (hue >= 0 && !IsAchromaticCover(hue)) s.heroHue = hue;
    Rgb topCol = s.heroHue >= 0 ? BlendRgb(P().bg, HsvColor(s.heroHue, 0.55, 0.44), 0.62) : BlendRgb(P().bg, P().accent, 0.22);
    const int heroH = S(224);
    for (int i = 0; i < 24; ++i)
        FillSolid(dc, {0, y + heroH * i / 24, w, y + heroH * (i + 1) / 24}, Ref(BlendRgb(topCol, P().bg, i / 23.0)));

    const int artSz = S(168);
    RECT art{pad, y + S(28), pad + artSz, y + S(28) + artSz};
    const PageEntry* cur = CurrentPage();
    const bool likedHero = cur && cur->kind == PageKind::Playlist && cur->playlistIndex < 0 &&
                           cur->mix == MixPreset::Favorites && !cur->flags;
    DrawArtBox(dc, art, s.heroCoverKey, s.heroCoverTrack, s.heroTitle, circularArt,
               s.heroHue >= 0 ? HsvColor(s.heroHue, 0.4, 0.32) : kNoRgb, likedHero, false, 6);

    const int tx = art.right + S(24);
    DrawTxt(dc, badge, {tx, y + S(44), w - pad, y + S(60)}, DT_LEFT, P().text, s.fontSmall ? s.fontSmall : g.fontBold);
    DrawTxt(dc, s.heroTitle.c_str(), {tx, y + S(64), w - pad, y + S(110)}, DT_LEFT | DT_END_ELLIPSIS, P().text, s.fontH1 ? s.fontH1 : g.fontBold);
    RECT sr{tx, y + S(116), w - pad, y + S(140)};
    DrawTxt(dc, s.heroSub.c_str(), sr, DT_LEFT | DT_END_ELLIPSIS, P().text, s.fontCard ? s.fontCard : g.fontBold);
    if (!s.heroArtistName.empty() && cur && cur->kind == PageKind::Album)
        s.hits.push_back({sr, HitZone::HeroArtist, 0, 0});
    DrawTxt(dc, s.heroMeta.c_str(), {tx, y + S(144), w - pad, y + S(166)}, DT_LEFT | DT_END_ELLIPSIS, P().sub, g.font);
    y += heroH + S(14);

    const int playSz = S(50);
    RECT playRc{pad, y, pad + playSz, y + playSz};
    FillAACircle(dc, playRc, PtInRect(&playRc, s.mouse) ? P().accent2 : P().accent, P().bg);
    DrawPlayTri(dc, playRc, Ref(TextOn(P().accent)));
    s.hits.push_back({playRc, HitZone::HeroPlay, 0, 0});

    int ax = playRc.right + S(18);
    if (showDl) {
        RECT dlRc{ax, y + S(8), ax + S(148), y + playSz - S(8)};
        FillRoundRect(dc, dlRc, dlRc.bottom - dlRc.top, Ref(!s.pageAllOwned && PtInRect(&dlRc, s.mouse) ? P().select : P().surface2),
                      Ref(s.pageAllOwned ? P().accent : P().border));
        DrawTxt(dc, s.pageAllOwned ? L"In library \x2713" : dlLabel, dlRc, DT_CENTER, s.pageAllOwned ? P().accent : P().text, g.fontBold);
        if (!s.pageAllOwned) s.hits.push_back({dlRc, HitZone::HeroDownload, 0, 0});
        ax = dlRc.right + S(12);
    }
    RECT shRc{ax, y + S(8), ax + S(94), y + playSz - S(8)};
    FillRoundRect(dc, shRc, shRc.bottom - shRc.top, Ref(PtInRect(&shRc, s.mouse) ? P().select : P().surface2), Ref(P().border));
    DrawTxt(dc, L"Shuffle", shRc, DT_CENTER, P().text, g.font);
    s.hits.push_back({shRc, HitZone::HeroShuffle, 0, 0});
    y += playSz + S(20);
}

void PaintSpotifyView(HDC dc, RECT rc) {
    SpotifyState& s = Sp();
    FillSolid(dc, rc, Ref(P().bg));
    SetBkMode(dc, TRANSPARENT);
    s.hits.clear();
    const int w = rc.right, pad = S(24);
    int y = S(16) - s.scroll;
    const int startY = y;
    const PageEntry* cur = CurrentPage();
    const PageKind kind = cur ? cur->kind : PageKind::Home;

    if (kind == PageKind::Home) {
        // Atmospheric Spotify-style top gradient wash fading smoothly into #121212
        if (s.scroll < S(240)) {
            double washHue = 265.0;  // subtle Spotify plum/indigo fallback
            if (!s.jumpCards.empty()) {
                for (const Card& jc : s.jumpCards) {
                    double h = -1;
                    LookupCover(CardCoverKey(jc), jc.coverTrack, &h);
                    if (h >= 0 && !IsAchromaticCover(h)) { washHue = h; break; }
                }
            }
            const Rgb topWash = BlendRgb(P().bg, HsvColor(washHue, 0.45, 0.36), 0.42);
            const int washH = S(220);
            for (int b = 0; b < 22; ++b) {
                int y0 = -s.scroll + washH * b / 22;
                int y1 = -s.scroll + washH * (b + 1) / 22;
                if (y1 > 0) FillSolid(dc, {0, std::max(0, y0), w, y1}, Ref(BlendRgb(topWash, P().bg, b / 21.0)));
            }
        }

        // Top filter pills: All · New Releases · Charts · Discover · Genres / Moods
        static const wchar_t* const kPills[] = {L"All", L"New Releases", L"Charts", L"Discover", L"Genres / Moods"};
        int px = pad;
        for (int i = 0; i < 5; ++i) {
            const int pw = MeasureTextW(dc, kPills[i], s.homeFilter == i ? g.fontBold : g.font) + S(26);
            RECT pr{px, y, px + pw, y + S(32)};
            DrawPill(dc, pr, kPills[i], s.homeFilter == i, PtInRect(&pr, s.mouse) != FALSE, true);
            s.hits.push_back({pr, HitZone::HomeFilter, i, 0});
            px += pw + S(8);
        }
        y += S(48);

        // 2x4 "Jump back in" grid (matches Spotify reference screenshot!)
        if (s.homeFilter == 0 && !s.jumpCards.empty()) {
            const int cols = w >= S(920) ? 4 : w >= S(640) ? 3 : 2;
            const int gap = S(10), ch = S(56);
            const int cw = (w - 2 * pad - (cols - 1) * gap) / cols;
            const size_t showN = std::min<size_t>(s.jumpCards.size(), (size_t)cols * 2);
            for (size_t i = 0; i < showN; ++i) {
                const int col = (int)(i % cols), row = (int)(i / cols);
                RECT cr{pad + col * (cw + gap), y + row * (ch + gap), pad + col * (cw + gap) + cw, y + row * (ch + gap) + ch};
                const bool hov = PtInRect(&cr, s.mouse) != FALSE;
                const Rgb cardBg = hov ? 0x3A3A3A : 0x282828;
                FillRoundRect(dc, cr, S(6), Ref(cardBg));
                std::wstring wt = FromUtf8(s.jumpCards[i].t.title);
                DrawArtBox(dc, {cr.left, cr.top, cr.left + ch, cr.bottom}, CardCoverKey(s.jumpCards[i]),
                           s.jumpCards[i].coverTrack, wt, false, s.jumpCards[i].tint, s.jumpCards[i].likedStyle, false, 4);
                RECT tr{cr.left + ch + S(12), cr.top + S(8), cr.right - (hov ? S(48) : S(10)), cr.bottom - S(6)};
                DrawTxtWrap(dc, wt.c_str(), tr, P().text, s.fontCard ? s.fontCard : g.fontBold);
                s.hits.push_back({cr, HitZone::CardOpen, -1, (int)i});
                if (hov) {
                    const int pb = S(38);
                    RECT pbRc{cr.right - pb - S(8), cr.top + (ch - pb) / 2, cr.right - S(8), cr.top + (ch + pb) / 2};
                    FillAACircle(dc, pbRc, PtInRect(&pbRc, s.mouse) ? P().accent2 : P().accent, cardBg);
                    DrawPlayTri(dc, pbRc, Ref(TextOn(P().accent)));
                    s.hits.push_back({pbRc, HitZone::CardPlay, -1, (int)i});
                }
            }
            y += (int)((showN + cols - 1) / cols) * (ch + gap) + S(20);
        }

        if (!online::Config().searchMusic) {
            RECT ban{pad, y, w - pad, y + S(48)};
            FillRoundRect(dc, ban, S(8), Ref(P().surface2), Ref(P().border));
            DrawTxt(dc, L"Online discovery is off. Turn it on for Charts, New Releases, and Discover Weekly.",
                    {ban.left + S(16), ban.top, ban.right - S(142), ban.bottom}, DT_LEFT | DT_END_ELLIPSIS, P().sub, g.font);
            RECT eb{ban.right - S(130), ban.top + S(9), ban.right - S(12), ban.bottom - S(9)};
            FillRoundRect(dc, eb, eb.bottom - eb.top, Ref(P().accent));
            DrawTxt(dc, L"Enable online", eb, DT_CENTER, TextOn(P().accent), g.fontBold);
            s.hits.push_back({eb, HitZone::EnableOnline, 0, 0});
            y += S(60);
        } else if (s.homeLoading) {
            DrawTxt(dc, L"Loading personalized shelves, new releases, and charts...", {pad, y, w - pad, y + S(24)}, DT_LEFT, P().sub, g.font);
            y += S(30);
        }

        for (int si = 0; si < s.shelfCount; ++si) {
            const wchar_t* eye = (si == 0 && s.shelfTitles[si] == L"Made for you") ? L"YOUR MIXES & TASTE" : nullptr;
            PaintShelf(dc, y, w, pad, si, eye);
        }
    } else if (kind == PageKind::Album || kind == PageKind::Playlist) {
        const bool isAlbum = kind == PageKind::Album;
        const bool showDl = isAlbum || (cur && cur->flags != 0);
        PaintHero(dc, y, w, pad, isAlbum ? L"ALBUM" : L"PLAYLIST", false, showDl, isAlbum ? L"Download album" : L"Save playlist");
        if (s.pageLoading) { DrawTxt(dc, L"Loading tracklist...", {pad, y, w - pad, y + S(26)}, DT_LEFT, P().sub, g.font); y += S(30); }
        else if (!s.pageError.empty()) { DrawTxt(dc, s.pageError.c_str(), {pad, y, w - pad, y + S(26)}, DT_LEFT, P().error, g.font); y += S(30); }
        else PaintTrackTable(dc, y, w, pad);
    } else if (kind == PageKind::Artist) {
        PaintHero(dc, y, w, pad, L"ARTIST", true, false, L"");
        if (s.pageLoading && s.pageTracks.empty()) {
            DrawTxt(dc, L"Loading artist profile...", {pad, y, w - pad, y + S(26)}, DT_LEFT, P().sub, g.font);
            y += S(30);
        }
        if (!s.pageTracks.empty()) {
            DrawTxt(dc, L"Popular", {pad, y, w - pad, y + S(30)}, DT_LEFT, P().text, s.fontH2 ? s.fontH2 : g.fontBold);
            y += S(34);
            PaintTrackTable(dc, y, w, pad);
            y += S(22);
        }
        for (int si = 0; si < s.shelfCount; ++si) PaintShelf(dc, y, w, pad, si);
    } else if (kind == PageKind::Search) {
        static const wchar_t* const kTabs[] = {L"All", L"Songs", L"Albums", L"Artists", L"Playlists"};
        int px = pad;
        for (int i = 0; i < 5; ++i) {
            const int pw = MeasureTextW(dc, kTabs[i], s.searchTab == i ? g.fontBold : g.font) + S(26);
            RECT pr{px, y, px + pw, y + S(32)};
            DrawPill(dc, pr, kTabs[i], s.searchTab == i, PtInRect(&pr, s.mouse) != FALSE, true);
            s.hits.push_back({pr, HitZone::SearchTab, i, 0});
            px += pw + S(8);
        }
        y += S(44);
        if (s.searchQuery.size() < 2) {
            PaintShelf(dc, y, w, pad, 0);
        } else {
            if (s.pageLoading) { DrawTxt(dc, L"Searching catalog...", {pad, y, w - pad, y + S(22)}, DT_LEFT, P().sub, g.font); y += S(26); }
            if ((s.searchTab == 0 || s.searchTab == 1) && !s.pageTracks.empty()) {
                DrawTxt(dc, L"Songs", {pad, y, w - pad, y + S(30)}, DT_LEFT, P().text, s.fontH2 ? s.fontH2 : g.fontBold);
                y += S(34);
                PaintTrackTable(dc, y, w, pad);
                y += S(20);
            }
            if (s.searchTab == 0 || s.searchTab == 2) PaintShelf(dc, y, w, pad, 0);
            if (s.searchTab == 0 || s.searchTab == 3) PaintShelf(dc, y, w, pad, 1);
            if (s.searchTab == 0 || s.searchTab == 4) PaintShelf(dc, y, w, pad, 2);
            if (!s.pageLoading && s.pageTracks.empty() && s.shelfCards[0].empty() && s.shelfCards[1].empty() && s.shelfCards[2].empty()) {
                DrawTxt(dc, L"No matching songs, albums, or artists.", {pad, y, w - pad, y + S(28)}, DT_LEFT, P().sub, g.font);
                y += S(32);
            }
        }
    } else if (kind == PageKind::Downloads) {
        DrawTxt(dc, L"Downloads", {pad, y, w - pad - S(200), y + S(36)}, DT_LEFT, P().text, s.fontH1 ? s.fontH1 : g.fontBold);
        RECT bClr{w - pad - S(100), y + S(3), w - pad, y + S(33)};
        RECT bCan{bClr.left - S(96), y + S(3), bClr.left - S(8), y + S(33)};
        DrawPill(dc, bCan, L"Cancel all", false, PtInRect(&bCan, s.mouse) != FALSE);
        DrawPill(dc, bClr, L"Clear done", false, PtInRect(&bClr, s.mouse) != FALSE);
        s.hits.push_back({bCan, HitZone::DlCancelAll, 0, 0});
        s.hits.push_back({bClr, HitZone::DlClearDone, 0, 0});
        y += S(48);
        if (s.downloads.empty()) {
            DrawTxt(dc, L"No downloads yet. Click Download on any song, album, or playlist to save it here.",
                    {pad, y, w - pad, y + S(28)}, DT_LEFT, P().sub, g.font);
            y += S(32);
        }
        for (size_t i = 0; i < s.downloads.size(); ++i) {
            const DownloadItem& d = s.downloads[i];
            RECT rr{pad, y, w - pad, y + S(52)};
            const bool hov = PtInRect(&rr, s.mouse) != FALSE;
            FillRoundRect(dc, rr, S(8), Ref(hov ? P().hover : P().surface2));
            RECT ring{rr.left + S(12), rr.top + S(13), rr.left + S(38), rr.bottom - S(13)};
            if (d.state == DlState::Downloading || d.state == DlState::Queued)
                DrawProgressRing(dc, ring, d.state == DlState::Queued ? 5 : d.percent);
            else {
                Rgb col = d.state == DlState::Done ? P().ok : P().error;
                FillAACircle(dc, ring, col, hov ? P().hover : P().surface2);
                DrawTxt(dc, d.state == DlState::Done ? L"\x2713" : L"!", ring, DT_CENTER, TextOn(col), g.fontBold);
            }
            std::wstring ti = FromUtf8(d.track.title), sub = FromUtf8(d.track.artist);
            if (d.state == DlState::Queued) sub += L" \x2022 Queued";
            else if (d.state == DlState::Downloading) sub += L" \x2022 Saving " + std::to_wstring(d.percent) + L"%";
            else if (d.state == DlState::Done) sub += L" \x2022 In library";
            else sub += L" \x2022 " + FromUtf8(d.error);
            DrawTxt(dc, ti.c_str(), {ring.right + S(14), rr.top + S(6), rr.right - S(104), rr.top + S(26)}, DT_LEFT | DT_END_ELLIPSIS, P().text, s.fontCard ? s.fontCard : g.fontBold);
            DrawTxt(dc, sub.c_str(), {ring.right + S(14), rr.top + S(26), rr.right - S(104), rr.bottom - S(5)}, DT_LEFT | DT_END_ELLIPSIS,
                    d.state == DlState::Failed ? P().error : P().sub, s.fontSmall ? s.fontSmall : g.font);
            if (d.state == DlState::Done && d.savedId != kNone) {
                RECT act{rr.right - S(76), rr.top + S(11), rr.right - S(12), rr.bottom - S(11)};
                DrawPill(dc, act, L"Play", false, PtInRect(&act, s.mouse) != FALSE);
                s.hits.push_back({act, HitZone::DlPlay, (int)i, 0});
            } else if (d.state == DlState::Failed) {
                RECT act{rr.right - S(76), rr.top + S(11), rr.right - S(12), rr.bottom - S(11)};
                DrawPill(dc, act, L"Retry", false, PtInRect(&act, s.mouse) != FALSE);
                s.hits.push_back({act, HitZone::DlRetry, (int)i, 0});
            }
            y += S(58);
        }
    }

    s.contentH = (y - startY) + S(28);
    const int maxS = std::max(0, s.contentH - (int)rc.bottom);
    if (s.scroll > maxS) s.scroll = maxS;
    if (maxS > 0) {
        const int sbW = S(8), trH = std::max(1, (int)rc.bottom - S(16));
        const int thH = std::max(S(32), trH * (int)rc.bottom / std::max(1, s.contentH));
        const int thY = S(8) + (trH - thH) * s.scroll / maxS;
        FillRoundRect(dc, {w - sbW - S(4), thY, w - S(4), thY + thH}, sbW, Ref(0x3E3E3E));
    }
}

// ---------------------------------------------------------------------------
// Input handlers

const Card* CardAt(int shelfIdx, int cardIdx) {
    if (!s_sp) return nullptr;
    if (shelfIdx == -1) return (cardIdx >= 0 && cardIdx < (int)s_sp->jumpCards.size()) ? &s_sp->jumpCards[cardIdx] : nullptr;
    if (shelfIdx >= 0 && shelfIdx < 8 && cardIdx >= 0 && cardIdx < (int)s_sp->shelfCards[shelfIdx].size())
        return &s_sp->shelfCards[shelfIdx][cardIdx];
    return nullptr;
}

void HandleViewClick(POINT pt) {
    SpotifyState& s = Sp();
    for (int i = (int)s.hits.size() - 1; i >= 0; --i) {
        const HitZone& hz = s.hits[i];
        if (!PtInRect(&hz.rc, pt)) continue;
        switch (hz.kind) {
            case HitZone::HomeFilter: s.homeFilter = hz.a; s.scroll = 0; RebuildHomeShelves(); InvalidateSpotify(); return;
            case HitZone::SearchTab: s.searchTab = hz.a; s.scroll = 0; InvalidateSpotify(); return;
            case HitZone::ShelfLeft: if (hz.a >= 0 && hz.a < 8) s.shelfOffset[hz.a] = std::max(0, s.shelfOffset[hz.a] - 3); InvalidateSpotify(); return;
            case HitZone::ShelfRight: if (hz.a >= 0 && hz.a < 8) s.shelfOffset[hz.a] += 3; InvalidateSpotify(); return;
            case HitZone::CardOpen: if (const Card* c = CardAt(hz.a, hz.b)) OpenCard(*c); return;
            case HitZone::CardPlay: if (const Card* c = CardAt(hz.a, hz.b)) PlayCardDirectly(*c); return;
            case HitZone::CardDownload:
                if (const Card* c = CardAt(hz.a, hz.b)) {
                    if (c->action == CardAction::Track) SpotifyQueueDownload(c->t, false);
                    else OpenCard(*c);
                }
                return;
            case HitZone::RowPlay: PlayFromPageTracks((size_t)hz.a, false); return;
            case HitZone::RowDownload:
                if (hz.a >= 0 && hz.a < (int)s.pageTracks.size() && !s.pageTracks[hz.a].owned)
                    SpotifyQueueDownload(s.pageTracks[hz.a].t, false);
                return;
            case HitZone::RowHeart:
                if (hz.a >= 0 && hz.a < (int)s.pageTracks.size()) {
                    TrackRow& r = s.pageTracks[hz.a];
                    if (r.localId != kNone && g_lib.Contains(r.localId)) { ToggleFavorites({r.localId}); RefreshPageOwnership(); InvalidateSpotify(); }
                    else SpotifyQueueDownload(r.t, true);
                }
                return;
            case HitZone::HeroPlay: PlayFromPageTracks(0, false); return;
            case HitZone::HeroShuffle: PlayFromPageTracks(0, true); return;
            case HitZone::HeroArtist:
                if (!s.heroArtistName.empty()) {
                    PageEntry p; p.kind = PageKind::Artist; p.artist = s.heroArtistName; p.title = s.heroArtistName;
                    NavigateTo(std::move(p));
                }
                return;
            case HitZone::HeroDownload:
                if (!s.loadedAlbumList.tracks.empty()) SpotifyQueueDownloadAlbum(s.loadedAlbumList);
                else {
                    std::vector<online::SearchTrack> toDl;
                    for (const TrackRow& r : s.pageTracks) if (!r.owned && !r.t.title.empty()) toDl.push_back(r.t);
                    if (!toDl.empty()) SpotifyQueueDownloadPlaylist(ToUtf8(s.heroTitle), toDl);
                }
                return;
            case HitZone::EnableOnline:
                if (const Tweak* t = FindTweak("online.search_music")) SetTweak(*t, 1);
                else { online::Config().searchMusic = true; SavePreferencesSoon(); }
                OnlineSearchSettingChanged();
                StartHomeFetch();
                InvalidateSpotify();
                return;
            case HitZone::DlCancelAll:
                if (s.dlCancel) s.dlCancel->Stop();
                { std::lock_guard lock(s.dlMx); s.dlPending.clear(); }
                for (auto& d : s.downloads) if (d.state == DlState::Queued || d.state == DlState::Downloading) { d.state = DlState::Failed; d.error = "cancelled"; }
                InvalidateSpotify();
                return;
            case HitZone::DlClearDone:
                s.downloads.erase(std::remove_if(s.downloads.begin(), s.downloads.end(),
                    [](const DownloadItem& d) { return d.state == DlState::Done || d.state == DlState::Failed; }), s.downloads.end());
                InvalidateSpotify();
                return;
            case HitZone::DlPlay:
                if (hz.a >= 0 && hz.a < (int)s.downloads.size() && s.downloads[hz.a].savedId != kNone && g_lib.Contains(s.downloads[hz.a].savedId))
                    PlayList({s.downloads[hz.a].savedId}, 0);
                return;
            case HitZone::DlRetry:
                if (hz.a >= 0 && hz.a < (int)s.downloads.size()) {
                    DownloadItem it = s.downloads[hz.a];
                    s.downloads.erase(s.downloads.begin() + hz.a);
                    if (!it.track.title.empty() && PushDownloadItem(it.track, it.albumKey, it.playlistTitle, it.favoriteOnFinish)) {
                        ShowMessage(L"Queued download: " + FromUtf8(it.track.title) + L"...");
                        KickDownloadWorker();
                    }
                    InvalidateSpotify();
                }
                return;
        }
    }
}

LRESULT CALLBACK SpotifyNavProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_ERASEBKGND) return 1;
    if (msg == WM_PAINT) { DoubleBufferedPaint(hwnd, PaintSpotifyNav); return 0; }
    if (!s_sp) return DefWindowProcW(hwnd, msg, wp, lp);
    if (msg == WM_MOUSEMOVE) {
        POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        int hit = -1;
        for (int i = 0; i < (int)s_sp->navHits.size(); ++i) if (PtInRect(&s_sp->navHits[i].rc, pt)) { hit = i; break; }
        if (hit != s_sp->navHover) { s_sp->navHover = hit; InvalidateRect(hwnd, nullptr, FALSE); }
        TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0}; TrackMouseEvent(&tme);
        return 0;
    }
    if (msg == WM_MOUSELEAVE) { s_sp->navHover = -1; InvalidateRect(hwnd, nullptr, FALSE); return 0; }
    if (msg == WM_MOUSEWHEEL) {
        RECT rc{}; GetClientRect(hwnd, &rc);
        int maxS = std::max(0, s_sp->navContentH - (int)rc.bottom);
        s_sp->navScroll = std::clamp(s_sp->navScroll - GET_WHEEL_DELTA_WPARAM(wp) / 2, 0, maxS);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    if (msg == WM_SETCURSOR && LOWORD(lp) == HTCLIENT && s_sp->navHover >= 0) { SetCursor(LoadCursorW(nullptr, IDC_HAND)); return TRUE; }
    if (msg == WM_LBUTTONDOWN) {
        POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        for (const NavHit& nh : s_sp->navHits) {
            if (!PtInRect(&nh.rc, pt)) continue;
            if (nh.kind == 6) { OnCommand(IDM_NEW_PL, 0, nullptr); InvalidateSpotify(); return 0; }
            if (nh.kind == 7) {
                s_sp->navFilter = (s_sp->navFilter == nh.index) ? 0 : nh.index;
                s_sp->navScroll = 0;
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            PageEntry p;
            if (nh.kind == 0) { p.kind = (PageKind)nh.index; if (p.kind == PageKind::Search) p.query = ToUtf8(WindowText(g.search)); }
            else if (nh.kind == 1) { p.kind = PageKind::Playlist; p.mix = MixPreset::Favorites; p.title = "Liked Songs"; }
            else if (nh.kind == 2) { p.kind = PageKind::Playlist; p.mix = (MixPreset)nh.index; p.title = ToUtf8(MixName(p.mix)); }
            else if (nh.kind == 3) { p.kind = PageKind::Playlist; p.playlistIndex = nh.index; }
            else if (nh.kind == 4 && nh.index >= 0 && nh.index < (int)s_sp->navAlbums.size()) { OpenCard(s_sp->navAlbums[nh.index]); return 0; }
            else if (nh.kind == 5 && nh.index >= 0 && nh.index < (int)s_sp->navArtists.size()) { OpenCard(s_sp->navArtists[nh.index]); return 0; }
            NavigateTo(std::move(p));
            return 0;
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT CALLBACK SpotifyViewProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_ERASEBKGND) return 1;
    if (msg == WM_PAINT) { DoubleBufferedPaint(hwnd, PaintSpotifyView); return 0; }
    if (!s_sp) return DefWindowProcW(hwnd, msg, wp, lp);
    if (msg == WM_MOUSEMOVE) {
        s_sp->mouse = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        if (!s_sp->trackingMouse) { TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0}; TrackMouseEvent(&tme); s_sp->trackingMouse = true; }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    if (msg == WM_MOUSELEAVE) { s_sp->trackingMouse = false; s_sp->mouse = {-1, -1}; InvalidateRect(hwnd, nullptr, FALSE); return 0; }
    if (msg == WM_MOUSEWHEEL) {
        RECT rc{}; GetClientRect(hwnd, &rc);
        s_sp->scroll = std::clamp(s_sp->scroll - GET_WHEEL_DELTA_WPARAM(wp) / 2, 0, std::max(0, s_sp->contentH - (int)rc.bottom));
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    if (msg == WM_LBUTTONDOWN) { SetFocus(hwnd); HandleViewClick({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}); return 0; }
    if (msg == WM_XBUTTONDOWN) {
        if (HIWORD(wp) == XBUTTON1) { NavigateBack(); return TRUE; }
        if (HIWORD(wp) == XBUTTON2) { NavigateForward(); return TRUE; }
    }
    if (msg == WM_SETCURSOR && LOWORD(lp) == HTCLIENT) {
        for (const HitZone& hz : s_sp->hits) if (PtInRect(&hz.rc, s_sp->mouse)) { SetCursor(LoadCursorW(nullptr, IDC_HAND)); return TRUE; }
    }
    if (msg == WM_KEYDOWN && wp == VK_BACK) { NavigateBack(); return 0; }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void EnsureWindows() {
    SpotifyState& s = Sp();
    if (!g.hwnd) return;
    if (!s.nav) {
        RegisterAppClass(kSpotifyNavClass, SpotifyNavProc, 0, false);
        s.nav = CreateWindowExW(0, kSpotifyNavClass, L"", WS_CHILD | WS_CLIPSIBLINGS, 0, 0, 0, 0, g.hwnd, nullptr, g.inst, nullptr);
    }
    if (!s.view) {
        RegisterAppClass(kSpotifyViewClass, SpotifyViewProc, 0, false);
        s.view = CreateWindowExW(0, kSpotifyViewClass, L"", WS_CHILD | WS_CLIPSIBLINGS | WS_TABSTOP, 0, 0, 0, 0, g.hwnd, nullptr, g.inst, nullptr);
    }
    if (!s.fontH1) EnsureSpotifyFonts();
}

void ApplySearchBoxFlat(bool flat) {
    if (!g.search || !s_sp) return;
    if (flat) {
        if (!s_sp->searchStyleSaved) {
            s_sp->savedSearchExStyle = GetWindowLongPtrW(g.search, GWL_EXSTYLE);
            s_sp->searchStyleSaved = true;
        }
        LONG_PTR ex = GetWindowLongPtrW(g.search, GWL_EXSTYLE);
        if (ex & WS_EX_CLIENTEDGE) {
            SetWindowLongPtrW(g.search, GWL_EXSTYLE, ex & ~(LONG_PTR)WS_EX_CLIENTEDGE);
            SetWindowPos(g.search, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
        }
    } else if (s_sp->searchStyleSaved) {
        SetWindowLongPtrW(g.search, GWL_EXSTYLE, s_sp->savedSearchExStyle);
        SetWindowPos(g.search, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
        s_sp->searchStyleSaved = false;
    }
}

}  // namespace

// ---------------------------------------------------------------------------
// Public API

bool SpotifyMode() {
    return g.themeMode == ThemeMode::Spotify && g.size == ViewSize::Normal &&
           !RadioActive() && !OnlineBrowseActive() && !ShelfActive();
}

void SpotifySync() {
    const bool on = SpotifyMode();
    if (!on && !s_sp) return;
    SpotifyState& s = Sp();
    if (on) EnsureWindows();
    if (s.nav) ShowWindow(s.nav, on ? SW_SHOWNA : SW_HIDE);
    if (!on) {
        if (s.view) ShowWindow(s.view, SW_HIDE);
        if (s.active) {
            ResetResolveContext();
            s.active = false;
            ApplySearchBoxFlat(false);
            SpotifyUnloadVisuals();
            UpdateSearchCue();
        }
        return;
    }
    if (!s.active) {
        s.active = true;
        if (!s.coverGen.Current()) s.coverGen.Next();
        ApplySearchBoxFlat(true);
        if (s.history.empty()) {
            PageEntry home; home.kind = PageKind::Home; home.title = "Home";
            s.history.push_back(std::move(home));
            s.histPos = 0;
        }
        RebuildHomeShelves();
        if (online::Config().searchMusic && !s.homeFetched && !s.homeLoading) StartHomeFetch();
        SendMessageW(g.search, EM_SETCUEBANNER, FALSE, (LPARAM)L"What do you want to play?");
    }
}

void LayoutSpotify(HDWP& dwp, RECT r) {
    SpotifyState& s = Sp();
    EnsureWindows();
    auto place = [&](HWND h, int x, int y, int w, int hgt) { Place(dwp, h, x, y, w, hgt); };
    auto show = [](HWND h, bool on) { if (h) ShowWindow(h, on ? SW_SHOWNA : SW_HIDE); };

    for (HWND h : {g.tabs, g.saveSearch, g.pointsChip, g.buttons[5], OnlineSearchWindow(), OnlineBrowseView(),
                   OnlineBrowseTab(), RadioTab(), ShelfTab()}) show(h, false);
    for (HWND b : g.fbButtons) show(b, false);
    for (HWND b : g.viewButtons) show(b, false);
    for (auto& pane : g.panes) show(pane.list, false);

    const int W = r.right - r.left, gap = S(8), topH = S(52), botH = S(84);
    const int railW = std::clamp(W / 5, S(240), S(286));
    s.topBar = {r.left, r.top, r.right, r.top + topH};
    s.bottomBar = {r.left, std::max<int>(s.topBar.bottom, r.bottom - botH), r.right, r.bottom};
    const int midTop = s.topBar.bottom, midBot = std::max<int>(midTop, s.bottomBar.top - gap);

    // Top bar: [<] [>]   [Home] [Search pill w/ icon + browse]   [Downloads]
    const int navSz = S(32), navY = s.topBar.top + (topH - navSz) / 2;
    s.btnBack = {r.left + S(14), navY, r.left + S(14) + navSz, navY + navSz};
    s.btnFwd = {s.btnBack.right + S(8), navY, s.btnBack.right + S(8) + navSz, navY + navSz};

    const int pillH = S(40), pillY = s.topBar.top + (topH - pillH) / 2;
    const int searchW = std::clamp(W / 3, S(260), S(470));
    const int searchX = std::max<int>(s.btnFwd.right + S(58), r.left + (W - searchW) / 2);
    s.btnHome = {searchX - pillH - S(8), pillY, searchX - S(8), pillY + pillH};
    s.searchFrame = {searchX, pillY, std::min<int>(r.right - S(124), searchX + searchW), pillY + pillH};
    s.btnBrowse = {s.searchFrame.right - S(42), s.searchFrame.top + S(4), s.searchFrame.right - S(6), s.searchFrame.bottom - S(4)};
    show(g.search, true);
    const int editH = S(20);
    place(g.search, s.searchFrame.left + S(38), s.searchFrame.top + (pillH - editH) / 2 + S(1),
          std::max(0, (int)(s.btnBrowse.left - s.searchFrame.left) - S(46)), editH);

    // Top-right: clean Downloads pill (zero Premium/Install bloat)
    const int dlW = S(104), dlH = S(32), dlY = s.topBar.top + (topH - dlH) / 2;
    s.btnDownloads = {r.right - S(14) - dlW, dlY, r.right - S(14), dlY + dlH};

    // Left rail + main rounded panel (plus optional Lyrics / Up Next right panel)
    s.railFrame = {r.left + gap, midTop, r.left + gap + railW, midBot};
    show(s.nav, true);
    place(s.nav, s.railFrame.left + S(4), s.railFrame.top + S(4),
          std::max(0, (int)(s.railFrame.right - s.railFrame.left) - S(8)),
          std::max(0, (int)(s.railFrame.bottom - s.railFrame.top) - S(8)));

    int mainLeft = s.railFrame.right + gap, mainRight = r.right - gap;
    HWND lyrics = GetDlgItem(g.hwnd, IDC_LYRICS);
    const bool showLyrics = LyricsPanelShown(), showUpNext = g.layout.upNext;
    const int sideW = (showLyrics || showUpNext) ? std::min(S(280), std::max(S(200), W / 4)) : 0;
    show(lyrics, showLyrics);
    show(UpNextPanel(), showUpNext);
    if (sideW > 0) {
        const int sx = mainRight - sideW, split = (showLyrics && showUpNext) ? (midTop + midBot) / 2 : midBot;
        if (showUpNext) place(UpNextPanel(), sx, midTop, sideW, split - midTop);
        if (showLyrics) place(lyrics, sx, showUpNext ? split + gap : midTop, sideW, midBot - (showUpNext ? split + gap : midTop));
        mainRight = sx - gap;
    }

    s.mainFrame = {mainLeft, midTop, std::max<int>(mainLeft, mainRight), midBot};
    const int ix = s.mainFrame.left + S(4), iy = s.mainFrame.top + S(4);
    const int iw = std::max(0, (int)(s.mainFrame.right - s.mainFrame.left) - S(8));
    const int ih = std::max(0, (int)(s.mainFrame.bottom - s.mainFrame.top) - S(8));
    const PageEntry* cur = CurrentPage();
    const PageKind pk = cur ? cur->kind : PageKind::Home;
    const bool native = IsNativeCanvasPage(pk);
    const bool useRadio = pk == PageKind::Radio && RadioActive();
    const bool useShelf = pk == PageKind::Shelf && ShelfActive();
    const bool useLib = (pk == PageKind::LibAlbums || pk == PageKind::LibArtists) && CanvasActive();
    const bool useList = pk == PageKind::LibTracks || ((pk == PageKind::LibAlbums || pk == PageKind::LibArtists) && !useLib);
    show(s.view, !native); show(RadioView(), useRadio); show(ShelfView(), useShelf); show(g.libView, useLib); show(g.list, useList);
    if (!native) place(s.view, ix, iy, iw, ih);
    else if (useRadio) place(RadioView(), ix, iy, iw, ih);
    else if (useShelf) place(ShelfView(), ix, iy, iw, ih);
    else if (useLib) place(g.libView, ix, iy, iw, ih);
    else if (useList) place(g.list, ix, iy, iw, ih);

    // Bottom player bar: [Art + Title/Artist + Heart] | [Transport + Horizontal Seek/Waveform] | [Lyrics + Queue + EQ + Volume]
    g.playerRect = s.bottomBar;
    const int artSz = S(56), artY = s.bottomBar.top + (botH - artSz) / 2;
    g.artRect = {r.left + S(14), artY, r.left + S(14) + artSz, artY + artSz};
    const int leftW = std::clamp(W / 4, S(200), S(310)), heartSz = S(28), tx = g.artRect.right + S(12);
    const int textR = std::max<int>(tx, r.left + leftW - heartSz - S(6));
    show(g.npTitle, true); show(g.npSub, true);
    place(g.npTitle, tx, artY + S(9), textR - tx, S(18));
    place(g.npSub, tx, artY + S(29), textR - tx, S(18));
    s.btnHeart = {textR + S(4), s.bottomBar.top + (botH - heartSz) / 2, textR + S(4) + heartSz, s.bottomBar.top + (botH + heartSz) / 2};

    const int volW = std::clamp(W / 10, S(86), S(116)), ry = s.bottomBar.top + (botH - S(22)) / 2;
    show(g.volume, true); show(g.speaker, true);
    place(g.volume, r.right - S(16) - volW, ry, volW, S(22));
    place(g.speaker, r.right - S(16) - volW - S(24), ry + S(2), S(20), S(18));
    const int qx = r.right - S(16) - volW - S(54);
    s.btnQueue = {qx, ry, qx + S(24), ry + S(22)};
    s.btnLyrics = {qx - S(28), ry, qx - S(4), ry + S(22)};
    s.btnEq = SpotifyShowCordinalUi() ? RECT{qx - S(60), ry, qx - S(32), ry + S(22)} : RECT{};

    const int rightAnchor = SpotifyShowCordinalUi() ? s.btnEq.left : s.btnLyrics.left;
    const int cL = std::max<int>(s.btnHeart.right + S(18), r.left + leftW + S(16));
    const int cR = std::min<int>(rightAnchor - S(18), r.right - leftW - S(16));
    const int cW = std::max(S(240), std::min(S(600), cR - cL));
    const int cX = cL + (cR - cL - cW) / 2;
    const int playSz = S(36), sideSz = S(30), btnGap = S(10);
    const int clusterW = 4 * sideSz + playSz + 4 * btnGap;
    int bx = cX + (cW - clusterW) / 2;
    const int by = s.bottomBar.top + S(8);
    static constexpr int kOrder[5] = {3, 0, 1, 2, 4};
    for (int i = 0; i < 5; ++i) {
        const int sz = (i == 2) ? playSz : sideSz;
        const int yOff = (playSz - sz) / 2;
        show(g.buttons[kOrder[i]], true);
        place(g.buttons[kOrder[i]], bx, by + yOff, sz, sz);
        bx += sz + btnGap;
    }
    const int timeW = S(42), sy = by + playSz + S(6), seekH = std::max(S(20), (int)s.bottomBar.bottom - sy - S(10));
    show(g.elapsed, true); show(g.time, true); show(g.seek, true);
    place(g.elapsed, cX, sy + (seekH - S(16)) / 2, timeW, S(16));
    place(g.time, cX + cW - timeW, sy + (seekH - S(16)) / 2, timeW, S(16));
    place(g.seek, cX + timeW + S(8), sy, std::max(0, cW - 2 * timeW - S(16)), seekH);
}

void PaintSpotifyChrome(HDC dc) {
    if (!s_sp) return;
    SpotifyState& s = *s_sp;
    SetBkMode(dc, TRANSPARENT);

    // Clean borderless rounded #121212 panels on #000000 shell (exact Spotify look)
    FillRoundRect(dc, s.railFrame, S(12), Ref(P().bg));
    FillRoundRect(dc, s.mainFrame, S(12), Ref(P().bg));

    // Rounded search pill with magnifying glass + browse icon
    const bool searchFocused = GetFocus() == g.search;
    FillRoundRect(dc, s.searchFrame, s.searchFrame.bottom - s.searchFrame.top, Ref(P().surface2),
                  searchFocused ? Ref(P().text) : Ref(0x2E2E2E));
    DrawMagnifierIcon(dc, {s.searchFrame.left + S(12), s.searchFrame.top + S(10),
                           s.searchFrame.left + S(32), s.searchFrame.bottom - S(10)},
                      searchFocused ? Ref(P().text) : Ref(P().sub));
    FillSolid(dc, {s.btnBrowse.left - S(4), s.searchFrame.top + S(9),
                   s.btnBrowse.left - S(3), s.searchFrame.bottom - S(9)}, Ref(0x383838));
    DrawTxt(dc, L"\x25A6", s.btnBrowse, DT_CENTER, s.hoverChrome == 7 ? P().text : P().sub, g.fontBold);

    // Top-bar circular Back, Forward, Home buttons (smooth antialiased circles)
    const PageEntry* cur = CurrentPage();
    const bool onHome = cur && cur->kind == PageKind::Home;
    FillAACircle(dc, s.btnBack, s.hoverChrome == 1 && SpotifyCanGoBack() ? P().hover : P().surface2, P().surface);
    DrawTxt(dc, L"\x2039", s.btnBack, DT_CENTER, SpotifyCanGoBack() ? P().text : P().faint, s.fontH2 ? s.fontH2 : g.fontBold);
    FillAACircle(dc, s.btnFwd, s.hoverChrome == 2 && SpotifyCanGoForward() ? P().hover : P().surface2, P().surface);
    DrawTxt(dc, L"\x203A", s.btnFwd, DT_CENTER, SpotifyCanGoForward() ? P().text : P().faint, s.fontH2 ? s.fontH2 : g.fontBold);
    FillAACircle(dc, s.btnHome, onHome ? 0x282828 : s.hoverChrome == 3 ? 0x262626 : P().surface2, P().surface);
    DrawTxt(dc, L"\x2302", s.btnHome, DT_CENTER, onHome ? P().text : P().sub, s.fontH2 ? s.fontH2 : g.fontBold);

    // Top-right Downloads pill
    const int dlCount = ActiveDownloadCount();
    const bool onDl = cur && cur->kind == PageKind::Downloads;
    FillRoundRect(dc, s.btnDownloads, s.btnDownloads.bottom - s.btnDownloads.top,
                  Ref(onDl ? P().text : dlCount > 0 ? P().accent : s.hoverChrome == 8 ? 0x2A2A2A : P().surface2));
    std::wstring dlTxt = dlCount > 0 ? (L"\x2193 " + std::to_wstring(dlCount) + L" saving") : L"\x2193 Downloads";
    DrawTxt(dc, dlTxt.c_str(), s.btnDownloads, DT_CENTER,
            (onDl || dlCount > 0) ? P().surface : P().text, g.fontBold);

    // Bottom bar Heart / Lyrics / Queue / EQ icons
    const bool has = g.playing != kNone && g_lib.Contains(g.playing);
    const bool fav = has && g_lib.Favorite(g.playing), prev = has && DiscoverIsPreview(g.playing);
    DrawTxt(dc, fav ? L"\x2665" : L"\x2661", s.btnHeart, DT_CENTER,
            fav ? P().accent : prev ? P().amber : s.hoverChrome == 4 ? P().text : P().sub, s.fontH2 ? s.fontH2 : g.fontBold);
    if (SpotifyShowCordinalUi() && !IsRectEmpty(&s.btnEq))
        DrawTxt(dc, L"EQ", s.btnEq, DT_CENTER, g.eq.enabled ? P().accent : s.hoverChrome == 9 ? P().text : P().sub,
                s.fontSmall ? s.fontSmall : g.fontBold);
    DrawTxt(dc, L"\x266A", s.btnLyrics, DT_CENTER, LyricsPanelShown() ? P().accent : s.hoverChrome == 5 ? P().text : P().sub, g.fontBold);
    DrawTxt(dc, L"\x2261", s.btnQueue, DT_CENTER, g.layout.upNext ? P().accent : s.hoverChrome == 6 ? P().text : P().sub, g.fontBold);
}

int ChromeHitId(POINT pt) {
    if (!s_sp) return 0;
    const RECT* rects[9] = {&s_sp->btnBack, &s_sp->btnFwd, &s_sp->btnHome, &s_sp->btnHeart, &s_sp->btnLyrics,
                            &s_sp->btnQueue, &s_sp->btnBrowse, &s_sp->btnDownloads, &s_sp->btnEq};
    for (int i = 0; i < 9; ++i) if (PtInRect(rects[i], pt)) return i + 1;
    return 0;
}

bool SpotifyChromeMouse(UINT msg, POINT pt) {
    if (!SpotifyMode() || !s_sp) return false;
    int h = ChromeHitId(pt);
    if (msg == WM_MOUSEMOVE) {
        if (h != s_sp->hoverChrome) { s_sp->hoverChrome = h; InvalidateRect(g.hwnd, nullptr, FALSE); }
        return false;
    }
    if (msg == WM_LBUTTONDOWN) {
        if (!h && PtInRect(&s_sp->searchFrame, pt)) { SetFocus(g.search); return true; }
        if (!h) return false;
        if (h == 1) NavigateBack();
        else if (h == 2) NavigateForward();
        else if (h == 3) { PageEntry p; p.kind = PageKind::Home; p.title = "Home"; NavigateTo(std::move(p)); }
        else if (h == 4) SpotifyTogglePlayingHeart();
        else if (h == 5) { ToggleLyricsPanel(); Layout(); }
        else if (h == 6) { g.layout.upNext = !g.layout.upNext; Layout(); }
        else if (h == 7) { PageEntry p; p.kind = PageKind::Search; p.title = "Browse"; NavigateTo(std::move(p)); }
        else if (h == 8) { PageEntry p; p.kind = PageKind::Downloads; p.title = "Downloads"; NavigateTo(std::move(p)); }
        else if (h == 9) OnCommand(IDM_EQUALIZER, 0, nullptr);
        return true;
    }
    return false;
}

bool SpotifyChromeSetCursor(POINT pt) {
    if (!SpotifyMode() || !ChromeHitId(pt)) return false;
    SetCursor(LoadCursorW(nullptr, IDC_HAND));
    return true;
}

void SpotifyTheme() { SpotifySync(); if (!s_sp) return; if (SpotifyMode()) EnsureSpotifyFonts(); InvalidateSpotify(); }
void SpotifyFonts() { if (!s_sp) return; EnsureSpotifyFonts(); InvalidateSpotify(); }
void SpotifyUnloadVisuals() {
    if (!s_sp) return;
    CancelCoverWorkers();
    s_sp->covers.clear(); s_sp->covers.shrink_to_fit(); s_sp->coverLocalPaths.clear();
}
void SpotifyTrimMemory() { SpotifyUnloadVisuals(); }
void SpotifySearchChanged() { if (SpotifyMode()) SetTimer(g.hwnd, kSpotifySearchTimer, 220, nullptr); }

void SpotifySearchTimer() {
    KillTimer(g.hwnd, kSpotifySearchTimer);
    if (!SpotifyMode()) return;
    PageEntry p; p.kind = PageKind::Search; p.query = ToUtf8(WindowText(g.search)); p.title = "Search";
    const PageEntry* cur = CurrentPage();
    if (cur && cur->kind == PageKind::Search) { s_sp->history[s_sp->histPos] = p; LoadPage(s_sp->history[s_sp->histPos]); }
    else NavigateTo(std::move(p));
}

bool SpotifyHandleKey(UINT vk, bool alt) {
    if (!SpotifyMode() || !alt) return false;
    if (vk == VK_LEFT) { NavigateBack(); return true; }
    if (vk == VK_RIGHT) { NavigateForward(); return true; }
    return false;
}

void SpotifyOpenPlayingAlbum() {
    if (!SpotifyMode() || g.playing == kNone || !g_lib.Contains(g.playing)) return;
    const Track& t = g_lib[g.playing];
    if (!t.album) { RevealPlayingTrack(); return; }
    PageEntry p; p.kind = PageKind::Album; p.artist = TrackAlbumArtist(t); p.album = std::string(g_lib.View(t.album));
    p.title = p.album; if (!HasOwnedAlbum(p.artist, p.album)) p.flags = 1;
    NavigateTo(std::move(p));
}

void SpotifyOpenPlayingArtist() {
    if (!SpotifyMode() || g.playing == kNone || !g_lib.Contains(g.playing)) return;
    std::string art = TrackAlbumArtist(g_lib[g.playing]);
    if (art.empty()) return;
    PageEntry p; p.kind = PageKind::Artist; p.artist = art; p.title = art;
    NavigateTo(std::move(p));
}

void SpotifyTogglePlayingHeart() {
    if (g.playing == kNone || !g_lib.Contains(g.playing)) return;
    ToggleFavorites({g.playing});
    if (s_sp) { RefreshPageOwnership(); InvalidateSpotify(); }
}

bool SpotifyShowCordinalUi() {
    if (!s_cordinalUiLoaded) {
        s_showCordinalUi = IniInt(L"Spotify", L"ShowCordinalUi", 0) != 0;
        s_cordinalUiLoaded = true;
    }
    return s_showCordinalUi;
}

void SetSpotifyShowCordinalUi(bool on) {
    s_cordinalUiLoaded = true;
    if (s_showCordinalUi == on) return;
    s_showCordinalUi = on;
    IniWrite(L"Spotify", L"ShowCordinalUi", on ? L"1" : L"0");
    if (s_sp && !on) {
        // Leaving cordinal UI details returns from native Tracks/Radio/Shelf views to Spotify Home.
        const PageEntry* cur = CurrentPage();
        if (cur && IsNativeCanvasPage(cur->kind)) {
            PageEntry p; p.kind = PageKind::Home; p.title = "Home";
            NavigateTo(std::move(p));
        }
    }
    if (g.hwnd && SpotifyMode()) {
        Layout();
        InvalidateRect(g.seek, nullptr, TRUE);
        InvalidateRect(g.volume, nullptr, TRUE);
        InvalidateSpotify();
    }
}

void SpotifyTrackStarted() {
    if (!s_sp) return;
    if (g.playing != kNone && g.playing == s_sp->preResolvedTrackId && s_sp->preResolvedIdx < s_sp->playContext.size()) {
        s_sp->playContextIdx = s_sp->preResolvedIdx;
        s_sp->preResolvedTrackId = kNone;
        s_sp->preResolvedIdx = SIZE_MAX;
        if (s_sp->playContextIdx + 1 < s_sp->playContext.size())
            StartResolveWorker(s_sp->playContext[s_sp->playContextIdx + 1], true, s_sp->playContextIdx + 1);
    }
    InvalidateSpotify();
}

void SpotifyNotifyTrackSaved(TrackId) { if (s_sp) { RefreshPageOwnership(); InvalidateSpotify(); } }

void SpotifyOnlineChanged() {
    if (!s_sp) return;
    SpotifyState& s = *s_sp;
    s.homeFetched = false;
    if (!online::Config().searchMusic) {
        if (s.homeCancel) s.homeCancel->Stop();
        s.homeGen.Next();
        s.homeLoading = false;
        s.homeFeed = online::HomeFeed{};
    }
    const PageEntry* cur = CurrentPage();
    if (s.view && cur && cur->kind == PageKind::Home) {
        RebuildHomeShelves();
        if (online::Config().searchMusic && !s.homeFetched && !s.homeLoading) StartHomeFetch();
        InvalidateSpotify();
    }
}

bool PushDownloadItem(online::SearchTrack tr, std::string albKey, std::string plTitle, bool fav) {
    SpotifyState& s = Sp();
    const std::string tk = TrackKey(tr);
    for (DownloadItem& d : s.downloads)
        if (TrackKey(d.track) == tk && (d.state == DlState::Queued || d.state == DlState::Downloading)) {
            if (fav) d.favoriteOnFinish = true;
            return false;
        }
    DownloadItem item;
    item.id = s.nextDlId++;
    item.track = std::move(tr);
    item.albumKey = std::move(albKey);
    item.playlistTitle = std::move(plTitle);
    item.favoriteOnFinish = fav;
    s.downloads.push_back(item);
    { std::lock_guard lock(s.dlMx); s.dlPending.push_back(std::move(item)); }
    return true;
}

void SpotifyQueueDownload(const online::SearchTrack& track, bool favoriteOnFinish) {
    if (track.title.empty()) return;
    if (!PushDownloadItem(track, track.album.empty() ? "" : MakeAlbumKey(track.artist, track.album), "", favoriteOnFinish)) {
        InvalidateSpotify();
        return;
    }
    ShowMessage((favoriteOnFinish ? L"Saving and hearting " : L"Queued download: ") + FromUtf8(track.title) + L"...");
    KickDownloadWorker();
    InvalidateSpotify();
}

void SpotifyQueueDownloadAlbum(const WebFetchTrackList& list) {
    if (list.tracks.empty()) return;
    int added = 0;
    const std::string ak = MakeAlbumKey(list.albumArtist, list.title);
    for (const WebTrack& wt : list.tracks) {
        if (FindOwnedTrack(wt.artist, wt.title) != kNone) continue;
        online::SearchTrack st;
        st.source = wt.site.empty() ? "deezer" : wt.site; st.id = wt.id; st.title = wt.title;
        st.artist = wt.artist.empty() ? list.albumArtist : wt.artist;
        st.album = wt.album.empty() ? list.title : wt.album;
        st.artworkUrl = wt.artworkUrl; st.durationSec = wt.durationSec;
        st.trackNo = wt.trackNo; st.trackTotal = wt.trackTotal; st.discNo = wt.discNo; st.discTotal = wt.discTotal;
        if (PushDownloadItem(std::move(st), ak, "", false)) ++added;
    }
    if (added > 0) {
        ShowMessage(L"Downloading " + std::to_wstring(added) + L" tracks from \"" + FromUtf8(list.title) + L"\"...");
        KickDownloadWorker();
        InvalidateSpotify();
    }
}

void SpotifyQueueDownloadPlaylist(const std::string& title, const std::vector<online::SearchTrack>& tracks) {
    int added = 0;
    for (const auto& t : tracks) {
        if (FindOwnedTrack(t.artist, t.title) != kNone) continue;
        if (PushDownloadItem(t, "", title, false)) ++added;
    }
    if (added > 0) {
        ShowMessage(L"Saving " + std::to_wstring(added) + L" songs from \"" + FromUtf8(title) + L"\"...");
        KickDownloadWorker();
        InvalidateSpotify();
    }
}

void OnSpotifyMessage(WPARAM, LPARAM lp) {
    std::unique_ptr<SpotifyMsg> m(reinterpret_cast<SpotifyMsg*>(lp));
    if (!m) return;
    if (!s_sp || s_sp->shuttingDown) {
        if (!m->dir.empty()) DiscoverRemoveTree(m->dir);
        return;
    }
    SpotifyState& s = *s_sp;
    switch (m->kind) {
        case JobKind::Cover:
            if (m->slot < kCoverWorkers) s.coverSlots[m->slot].inFlightKey.clear();
            if (!s.active || !s.coverGen.Accepts(m->gen)) return;
            if (s.covers.size() >= kMaxCovers) {
                size_t old = 0;
                for (size_t i = 1; i < s.covers.size(); ++i) if (s.covers[i].used < s.covers[old].used) old = i;
                s.covers.erase(s.covers.begin() + old);
            }
            s.covers.push_back({std::move(m->key), std::move(m->img), m->hue, ++s.coverTick, !m->ok});
            InvalidateSpotify();
            KickCoverWorkers();
            return;
        case JobKind::Home:
            if (!s.homeGen.Accepts(m->gen)) return;
            s.homeLoading = false; s.homeFetched = true; s.homeFeed = std::move(m->home);
            if (CurrentPage() && CurrentPage()->kind == PageKind::Home) RebuildHomeShelves();
            InvalidateSpotify();
            return;
        case JobKind::Album:
            if (!s.pageGen.Accepts(m->gen)) return;
            s.pageLoading = false;
            if (!m->ok || m->albumList.tracks.empty()) { s.pageError = FromUtf8(m->error.empty() ? "Couldn't load album." : m->error); }
            else {
                s.loadedAlbumList = std::move(m->albumList);
                s.heroTitle = FromUtf8(s.loadedAlbumList.title);
                s.heroSub = FromUtf8(s.loadedAlbumList.albumArtist);
                s.heroArtistName = s.loadedAlbumList.albumArtist;
                unsigned totalSec = 0; s.pageTracks.clear();
                for (size_t i = 0; i < s.loadedAlbumList.tracks.size(); ++i) {
                    const WebTrack& wt = s.loadedAlbumList.tracks[i];
                    TrackRow r;
                    r.t.source = wt.site.empty() ? "deezer" : wt.site; r.t.id = wt.id; r.t.title = wt.title;
                    r.t.artist = wt.artist.empty() ? s.loadedAlbumList.albumArtist : wt.artist;
                    r.t.album = s.loadedAlbumList.title; r.t.artworkUrl = wt.artworkUrl; r.t.durationSec = wt.durationSec;
                    r.t.trackNo = wt.trackNo; r.t.trackTotal = wt.trackTotal; r.t.discNo = wt.discNo; r.t.discTotal = wt.discTotal;
                    r.trackNo = wt.trackNo ? wt.trackNo : (unsigned)(i + 1);
                    totalSec += wt.durationSec;
                    if (s.heroCoverKey.empty() && !wt.artworkUrl.empty()) s.heroCoverKey = "url:" + wt.artworkUrl;
                    s.pageTracks.push_back(std::move(r));
                }
                RefreshPageOwnership();
                s.heroMeta = (s.loadedAlbumList.date.size() >= 4 ? FromUtf8(s.loadedAlbumList.date.substr(0, 4)) + L" \x2022 " : L"") +
                             std::to_wstring(s.pageTracks.size()) + L" songs \x2022 " + FormatSec(totalSec);
            }
            InvalidateSpotify();
            return;
        case JobKind::Artist:
            if (!s.pageGen.Accepts(m->gen)) return;
            s.pageLoading = false;
            if (m->ok) {
                if (!m->artist.name.empty()) { s.heroTitle = FromUtf8(m->artist.name); s.heroArtistName = m->artist.name; }
                if (!m->artist.pictureUrl.empty()) s.heroCoverKey = "url:" + m->artist.pictureUrl;
                for (const auto& t : m->artist.topTracks) {
                    bool dup = false;
                    for (const TrackRow& ex : s.pageTracks) if (SameLoose(ex.t.title, t.title)) { dup = true; break; }
                    if (dup || s.pageTracks.size() >= 10) continue;
                    TrackRow r; r.t = t; r.trackNo = (unsigned)(s.pageTracks.size() + 1);
                    s.pageTracks.push_back(std::move(r));
                }
                RefreshPageOwnership();
                for (const auto& a : m->artist.albums) {
                    bool dup = false;
                    for (const Card& ex : s.shelfCards[0]) if (SameLoose(ex.t.title, a.title)) { dup = true; break; }
                    if (!dup) PushTrackCard(s.shelfCards[0], a, CardAction::OnlineAlbum, HasOwnedAlbum(a.artist, a.title));
                }
                s.shelfCards[1].clear();
                for (const auto& rel : m->artist.related) {
                    online::SearchTrack st; st.source = "deezer"; st.title = rel.name; st.artist = "Artist";
                    st.albumId = rel.id; st.artworkUrl = rel.pictureUrl;
                    PushTrackCard(s.shelfCards[1], st, CardAction::Artist, false, true);
                }
            }
            InvalidateSpotify();
            return;
        case JobKind::Playlist:
        case JobKind::Genre:
            if (!s.pageGen.Accepts(m->gen)) return;
            s.pageLoading = false;
            if (!m->ok || m->playlist.tracks.empty()) s.pageError = FromUtf8(m->error.empty() ? "Couldn't load playlist." : m->error);
            else {
                if (!m->playlist.title.empty()) s.heroTitle = FromUtf8(m->playlist.title);
                if (!m->playlist.creator.empty()) s.heroSub = L"By " + FromUtf8(m->playlist.creator);
                if (!m->playlist.coverUrl.empty()) s.heroCoverKey = "url:" + m->playlist.coverUrl;
                unsigned totalSec = 0; s.pageTracks.clear();
                for (size_t i = 0; i < m->playlist.tracks.size(); ++i) {
                    TrackRow r; r.t = m->playlist.tracks[i]; r.trackNo = (unsigned)(i + 1);
                    if (!r.t.trackNo) r.t.trackNo = r.trackNo;
                    if (!r.t.trackTotal) r.t.trackTotal = (unsigned)m->playlist.tracks.size();
                    totalSec += r.t.durationSec;
                    s.pageTracks.push_back(std::move(r));
                }
                RefreshPageOwnership();
                s.heroMeta = std::to_wstring(s.pageTracks.size()) + L" songs \x2022 " + FormatSec(totalSec);
            }
            InvalidateSpotify();
            return;
        case JobKind::Search:
            if (!s.pageGen.Accepts(m->gen)) return;
            s.pageLoading = false;
            for (const auto& t : m->search.tracks) {
                if (t.isAlbum) PushTrackCard(s.shelfCards[0], t, CardAction::OnlineAlbum, HasOwnedAlbum(t.artist, t.title));
                else if (FindOwnedTrack(t.artist, t.title) == kNone) {
                    TrackRow r; r.t = t; r.trackNo = (unsigned)(s.pageTracks.size() + 1);
                    s.pageTracks.push_back(std::move(r));
                }
            }
            for (const auto& a : m->searchArtists) {
                online::SearchTrack st; st.source = "deezer"; st.title = a.name; st.artist = "Artist";
                st.albumId = a.id; st.artworkUrl = a.pictureUrl;
                PushTrackCard(s.shelfCards[1], st, CardAction::Artist, false, true);
            }
            for (const auto& pl : m->searchPlaylists) {
                online::SearchTrack st; st.source = "deezer"; st.title = pl.title;
                st.artist = pl.creator.empty() ? "Playlist" : pl.creator;
                st.albumId = pl.id; st.artworkUrl = pl.coverUrl;
                PushTrackCard(s.shelfCards[2], st, CardAction::OnlinePlaylist);
            }
            RefreshPageOwnership();
            InvalidateSpotify();
            return;
        case JobKind::Play:
        case JobKind::PreResolve: {
            const bool isPre = m->kind == JobKind::PreResolve;
            if (!(isPre ? s.preGen : s.playGen).Accepts(m->gen)) {
                if (!m->dir.empty()) DiscoverRemoveTree(m->dir);
                return;
            }
            if (!m->ok) {
                if (!m->dir.empty()) DiscoverRemoveTree(m->dir);
                if (!isPre) ShowMessage(L"Couldn't play song: " + FromUtf8(m->error));
                return;
            }
            const TrackId id = DiscoverAddTrack(m->file, m->resolved, false, m->dir);
            if (id == kInvalidTrack) return;
            if (isPre) {
                if (m->ctxIdx >= s.playContext.size() || TrackKey(s.playContext[m->ctxIdx]) != m->trackKey) {
                    if (!m->dir.empty()) DiscoverRemoveTree(m->dir);
                    return;
                }
                s.preResolvedTrackId = id; s.preResolvedIdx = m->ctxIdx;
                if (g.queue.empty() || g.queue.front() != id) QueueTracks({id}, true);
                RefreshNext();
            } else {
                if (RadioPlaying()) RadioCancelPlayback();
                const bool playing = g.playing != kNone || RadioPlaying();
                QueueTracks({id}, true);
                if (playing) Next();
                s.playContextIdx = m->ctxIdx;
                if (m->ctxIdx + 1 < s.playContext.size()) StartResolveWorker(s.playContext[m->ctxIdx + 1], true, m->ctxIdx + 1);
            }
            InvalidateSpotify();
            return;
        }
        case JobKind::Download:
            for (DownloadItem& d : s.downloads) {
                if (d.id != m->dlId) continue;
                d.state = m->dlState; d.percent = m->dlPercent;
                if (m->dlState == DlState::Failed) d.error = m->error;
                if (m->dlState == DlState::Done && !m->file.empty()) {
                    TrackId saved = DiscoverAddTrack(m->file, m->resolved, true, L"");
                    d.savedId = saved;
                    if (saved == kInvalidTrack) {
                        d.state = DlState::Failed;
                        d.percent = -1;
                        d.error = "the file could not be added to the library";
                    }
                    if (saved != kInvalidTrack && d.favoriteOnFinish) { g_lib.SetFavorite(saved, true); g_lib.Touch(); g.dirty = true; }
                    if (saved != kInvalidTrack && !d.playlistTitle.empty()) {
                        std::wstring wpl = FromUtf8(d.playlistTitle);
                        int found = -1;
                        for (int pi = 1; pi < (int)g.playlists.size(); ++pi)
                            if (g.playlists[pi].kind == PlaylistKind::Static && g.playlists[pi].name == wpl) { found = pi; break; }
                        if (found < 0) { NewPlaylist(wpl); found = g.active; }
                        if (found >= 0 && found < (int)g.playlists.size()) {
                            auto& items = g.playlists[found].items;
                            if (std::find(items.begin(), items.end(), saved) == items.end()) { items.push_back(saved); g.dirty = true; }
                        }
                    }
                    RefreshPageOwnership();
                }
                break;
            }
            if (m->dlState == DlState::Done || m->dlState == DlState::Failed) KickDownloadWorker();
            InvalidateSpotify();
            return;
    }
}

void StopSpotify() {
    if (!s_sp) return;
    s_sp->shuttingDown = true;
    ApplySearchBoxFlat(false);
    KillTimer(g.hwnd, kSpotifySearchTimer);
    for (CoverSlot& sl : s_sp->coverSlots)
        if (sl.cancel) sl.cancel->Stop();
    for (auto* c : {&s_sp->homeCancel, &s_sp->pageCancel, &s_sp->playCancel, &s_sp->preCancel, &s_sp->dlCancel})
        if (*c) (*c)->Stop();
    for (CoverSlot& sl : s_sp->coverSlots)
        if (sl.worker.joinable()) sl.worker.join();
    for (std::thread* t : {&s_sp->homeWorker, &s_sp->pageWorker, &s_sp->playWorker, &s_sp->preWorker, &s_sp->dlWorker})
        if (t->joinable()) t->join();
    if (g.hwnd) {
        MSG pending{};
        while (PeekMessageW(&pending, g.hwnd, WM_APP_SPOTIFY, WM_APP_SPOTIFY, PM_REMOVE)) {
            auto* m = reinterpret_cast<SpotifyMsg*>(pending.lParam);
            if (m && !m->dir.empty()) DiscoverRemoveTree(m->dir);
            delete m;
        }
    }
    for (HFONT* f : {&s_sp->fontH1, &s_sp->fontH2, &s_sp->fontCard, &s_sp->fontSmall}) if (*f) DeleteObject(*f);
    if (s_sp->nav) DestroyWindow(s_sp->nav);
    if (s_sp->view) DestroyWindow(s_sp->view);
    delete s_sp;
    s_sp = nullptr;
}

size_t SpotifyCoverCacheSize() { return s_sp ? s_sp->covers.size() : 0; }
int SpotifyActivePageKind() { return CurrentPage() ? (int)CurrentPage()->kind : -1; }
bool SpotifyCanGoBack() { return s_sp && s_sp->histPos > 0; }
bool SpotifyCanGoForward() { return s_sp && s_sp->histPos >= 0 && s_sp->histPos + 1 < (int)s_sp->history.size(); }
void SpotifyTestGoBack() { NavigateBack(); }
void SpotifyTestGoForward() { NavigateForward(); }
void SpotifyTestOpenAlbum(const std::string& artist, const std::string& album) {
    PageEntry p; p.kind = PageKind::Album; p.artist = artist; p.album = album; p.title = album;
    NavigateTo(std::move(p));
}
void SpotifyTestOpenArtist(const std::string& artist) {
    PageEntry p; p.kind = PageKind::Artist; p.artist = artist; p.title = artist;
    NavigateTo(std::move(p));
}
void SpotifyTestSetCover(const std::string& url) {
    SpotifyState& s = Sp();
    ArtImage img; img.width = 4; img.height = 4; img.pixels.assign(16, 0x001DB954u);
    s.covers.push_back({url, std::move(img), 140.0, ++s.coverTick, false});
}

}  // namespace app
