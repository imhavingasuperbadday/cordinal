// Spotify-style stream-and-download theme (app_spotify.h): left "Your Library" rail, top
// Home/Search/Downloads bar, scrollable Home canvas with atmospheric gradient, filter pills,
// 2x4 Jump back in cards, and floating borderless cover shelves, plus in-place Album / Artist /
// Playlist / Search / Downloads pages with Back/Forward history, background next-track
// pre-resolving, Heart-to-own previews, and inline download progress rings.
#include "app.h"
#include "app_shelf.h"
#include "app_search_online.h"
#include "app_discover.h"
#include "app_spotify.h"

#include "metadata_fetch.h"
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
constexpr size_t kMaxCovers = 192;
constexpr size_t kCoverWorkers = 8;
constexpr size_t kMaxHistory = 32;
constexpr ULONGLONG kHomeCacheTtlMs = 15ull * 60ull * 1000ull;

enum class JobKind : uint8_t { Cover, Home, Album, Artist, Playlist, Genre, Search, Play, PreResolve, Download };

enum class PageKind : int {
    Home = 0, Search, Album, Artist, Playlist, Downloads,
    LibTracks, LibAlbums, LibArtists, Radio, Shelf,
};

enum class CardAction : uint8_t {
    LocalAlbum, OnlineAlbum, Artist, LocalPlaylist, Mix, OnlinePlaylist, DiscoverWeekly, DailyMix, GenreChip, Track,
};

struct Card {
    online::SearchTrack t;
    CardAction action = CardAction::LocalAlbum;
    TrackId coverTrack = kNone;
    TrackId collage[4] = {kNone, kNone, kNone, kNone};
    int playlistIndex = -1;
    MixPreset mix = MixPreset::Favorites;
    bool owned = false;
    bool circular = false;
    bool likedStyle = false;
    bool editorialBadge = false;
    bool isGenre = false;
    Rgb tint = kNoRgb;
};

struct TrackRow {
    online::SearchTrack t;
    TrackId localId = kNone;
    unsigned trackNo = 0;
    int origIndex = -1;  // index in static playlist items (for remove/reorder)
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
    uint8_t flags = 0;  // 1=online, 2=discoverWeekly, 4=genre, 8=dailyMix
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
        RowPlay, RowDownload, RowHeart, RowArtist, RowAlbum, RowMore,
        HeroPlay, HeroDownload, HeroShuffle, HeroArtist, HeroMore, HeroArtistInfo, HeroFilter, HeroRefreshHome,
        SortHeader, RecAdd, RecPlay, RecRefresh,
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
    online::ArtistInfo artistBio;
    bool hasArtistBio = false;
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
    std::wstring localPath, root, dataDir, cacheDir;
    online::SearchTrack track;
    online::HomeTaste taste;
    import::OwnedIndex owned;
};

struct SpotifyState {
    HWND nav = nullptr, view = nullptr;
    HWND filterEdit = nullptr, renameEdit = nullptr;
    bool active = false, shuttingDown = false, trackingMouse = false;
    bool searchStyleSaved = false;
    LONG_PTR savedSearchExStyle = 0;
    HFONT fontH1 = nullptr, fontH2 = nullptr, fontCard = nullptr, fontSmall = nullptr, fontGenre = nullptr;

    RECT topBar{}, railFrame{}, mainFrame{}, bottomBar{}, upNextFrame{}, lyricsFrame{};
    RECT btnBack{}, btnFwd{}, btnHome{}, searchFrame{}, btnBrowse{}, btnDownloads{}, btnEq{};
    RECT btnHeart{}, btnLyrics{}, btnQueue{};
    int hoverChrome = 0;  // 1=back, 2=fwd, 3=home, 4=heart, 5=lyrics, 6=queue, 7=browse, 8=downloads, 9=eq

    std::vector<PageEntry> history;
    int histPos = -1, navScroll = 0, navContentH = 0, navHover = -1, navFilter = 0;  // 0=All, 1=Playlists, 2=Artists, 3=Albums
    std::vector<NavHit> navHits;
    std::vector<Card> navAlbums;
    std::vector<Card> navArtists;
    std::vector<std::wstring> pinnedPlaylists;
    bool pinnedLoaded = false;

    int scroll = 0, contentH = 0;
    POINT mouse{-1, -1};
    std::vector<HitZone> hits;

    int homeFilter = 0, searchTab = 0;
    bool homeLoading = false, homeFetched = false;
    ULONGLONG homeFetchedAt = 0;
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
    TrackId heroCollage[4] = {kNone, kNone, kNone, kNone};
    double heroHue = -1;
    online::ArtistInfo artistBio;
    bool hasArtistBio = false;
    std::vector<TrackRow> pageTracks;
    std::vector<TrackRow> recommendedTracks;
    uint32_t recSeed = 1;
    int sortCol = 0;  // 0=default, 1=title, 2=artist, 3=time
    bool sortAsc = true;
    std::wstring playlistFilter;
    bool filterOpen = false;
    int renamePlIdx = -1;
    RECT filterBoxRc{}, renameBoxRc{}, lastFilterEditRc{};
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
    bool preResolvedQueued = false;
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

std::string LocalCoverKey(TrackId id) {
    if (id == kNone || !g_lib.Contains(id)) return {};
    const Track& t = g_lib[id];
    if (t.album && t.dir) return "alb:" + std::to_string(t.dir) + ":" + std::to_string(t.album);
    return "local:" + std::to_string(id);
}

std::string CompactRemoteUrl(const std::string& url, bool hero = false) {
    if (!url.starts_with("https://")) return {};
    std::string out = url;
    if (out.find("dzcdn.net") != std::string::npos) {
        const char* target = hero ? "500x500" : "250x250";
        for (const char* big : {"1000x1000", "500x500"}) {
            if (strcmp(big, target) == 0) continue;
            const size_t pos = out.rfind(big);
            if (pos != std::string::npos) { out.replace(pos, strlen(big), target); return out; }
        }
    } else if (out.find("mzstatic.com") != std::string::npos && !hero) {
        const size_t pos = out.rfind("600x600");
        if (pos != std::string::npos) { out.replace(pos, 7, "200x200"); return out; }
    }
    return out;
}

std::string CardCoverKey(const Card& c) {
    if (c.coverTrack != kNone) return LocalCoverKey(c.coverTrack);
    if (!c.t.artworkUrl.empty()) {
        std::string u = c.t.ThumbnailUrl();
        if (!u.empty()) return "url:" + u;
    }
    return {};
}

void CollectDistinctCovers(const std::vector<TrackId>& items, TrackId out[4]) {
    for (int i = 0; i < 4; ++i) out[i] = kNone;
    std::string keys[4];
    int n = 0;
    const size_t scanLimit = std::min<size_t>(items.size(), 64);
    for (size_t i = 0; i < scanLimit && n < 4; ++i) {
        TrackId id = items[i];
        if (!g_lib.Contains(id) || !g_lib[id].InLibrary()) continue;
        std::string k = LocalCoverKey(id);
        if (k.empty()) continue;
        bool dup = false;
        for (int j = 0; j < n; ++j) if (keys[j] == k) { dup = true; break; }
        if (dup) continue;
        keys[n] = std::move(k);
        out[n++] = id;
    }
}

TrackId FirstMixTrack(MixPreset mix, TrackId collageOut[4] = nullptr) {
    AutoPlaylist ap;
    std::string rules = MixRules(mix);
    std::vector<TrackId> items;
    if (!rules.empty() && ParseAutoPlaylist(rules, ap)) EvaluateAutoPlaylist(ap, items, 1);
    if (collageOut) CollectDistinctCovers(items, collageOut);
    for (TrackId id : items)
        if (g_lib.Contains(id) && g_lib[id].InLibrary()) return id;
    return kNone;
}

TrackId FirstPlaylistTrack(const Playlist& pl, size_t* countOut = nullptr, TrackId collageOut[4] = nullptr) {
    if (pl.kind == PlaylistKind::Auto && !pl.rules.empty()) {
        AutoPlaylist ap;
        std::vector<TrackId> items;
        if (ParseAutoPlaylist(pl.rules, ap)) EvaluateAutoPlaylist(ap, items, 1);
        if (countOut) *countOut = items.size();
        if (collageOut) CollectDistinctCovers(items, collageOut);
        for (TrackId id : items)
            if (g_lib.Contains(id)) return id;
        return kNone;
    }
    if (countOut) *countOut = pl.items.size();
    if (collageOut) CollectDistinctCovers(pl.items, collageOut);
    for (TrackId id : pl.items)
        if (g_lib.Contains(id)) return id;
    return kNone;
}

void EnsurePinnedLoaded() {
    SpotifyState& s = Sp();
    if (s.pinnedLoaded) return;
    s.pinnedLoaded = true;
    s.pinnedPlaylists.clear();
    std::wstring raw = IniRead(L"Spotify", L"Pinned", L"");
    for (size_t i = 0; i < raw.size();) {
        size_t bar = raw.find(L'|', i);
        if (bar == std::wstring::npos) bar = raw.size();
        if (bar > i) s.pinnedPlaylists.push_back(raw.substr(i, bar - i));
        i = bar + 1;
    }
}

void SavePinnedPlaylists() {
    if (!s_sp) return;
    std::wstring joined;
    for (const auto& name : s_sp->pinnedPlaylists) {
        if (!joined.empty()) joined += L'|';
        joined += name;
    }
    IniWrite(L"Spotify", L"Pinned", joined);
}

bool IsPinnedPlaylist(const std::wstring& name) {
    EnsurePinnedLoaded();
    for (const auto& p : s_sp->pinnedPlaylists)
        if (p == name) return true;
    return false;
}

void InvalidateSpotify();

void TogglePinPlaylist(const std::wstring& name) {
    EnsurePinnedLoaded();
    auto& pins = s_sp->pinnedPlaylists;
    auto it = std::find(pins.begin(), pins.end(), name);
    if (it != pins.end()) {
        pins.erase(it);
        ShowMessage(L"Unpinned \"" + name + L"\" from Your Library.");
    } else {
        if (pins.size() >= 3) pins.erase(pins.begin());  // Liked Songs + up to 3 pinned playlists (4 total, like Spotify)
        pins.push_back(name);
        ShowMessage(L"Pinned \"" + name + L"\" to Your Library.");
    }
    SavePinnedPlaylists();
    InvalidateSpotify();
}

uint64_t HashUrl64(std::string_view s) {
    uint64_t h = 14695981039346656037ull;
    for (unsigned char c : s) { h ^= c; h *= 1099511628211ull; }
    return h;
}

std::wstring CoverCacheFile(const std::wstring& cacheDir, std::string_view url) {
    if (cacheDir.empty()) return {};
    wchar_t buf[32]{};
    swprintf_s(buf, L"\\%016llx.img", (unsigned long long)HashUrl64(url));
    return cacheDir + buf;
}

void PruneCoverCacheDir(const std::wstring& cacheDir) {
    if (cacheDir.empty()) return;
    FILETIME nowFt{};
    GetSystemTimeAsFileTime(&nowFt);
    const uint64_t now = ((uint64_t)nowFt.dwHighDateTime << 32) | nowFt.dwLowDateTime;
    const uint64_t maxAge = 14ull * 24ull * 3600ull * 10000000ull;  // 14 days
    WIN32_FIND_DATAW fd{};
    HANDLE fh = FindFirstFileW((cacheDir + L"\\*.img").c_str(), &fd);
    if (fh == INVALID_HANDLE_VALUE) return;
    struct Entry { std::wstring path; uint64_t mtime; };
    std::vector<Entry> kept;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        const uint64_t t = ((uint64_t)fd.ftLastWriteTime.dwHighDateTime << 32) | fd.ftLastWriteTime.dwLowDateTime;
        std::wstring p = cacheDir + L"\\" + fd.cFileName;
        if (now > t && now - t > maxAge) DeleteFileW(p.c_str());
        else kept.push_back({std::move(p), t});
    } while (FindNextFileW(fh, &fd));
    FindClose(fh);
    if (kept.size() > 256) {
        std::sort(kept.begin(), kept.end(), [](const Entry& a, const Entry& b) { return a.mtime < b.mtime; });
        for (size_t i = 0; i + 256 < kept.size(); ++i) DeleteFileW(kept[i].path.c_str());
    }
}

bool ReadFileBytes(const std::wstring& path, std::string& out) {
    HANDLE hf = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hf == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    bool ok = false;
    if (GetFileSizeEx(hf, &sz) && sz.QuadPart > 0 && sz.QuadPart <= 4000000) {
        out.resize((size_t)sz.QuadPart);
        DWORD got = 0;
        ok = ReadFile(hf, out.data(), (DWORD)sz.QuadPart, &got, nullptr) != FALSE && got == (DWORD)sz.QuadPart;
    }
    CloseHandle(hf);
    return ok;
}

void WriteFileBytesAtomic(const std::wstring& dir, const std::wstring& path, std::string_view data) {
    if (dir.empty() || path.empty() || data.empty() || data.size() > 4000000) return;
    CreateDirectoryW(dir.c_str(), nullptr);
    const std::wstring tmp = path + L"." + std::to_wstring(GetCurrentThreadId()) + L".tmp";
    HANDLE hf = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    bool ok = false;
    if (hf != INVALID_HANDLE_VALUE) {
        DWORD wrote = 0;
        ok = WriteFile(hf, data.data(), (DWORD)data.size(), &wrote, nullptr) != FALSE && wrote == (DWORD)data.size();
        CloseHandle(hf);
    }
    if (ok && MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        static std::atomic<unsigned> writes{0};
        if ((++writes & 31u) == 0) PruneCoverCacheDir(dir);
    } else {
        DeleteFileW(tmp.c_str());
    }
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
    for (HFONT* f : {&s_sp->fontH1, &s_sp->fontH2, &s_sp->fontCard, &s_sp->fontSmall, &s_sp->fontGenre}) {
        if (*f) { DeleteObject(*f); *f = nullptr; }
    }
    LOGFONTW lf{};
    if (g.font && GetObjectW(g.font, sizeof(lf), &lf)) {
        lf.lfWeight = FW_BOLD;
        lf.lfHeight = -S(32);
        s_sp->fontH1 = CreateFontIndirectW(&lf);
        lf.lfHeight = -S(22);
        s_sp->fontH2 = CreateFontIndirectW(&lf);
        lf.lfHeight = -S(18);
        s_sp->fontGenre = CreateFontIndirectW(&lf);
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
                    const std::string url = job->key.substr(4);
                    const std::wstring cacheFile = CoverCacheFile(job->cacheDir, url);
                    std::string cached;
                    if (!cacheFile.empty() && ReadFileBytes(cacheFile, cached)) {
                        IStream* st = SHCreateMemStream(reinterpret_cast<const BYTE*>(cached.data()), (UINT)cached.size());
                        if (st) {
                            msg->ok = DecodeImage(st, job->px, msg->img, 4000000) && !msg->img.Empty();
                            st->Release();
                        }
                    }
                    if (!msg->ok && !cancel.Stopped()) {
                        const online::Reply r = online::Get(url, cancel, 6000);
                        if (!cancel.Stopped() && r.status == 200 && !r.body.empty()) {
                            IStream* st = SHCreateMemStream(reinterpret_cast<const BYTE*>(r.body.data()), (UINT)r.body.size());
                            if (st) {
                                msg->ok = DecodeImage(st, job->px, msg->img, 4000000) && !msg->img.Empty();
                                st->Release();
                            }
                            if (msg->ok && !cacheFile.empty()) WriteFileBytesAtomic(job->cacheDir, cacheFile, r.body);
                        }
                    }
                }
                if (msg->ok && !msg->img.Empty())
                    msg->hue = CoverHue(reinterpret_cast<const uint8_t*>(msg->img.pixels.data()), msg->img.pixels.size(), true);
                if (SUCCEEDED(hr)) CoUninitialize();
                break;
            }
            case JobKind::Home:
                msg->ok = online::FetchHomeFeed(job->taste, job->owned, cancel, msg->home);
                break;
            case JobKind::Album:
                msg->ok = online::FetchSearchAlbum(job->track, cancel, msg->albumList, msg->error);
                break;
            case JobKind::Artist: {
                msg->ok = online::FetchArtistProfile(job->artist, job->id, cancel, msg->artist, msg->error);
                if (!cancel.Stopped() && !job->artist.empty()) {
                    const std::string bioName = msg->artist.name.empty() ? job->artist : msg->artist.name;
                    msg->hasArtistBio = online::FetchArtistInfo(bioName, "", cancel, msg->artistBio);
                }
                break;
            }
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
                    auto dlCancel = job->cancel;
                    run.updated = [dlId, tgt, dlCancel](size_t, const WebFetchItem& item) {
                        if (dlCancel && dlCancel->Stopped()) return;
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
            if (cand.starts_with("local:") || cand.starts_with("alb:")) {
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
        if (!g.dataDir.empty()) {
            CreateDirectoryW((g.dataDir + L"\\cache").c_str(), nullptr);
            job->cacheDir = g.dataDir + L"\\cache\\sp_art";
        }
        job->px = std::clamp(S(188), 128, 240);
        job->busyFlag = &sl.busy;
        sl.inFlightKey = key;
        sl.busy = true;
        sl.cancel = std::make_shared<online::Cancel>();
        job->cancel = sl.cancel;
        job->target = g.hwnd;
        sl.worker = std::thread(WorkerEntry, job);
    }
}

void QueueCoverKey(const std::string& key, TrackId localTrack = kNone, bool highPriority = false) {
    if (!s_sp || !s_sp->active || key.empty()) return;
    for (const CoverEntry& c : s_sp->covers) if (c.key == key) return;
    if ((key.starts_with("local:") || key.starts_with("alb:")) && localTrack != kNone && g_lib.Contains(localTrack)) {
        bool has = false;
        for (auto& kv : s_sp->coverLocalPaths) if (kv.first == key) { has = true; break; }
        if (!has) s_sp->coverLocalPaths.push_back({key, g_lib.Path(localTrack)});
    }
    for (const CoverSlot& sl : s_sp->coverSlots)
        if (sl.busy.load() && sl.inFlightKey == key) return;
    auto it = std::find(s_sp->coverQueue.begin(), s_sp->coverQueue.end(), key);
    if (it != s_sp->coverQueue.end()) {
        if (highPriority && it != s_sp->coverQueue.begin()) {
            s_sp->coverQueue.erase(it);
            s_sp->coverQueue.insert(s_sp->coverQueue.begin(), key);
        }
        return;
    }
    if (highPriority) {
        if (s_sp->coverQueue.size() >= 140) s_sp->coverQueue.pop_back();
        s_sp->coverQueue.insert(s_sp->coverQueue.begin(), key);
    } else if (s_sp->coverQueue.size() < 140) {
        s_sp->coverQueue.push_back(key);
    }
    KickCoverWorkers();
}

const ArtImage* LookupCover(const std::string& key, TrackId localTrack = kNone, double* hueOut = nullptr, bool highPriority = false) {
    if (!s_sp || !s_sp->active || key.empty()) return nullptr;
    ++s_sp->coverTick;
    for (CoverEntry& c : s_sp->covers) {
        if (c.key == key) {
            c.used = s_sp->coverTick;
            if (hueOut) *hueOut = c.hue;
            return (!c.failed && !c.image.Empty()) ? &c.image : nullptr;
        }
    }
    QueueCoverKey(key, localTrack, highPriority);
    return nullptr;
}

void PrefetchCardCovers(const Card& c, bool highPriority = false) {
    if (c.likedStyle || c.isGenre) return;
    if (c.collage[0] != kNone) {
        for (int i = 0; i < 4 && c.collage[i] != kNone; ++i)
            QueueCoverKey(LocalCoverKey(c.collage[i]), c.collage[i], highPriority);
    } else {
        QueueCoverKey(CardCoverKey(c), c.coverTrack, highPriority);
    }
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
    if (s_sp->preResolvedQueued && s_sp->preResolvedTrackId != kNone) {
        auto it = std::find(g.queue.begin(), g.queue.end(), s_sp->preResolvedTrackId);
        if (it != g.queue.end()) {
            g.queue.erase(it);
            g.queuePicks = std::min(g.queuePicks, g.queue.size());
            RefreshNext();
        }
    }
    s_sp->playContext.clear();
    s_sp->playContextIdx = 0;
    s_sp->preResolvedTrackId = kNone;
    s_sp->preResolvedIdx = SIZE_MAX;
    s_sp->preResolvedQueued = false;
}

void StartResolveWorker(const online::SearchTrack& track, bool isPre, size_t ctxIdx) {
    if (!s_sp || s_sp->shuttingDown) return;
    TrackId ready = FindOwnedTrack(track.artist, track.title);
    if (ready == kNone) DiscoverFindPreview(track.source, track.id, ready);
    if (ready != kNone) {
        if (!isPre) {
            PlayImmediateTrack(ready);
            if (ctxIdx + 1 < s_sp->playContext.size())
                StartResolveWorker(s_sp->playContext[ctxIdx + 1], true, ctxIdx + 1);
        } else if (g.themeMode == ThemeMode::Spotify) {
            s_sp->preResolvedTrackId = ready;
            s_sp->preResolvedIdx = ctxIdx;
            s_sp->preResolvedQueued = false;
            if (g.queue.empty()) {
                g.queue.push_back(ready);
                s_sp->preResolvedQueued = true;
                RefreshNext();
            }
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
        c.coverTrack = FirstMixTrack(MixPreset::OnRepeat, c.collage);
        c.owned = true; c.tint = 0x1E6E46; s.jumpCards.push_back(std::move(c));
    }
    for (int i = 1; i < (int)g.playlists.size() && s.jumpCards.size() < 4; ++i) {
        const Playlist& pl = g.playlists[i];
        if (pl.kind == PlaylistKind::NowPlaying || pl.kind == PlaylistKind::Inbox || pl.name == L"Favorites") continue;
        Card c; c.action = CardAction::LocalPlaylist; c.playlistIndex = i;
        c.t.title = ToUtf8(pl.name); c.owned = true;
        c.coverTrack = FirstPlaylistTrack(pl, nullptr, c.collage);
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

    // 1. Made for you (Discover Weekly + Daily Mix 1 + Local Mixes with real covers/collages & Spotify badges)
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
            if (!s.homeFeed.dailyMix.empty()) {
                online::SearchTrack dm;
                dm.title = "Daily Mix 1";
                dm.artist = s.homeFeed.dailyMixSubtitle.empty() ? "Your favorite artists and close discoveries"
                                                                : s.homeFeed.dailyMixSubtitle;
                dm.artworkUrl = s.homeFeed.dailyMix[0].artworkUrl;
                dm.source = s.homeFeed.dailyMix[0].source;
                PushTrackCard(*cards, dm, CardAction::DailyMix, false, false, 0x1ED760, true);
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
                    c.coverTrack = FirstMixTrack(md.m, c.collage);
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
                cards->back().isGenre = true;
            }
        }
    }
    if (f == 0 && !s.navAlbums.empty()) {
        if (auto* cards = addShelf(L"From your library")) *cards = s.navAlbums;
    }
    // Proactively prefetch top visible covers so art paints immediately without waiting for hover/scroll.
    for (const Card& c : s.jumpCards) PrefetchCardCovers(c, true);
    for (size_t i = 0; i < s.navArtists.size() && i < 4; ++i) PrefetchCardCovers(s.navArtists[i], true);
    for (int si = 0; si < s.shelfCount && si < 3; ++si) {
        for (size_t ci = 0; ci < s.shelfCards[si].size() && ci < 7; ++ci)
            PrefetchCardCovers(s.shelfCards[si][ci], si == 0);
    }
}

void StartHomeFetch(bool force = false) {
    if (!s_sp || s_sp->shuttingDown || !online::Config().searchMusic || s_sp->homeLoading) return;
    const ULONGLONG now = GetTickCount64();
    if (!force && s_sp->homeFetched && s_sp->homeFetchedAt && (now - s_sp->homeFetchedAt) < kHomeCacheTtlMs) return;
    s_sp->homeLoading = true;
    auto* job = new WorkerJob();
    job->kind = JobKind::Home;
    job->gen = s_sp->homeGen.Next();
    for (const radar::Artist& a : radar::TopArtists(g_lib, 6)) job->taste.topArtists.push_back(a.name);

    // Recent listening signals: currently playing artist + most recently played library tracks.
    if (g.playing != kNone && g_lib.Contains(g.playing)) {
        const Track& pt = g_lib[g.playing];
        std::string a = pt.artist ? std::string(g_lib.View(pt.artist)) : TrackAlbumArtist(pt);
        if (!a.empty()) job->taste.recentArtists.push_back(std::move(a));
    }
    std::string topRec[4];
    uint32_t topTs[4]{};
    for (TrackId id = 0; id < (TrackId)g_lib.Count(); ++id) {
        const Track& t = g_lib[id];
        if (!t.InLibrary() || (t.flags & (Track::kMissing | Track::kExcluded | Track::kOriginal))) continue;
        if (t.artist && t.title) job->owned.Add(g_lib.View(t.artist), g_lib.View(t.title), g_lib.Path(id));
        if (t.lastPlayed > 0) {
            std::string art = TrackAlbumArtist(t);
            if (!art.empty()) {
                int slot = -1;
                for (int k = 0; k < 4; ++k) if (!topRec[k].empty() && SameLoose(topRec[k], art)) { slot = k; break; }
                if (slot >= 0) {
                    if (t.lastPlayed > topTs[slot]) topTs[slot] = t.lastPlayed;
                } else {
                    int minK = 0;
                    for (int k = 1; k < 4; ++k) if (topTs[k] < topTs[minK]) minK = k;
                    if (t.lastPlayed > topTs[minK]) { topRec[minK] = std::move(art); topTs[minK] = t.lastPlayed; }
                }
            }
        }
    }
    for (int i = 1; i < 4; ++i)
        for (int j = i; j > 0 && topTs[j - 1] < topTs[j]; --j) {
            std::swap(topTs[j - 1], topTs[j]); std::swap(topRec[j - 1], topRec[j]);
        }
    for (int i = 0; i < 4; ++i)
        if (!topRec[i].empty()) job->taste.recentArtists.push_back(std::move(topRec[i]));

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

std::wstring SongCountLabel(size_t n) {
    return n == 1 ? L"1 song" : std::to_wstring(n) + L" songs";
}

std::string LocalTrackTitle(const Track& t) {
    if (t.title) return std::string(g_lib.View(t.title));
    if (t.file) return ToUtf8(StemOf(g_lib.Str(t.file)));
    return {};
}

void FillLocalTrackRow(TrackRow& r, TrackId id, unsigned num, int origIdx = -1) {
    const Track& t = g_lib[id];
    r.localId = id;
    r.origIndex = origIdx;
    r.t.source = "local";
    r.t.id = std::to_string(id);
    r.t.title = LocalTrackTitle(t);
    r.t.artist = t.artist ? std::string(g_lib.View(t.artist)) : TrackAlbumArtist(t);
    r.t.album = std::string(g_lib.View(t.album));
    r.t.durationSec = (t.durationMs + 500) / 1000;
    r.trackNo = num ? num : t.trackNo;
    r.owned = t.InLibrary();
    r.favorite = g_lib.Favorite(id);
}

void CloseInlineEdits() {
    if (!s_sp) return;
    if (s_sp->filterEdit) { ShowWindow(s_sp->filterEdit, SW_HIDE); }
    if (s_sp->renameEdit) { ShowWindow(s_sp->renameEdit, SW_HIDE); }
    s_sp->renamePlIdx = -1;
}

void BuildPlaylistRecommendations(int playlistIndex) {
    SpotifyState& s = Sp();
    s.recommendedTracks.clear();
    if (playlistIndex < 1 || playlistIndex >= (int)g.playlists.size()) return;
    const Playlist& pl = g.playlists[playlistIndex];
    if (pl.kind != PlaylistKind::Static) return;

    std::vector<TrackId> sortedPl = pl.items;
    for (size_t i = 1; i < sortedPl.size(); ++i)
        for (size_t j = i; j > 0 && sortedPl[j - 1] > sortedPl[j]; --j) std::swap(sortedPl[j - 1], sortedPl[j]);
    auto inPl = [&](TrackId id) { return std::binary_search(sortedPl.begin(), sortedPl.end(), id); };

    std::vector<std::string> seedArtists, seedGenres;
    for (TrackId id : pl.items) {
        if (!g_lib.Contains(id)) continue;
        const Track& t = g_lib[id];
        if (t.artist && seedArtists.size() < 24) seedArtists.emplace_back(g_lib.View(t.artist));
        if (t.genre && seedGenres.size() < 16) seedGenres.emplace_back(g_lib.View(t.genre));
    }

    constexpr int kPool = 18;
    TrackId topId[kPool];
    int topSc[kPool]{};
    int topN = 0;
    uint32_t rng = s.recSeed * 2654435761u + 17u;
    for (TrackId id = 0; id < (TrackId)g_lib.Count(); ++id) {
        if (inPl(id)) continue;
        const Track& t = g_lib[id];
        if (!t.InLibrary() || (t.flags & (Track::kMissing | Track::kExcluded | Track::kOriginal)) || !t.title) continue;
        int sc = 0;
        if (t.artist) {
            std::string_view a = g_lib.View(t.artist);
            for (const auto& sa : seedArtists) if (SameLoose(a, sa)) { sc += 55; break; }
        }
        if (t.genre) {
            std::string_view gn = g_lib.View(t.genre);
            for (const auto& sg : seedGenres) if (SameLoose(gn, sg)) { sc += 30; break; }
        }
        if (g_lib.Favorite(id)) sc += 22;
        if (t.rating >= 80) sc += 14;
        if (t.playCount > 0) sc += std::min(20, (int)t.playCount * 2);
        if (seedArtists.empty() && seedGenres.empty()) sc += 10;
        if (sc <= 0) continue;
        rng = rng * 1664525u + 1013904223u;
        sc += (int)((rng >> 16) % 25);
        int pos = topN < kPool ? topN++ : -1;
        if (pos < 0) {
            int minI = 0;
            for (int k = 1; k < kPool; ++k) if (topSc[k] < topSc[minI]) minI = k;
            if (sc <= topSc[minI]) continue;
            pos = minI;
        }
        topId[pos] = id;
        topSc[pos] = sc;
    }
    for (int i = 1; i < topN; ++i)
        for (int j = i; j > 0 && topSc[j - 1] < topSc[j]; --j) {
            std::swap(topSc[j - 1], topSc[j]); std::swap(topId[j - 1], topId[j]);
        }
    std::vector<std::string> pickedArtists;
    for (int i = 0; i < topN && s.recommendedTracks.size() < 6; ++i) {
        const TrackId id = topId[i];
        std::string art = g_lib[id].artist ? std::string(g_lib.View(g_lib[id].artist)) : "";
        int sameArt = 0;
        for (const auto& pa : pickedArtists) if (!art.empty() && SameLoose(pa, art)) ++sameArt;
        if (sameArt >= 2) continue;
        pickedArtists.push_back(std::move(art));
        TrackRow r;
        FillLocalTrackRow(r, id, (unsigned)(s.recommendedTracks.size() + 1));
        s.recommendedTracks.push_back(std::move(r));
    }
}

void LoadPage(const PageEntry& e) {
    SpotifyState& s = Sp();
    if (g.hwnd) KillTimer(g.hwnd, kSpotifySearchTimer);
    if (s.pageCancel) s.pageCancel->Stop();
    s.pageGen.Next();
    CloseInlineEdits();
    // Drop stale pending cover requests from the previous page so this page's covers load immediately.
    s.coverQueue.clear();
    s.scroll = 0;
    s.sortCol = 0;
    s.sortAsc = true;
    s.playlistFilter.clear();
    s.filterOpen = false;
    s.pageLoading = false;
    s.pageError.clear();
    s.pageAllOwned = false;
    s.pageTracks.clear();
    s.recommendedTracks.clear();
    s.artistBio = {};
    s.hasArtistBio = false;
    for (int i = 0; i < 8; ++i) { s.shelfTitles[i].clear(); s.shelfCards[i].clear(); s.shelfOffset[i] = 0; }
    s.shelfCount = 0;
    s.loadedAlbumList = {};
    s.heroTitle = FromUtf8(e.title);
    s.heroSub.clear();
    s.heroMeta.clear();
    s.heroArtistName = e.artist;
    s.heroCoverKey = e.coverTrack != kNone ? LocalCoverKey(e.coverTrack)
                                           : (e.coverUrl.empty() ? "" : "url:" + CompactRemoteUrl(e.coverUrl, true));
    s.heroCoverTrack = e.coverTrack;
    for (int i = 0; i < 4; ++i) s.heroCollage[i] = kNone;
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
        if (online::Config().searchMusic && !s.homeLoading) StartHomeFetch(false);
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
            s.heroCoverKey = LocalCoverKey(local[0]);
            QueueCoverKey(s.heroCoverKey, s.heroCoverTrack, true);
            s.heroMeta = (yr ? std::to_wstring(yr) + L" \x2022 " : L"") +
                         SongCountLabel(local.size()) + L" \x2022 " + FormatSec(totalSec);
            s.pageAllOwned = true;
        } else if (online::Config().searchMusic) {
            s.pageLoading = true;
            QueueCoverKey(s.heroCoverKey, kNone, true);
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
            s.heroCoverKey = LocalCoverKey(localTracks[0]);
        }
        QueueCoverKey(s.heroCoverKey, s.heroCoverTrack, true);
        for (const Card& c : s.shelfCards[0]) PrefetchCardCovers(c, false);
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
            unsigned totalSec = 0;
            for (size_t i = 0; i < s.homeFeed.discoverWeekly.size(); ++i) {
                TrackRow r; r.t = s.homeFeed.discoverWeekly[i]; r.trackNo = (unsigned)(i + 1);
                totalSec += r.t.durationSec;
                s.pageTracks.push_back(std::move(r));
            }
            if (!s.pageTracks.empty() && !s.pageTracks[0].t.ThumbnailUrl().empty()) {
                s.heroCoverKey = "url:" + s.pageTracks[0].t.ThumbnailUrl();
                QueueCoverKey(s.heroCoverKey, kNone, true);
            }
            RefreshPageOwnership();
            s.heroMeta = SongCountLabel(s.pageTracks.size()) + (totalSec ? L" \x2022 " + FormatSec(totalSec) : L"");
        } else if (e.flags & 8) {
            s.heroTitle = L"Daily Mix 1";
            s.heroSub = s.homeFeed.dailyMixSubtitle.empty() ? L"Your favorite artists and close discoveries"
                                                            : FromUtf8(s.homeFeed.dailyMixSubtitle);
            unsigned totalSec = 0;
            for (size_t i = 0; i < s.homeFeed.dailyMix.size(); ++i) {
                TrackRow r; r.t = s.homeFeed.dailyMix[i]; r.trackNo = (unsigned)(i + 1);
                totalSec += r.t.durationSec;
                s.pageTracks.push_back(std::move(r));
            }
            if (!s.pageTracks.empty() && !s.pageTracks[0].t.ThumbnailUrl().empty()) {
                s.heroCoverKey = "url:" + s.pageTracks[0].t.ThumbnailUrl();
                QueueCoverKey(s.heroCoverKey, kNone, true);
            }
            RefreshPageOwnership();
            s.heroMeta = SongCountLabel(s.pageTracks.size()) + (totalSec ? L" \x2022 " + FormatSec(totalSec) : L"");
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
            QueueCoverKey(s.heroCoverKey, kNone, true);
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
            bool isStatic = false;
            if (e.playlistIndex >= 0 && e.playlistIndex < (int)g.playlists.size()) {
                const Playlist& pl = g.playlists[e.playlistIndex];
                s.heroTitle = pl.name;
                s.heroSub = pl.kind == PlaylistKind::Auto ? L"Auto-playlist" : L"";
                isStatic = pl.kind == PlaylistKind::Static;
                items = pl.items;
                if (pl.kind == PlaylistKind::Auto && !pl.rules.empty()) {
                    AutoPlaylist ap;
                    if (ParseAutoPlaylist(pl.rules, ap)) EvaluateAutoPlaylist(ap, items, 1);
                }
            } else {
                const bool isLiked = e.mix == MixPreset::Favorites && !e.flags;
                s.heroTitle = isLiked ? L"Liked Songs" : (e.title.empty() ? MixName(e.mix) : FromUtf8(e.title));
                s.heroSub = isLiked ? L"Saved tracks" : L"Made for you";
                AutoPlaylist ap;
                std::string rules = MixRules(e.mix);
                if (!rules.empty() && ParseAutoPlaylist(rules, ap)) EvaluateAutoPlaylist(ap, items, 1);
            }
            CollectDistinctCovers(items, s.heroCollage);
            unsigned totalSec = 0;
            for (size_t i = 0; i < items.size(); ++i) {
                if (!g_lib.Contains(items[i])) continue;
                TrackRow r;
                FillLocalTrackRow(r, items[i], (unsigned)(i + 1), isStatic ? (int)i : -1);
                totalSec += r.t.durationSec;
                s.pageTracks.push_back(std::move(r));
            }
            if (s.heroCollage[0] != kNone) {
                s.heroCoverTrack = s.heroCollage[0];
                s.heroCoverKey = LocalCoverKey(s.heroCoverTrack);
                for (int ci = 0; ci < 4 && s.heroCollage[ci] != kNone; ++ci)
                    QueueCoverKey(LocalCoverKey(s.heroCollage[ci]), s.heroCollage[ci], true);
            }
            // Prefetch thumbnails for the first visible playlist rows so covers appear right away.
            for (size_t i = 0; i < s.pageTracks.size() && i < 20; ++i) {
                TrackId tid = s.pageTracks[i].localId;
                if (tid != kNone && g_lib.Contains(tid)) QueueCoverKey(LocalCoverKey(tid), tid, false);
            }
            s.heroMeta = SongCountLabel(s.pageTracks.size()) + (totalSec ? L" \x2022 " + FormatSec(totalSec) : L"");
            s.pageAllOwned = !s.pageTracks.empty();
            for (const TrackRow& tr : s.pageTracks) if (!tr.owned) { s.pageAllOwned = false; break; }
            if (isStatic) BuildPlaylistRecommendations(e.playlistIndex);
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
                s.shelfCards[0].back().isGenre = true;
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
            for (const Card& c : s.shelfCards[0]) PrefetchCardCovers(c, true);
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
        case CardAction::DailyMix:
            p.kind = PageKind::Playlist; p.flags = 8;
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
    if (c.action == CardAction::DiscoverWeekly && s_sp && !s_sp->homeFeed.discoverWeekly.empty()) {
        ResetResolveContext();
        s_sp->playContext = s_sp->homeFeed.discoverWeekly;
        s_sp->playContextIdx = 0;
        StartResolveWorker(s_sp->playContext[0], false, 0);
        return;
    }
    if (c.action == CardAction::DailyMix && s_sp && !s_sp->homeFeed.dailyMix.empty()) {
        ResetResolveContext();
        s_sp->playContext = s_sp->homeFeed.dailyMix;
        s_sp->playContextIdx = 0;
        StartResolveWorker(s_sp->playContext[0], false, 0);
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
    SetDCBrushColor(dc, fill);
    if (border != CLR_INVALID) SetDCPenColor(dc, border);
    HGDIOBJ ob = SelectObject(dc, GetStockObject(DC_BRUSH));
    HGDIOBJ op = SelectObject(dc, GetStockObject(border == CLR_INVALID ? NULL_PEN : DC_PEN));
    RoundRect(dc, r.left, r.top, r.right + 1, r.bottom + 1, rad, rad);
    SelectObject(dc, ob); SelectObject(dc, op);
}

void FillPolyRgb(HDC dc, const POINT* pts, int n, COLORREF col) {
    SetDCBrushColor(dc, col);
    SetDCPenColor(dc, col);
    HGDIOBJ ob = SelectObject(dc, GetStockObject(DC_BRUSH));
    HGDIOBJ op = SelectObject(dc, GetStockObject(DC_PEN));
    Polygon(dc, pts, n);
    SelectObject(dc, ob); SelectObject(dc, op);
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
    const int cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
    const int side = std::min<int>(r.right - r.left, r.bottom - r.top);
    // Crisp Spotify-proportioned play triangle (~38% of circle diameter, optically shifted right).
    const double h = std::max(4.5, side * 0.19);
    const double w = h * 0.88;
    const int ox = cx + std::max(1, (int)std::lround(w * 0.14));
    POINT pts[3] = {
        {ox - (int)std::lround(w), cy - (int)std::lround(h)},
        {ox + (int)std::lround(w), cy},
        {ox - (int)std::lround(w), cy + (int)std::lround(h)},
    };
    FillPolyRgb(dc, pts, 3, col);
}

void DrawPauseBars(HDC dc, RECT r, COLORREF col) {
    const int cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
    const int side = std::min<int>(r.right - r.left, r.bottom - r.top);
    const int bh = std::max(S(8), side * 36 / 100);
    const int bw = std::max(S(3), bh / 3);
    const int gap = std::max(S(3), bw);
    FillRoundRect(dc, {cx - gap / 2 - bw, cy - bh / 2, cx - gap / 2, cy + bh / 2}, S(2), col);
    FillRoundRect(dc, {cx + (gap + 1) / 2, cy - bh / 2, cx + (gap + 1) / 2 + bw, cy + bh / 2}, S(2), col);
}

// Smooth band-free vertical gradient fill via a 1xH DIB strip (stretched horizontally).
void FillGradientV(HDC dc, RECT r, Rgb topRgb, Rgb botRgb) {
    const int w = (int)(r.right - r.left), h = (int)(r.bottom - r.top);
    if (w <= 0 || h <= 0) return;
    std::vector<uint32_t> col((size_t)h);
    const double inv = h > 1 ? 1.0 / (double)(h - 1) : 0.0;
    for (int y = 0; y < h; ++y) col[(size_t)y] = BlendRgb(topRgb, botRgb, y * inv);
    BITMAPINFO bi{};
    bi.bmiHeader = {sizeof(BITMAPINFOHEADER), 1, -h, 1, 32, BI_RGB};
    StretchDIBits(dc, r.left, r.top, w, h, 0, 0, 1, h, col.data(), &bi, DIB_RGB_COLORS, SRCCOPY);
}

// Smooth diagonal gradient fill (no banding steps).
void FillGradientDiag(HDC dc, RECT r, Rgb c0, Rgb c1) {
    const int w = std::max(1, (int)(r.right - r.left)), h = std::max(1, (int)(r.bottom - r.top));
    const int gw = std::min(w, 64), gh = std::min(h, 64);
    std::vector<uint32_t> px((size_t)gw * (size_t)gh);
    for (int y = 0; y < gh; ++y) {
        const double fy = gh > 1 ? (double)y / (double)(gh - 1) : 0.0;
        for (int x = 0; x < gw; ++x) {
            const double fx = gw > 1 ? (double)x / (double)(gw - 1) : 0.0;
            px[(size_t)y * (size_t)gw + (size_t)x] = BlendRgb(c0, c1, std::clamp(fx * 0.45 + fy * 0.55, 0.0, 1.0));
        }
    }
    BITMAPINFO bi{};
    bi.bmiHeader = {sizeof(BITMAPINFOHEADER), gw, -gh, 1, 32, BI_RGB};
    SetStretchBltMode(dc, HALFTONE);
    StretchDIBits(dc, r.left, r.top, w, h, 0, 0, gw, gh, px.data(), &bi, DIB_RGB_COLORS, SRCCOPY);
}

HPEN MakeRoundPen(int width, Rgb col) {
    LOGBRUSH lb{BS_SOLID, Ref(col), 0};
    return ExtCreatePen(PS_GEOMETRIC | PS_SOLID | PS_ENDCAP_ROUND | PS_JOIN_ROUND, (DWORD)std::max(1, width), &lb, 0, nullptr);
}

// Geometrically centered chevron (< or >) so top-bar and shelf arrows are always dead-center.
void DrawChevronIcon(HDC dc, RECT r, bool left, Rgb col) {
    const int cx = (r.left + r.right) / 2;
    const int cy = (r.top + r.bottom) / 2;
    const int sz = std::max(S(4), std::min<int>(r.right - r.left, r.bottom - r.top) / 5);
    const int dx = left ? sz / 2 : -sz / 2;
    HPEN pen = MakeRoundPen(std::max(2, S(2)), col);
    HGDIOBJ op = SelectObject(dc, pen);
    POINT pts[3] = {{cx + dx, cy - sz}, {cx - dx, cy}, {cx + dx, cy + sz}};
    Polyline(dc, pts, 3);
    SelectObject(dc, op);
    DeleteObject(pen);
}

// Crisp Spotify Home house icon (filled on Home, clean outline off Home).
void DrawHomeIcon(HDC dc, RECT r, bool filled, Rgb col) {
    const int cx = (r.left + r.right) / 2;
    const int cy = (r.top + r.bottom) / 2;
    const int hw = S(8), hh = S(8);
    POINT poly[6] = {
        {cx, cy - hh},
        {cx + hw, cy - S(1)},
        {cx + hw - S(2), cy - S(1)},
        {cx + hw - S(2), cy + hh},
        {cx - hw + S(2), cy + hh},
        {cx - hw + S(2), cy - S(1)},
    };
    if (filled) {
        POINT house[5] = {
            {cx, cy - hh},
            {cx + hw, cy - S(1)},
            {cx + hw, cy + hh},
            {cx - hw, cy + hh},
            {cx - hw, cy - S(1)},
        };
        FillPolyRgb(dc, house, 5, Ref(col));
        // Door cutout matching the Home circle background
        FillSolid(dc, {cx - S(2), cy + S(2), cx + S(3), cy + hh + 1}, Ref(0x282828));
    } else {
        (void)poly;
        HPEN pen = MakeRoundPen(std::max(2, S(2)), col);
        HGDIOBJ op = SelectObject(dc, pen), ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
        POINT outline[6] = {
            {cx - hw + S(1), cy - S(1)},
            {cx, cy - hh},
            {cx + hw - S(1), cy - S(1)},
            {cx + hw - S(1), cy + hh - S(1)},
            {cx - hw + S(1), cy + hh - S(1)},
            {cx - hw + S(1), cy - S(1)},
        };
        Polyline(dc, outline, 6);
        SelectObject(dc, op); SelectObject(dc, ob);
        DeleteObject(pen);
    }
}

// Spotify Browse crate/archive icon (replaces the ugly Unicode box fallback inside the search pill).
void DrawBrowseIcon(HDC dc, RECT r, Rgb col) {
    const int cx = (r.left + r.right) / 2;
    const int cy = (r.top + r.bottom) / 2;
    const int hw = S(7), hh = S(6);
    HPEN pen = MakeRoundPen(std::max(1, S(2)), col);
    HGDIOBJ op = SelectObject(dc, pen), ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
    // Outer crate tray
    RoundRect(dc, cx - hw, cy - hh, cx + hw + 1, cy + hh + 1, S(3), S(3));
    // Top slot divider + small center handle notch
    MoveToEx(dc, cx - hw + S(1), cy - S(1), nullptr);
    LineTo(dc, cx - S(3), cy - S(1));
    LineTo(dc, cx - S(2), cy + S(2));
    LineTo(dc, cx + S(2), cy + S(2));
    LineTo(dc, cx + S(3), cy - S(1));
    LineTo(dc, cx + hw, cy - S(1));
    SelectObject(dc, op); SelectObject(dc, ob);
    DeleteObject(pen);
}

// Geometrically centered "+" icon.
void DrawPlusIcon(HDC dc, RECT r, Rgb col) {
    const int cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2, arm = S(5);
    HPEN pen = MakeRoundPen(std::max(2, S(2)), col);
    HGDIOBJ op = SelectObject(dc, pen);
    MoveToEx(dc, cx - arm, cy, nullptr); LineTo(dc, cx + arm, cy);
    MoveToEx(dc, cx, cy - arm, nullptr); LineTo(dc, cx, cy + arm);
    SelectObject(dc, op);
    DeleteObject(pen);
}

// Smooth parametric vector Heart icon (filled or outlined), centered optically inside `r`.
void DrawHeartIcon(HDC dc, RECT r, bool filled, Rgb col) {
    const double cx = (r.left + r.right) * 0.5;
    const double cy = (r.top + r.bottom) * 0.5 - (r.bottom - r.top) * 0.02;
    const int side = std::min<int>(r.right - r.left, r.bottom - r.top);
    const double sc = std::max(4.5, side * 0.42) / 16.0;
    constexpr int kN = 28;
    POINT pts[kN + 1];
    for (int i = 0; i < kN; ++i) {
        const double t = (6.283185307179586 * i) / kN;
        const double s = std::sin(t);
        const double x = 16.0 * s * s * s;
        const double y = 13.0 * std::cos(t) - 5.0 * std::cos(2.0 * t) - 2.0 * std::cos(3.0 * t) - std::cos(4.0 * t);
        pts[i] = {(LONG)std::lround(cx + x * sc), (LONG)std::lround(cy - y * sc)};
    }
    pts[kN] = pts[0];
    if (filled) {
        FillPolyRgb(dc, pts, kN, Ref(col));
    } else {
        HPEN pen = MakeRoundPen(std::max(1, S(2)), col);
        HGDIOBJ op = SelectObject(dc, pen), ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
        Polyline(dc, pts, kN + 1);
        SelectObject(dc, op); SelectObject(dc, ob);
        DeleteObject(pen);
    }
}

// Crisp vector double-music-note placeholder (replaces blurry font ♫ glyphs).
void DrawMusicNoteIcon(HDC dc, RECT r, Rgb col) {
    const int cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
    const int side = std::min<int>(r.right - r.left, r.bottom - r.top);
    const int hs = std::max(S(7), side * 24 / 100);
    const int nr = std::max(S(2), hs / 3);
    const int lw = std::max(2, side >= S(80) ? S(3) : S(2));
    HPEN pen = MakeRoundPen(lw, col);
    HGDIOBJ op = SelectObject(dc, pen);
    const int x1 = cx - hs / 2, x2 = cx + hs / 2;
    const int yTop = cy - hs, yBot = cy + hs / 2;
    MoveToEx(dc, x1 + nr - 1, yBot, nullptr); LineTo(dc, x1 + nr - 1, yTop + S(2));
    LineTo(dc, x2 + nr - 1, yTop - S(2)); LineTo(dc, x2 + nr - 1, yBot - S(2));
    SelectObject(dc, op);
    DeleteObject(pen);
    SetDCBrushColor(dc, Ref(col));
    HGDIOBJ ob = SelectObject(dc, GetStockObject(DC_BRUSH));
    op = SelectObject(dc, GetStockObject(NULL_PEN));
    Ellipse(dc, x1 - nr, yBot - nr + 1, x1 + nr + 1, yBot + nr + 1);
    Ellipse(dc, x2 - nr, yBot - nr - S(1), x2 + nr + 1, yBot + nr - S(1));
    SelectObject(dc, ob); SelectObject(dc, op);
}

// Crisp vector Shuffle icon for the Playlist / Album Shuffle button.
void DrawShuffleIcon(HDC dc, RECT r, Rgb col) {
    const int cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
    const int hw = S(7), hh = S(4);
    HPEN pen = MakeRoundPen(std::max(1, S(2)), col);
    HGDIOBJ op = SelectObject(dc, pen);
    // Crossing curves approximated cleanly with rounded polylines
    POINT p1[4] = {{cx - hw, cy - hh}, {cx - S(2), cy - hh}, {cx + S(2), cy + hh}, {cx + hw, cy + hh}};
    POINT p2[4] = {{cx - hw, cy + hh}, {cx - S(2), cy + hh}, {cx + S(2), cy - hh}, {cx + hw, cy - hh}};
    Polyline(dc, p1, 4);
    Polyline(dc, p2, 4);
    // Arrowheads
    MoveToEx(dc, cx + hw - S(2), cy - hh - S(2), nullptr); LineTo(dc, cx + hw, cy - hh); LineTo(dc, cx + hw - S(2), cy - hh + S(2));
    MoveToEx(dc, cx + hw - S(2), cy + hh - S(2), nullptr); LineTo(dc, cx + hw, cy + hh); LineTo(dc, cx + hw - S(2), cy + hh + S(2));
    SelectObject(dc, op);
    DeleteObject(pen);
}

// Crisp vector Repeat/Replay icon for the On Repeat mix tile.
void DrawRepeatIcon(HDC dc, RECT r, Rgb col) {
    const int cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
    const int side = std::min<int>(r.right - r.left, r.bottom - r.top);
    const int rad = std::max(S(6), side * 22 / 100);
    const int lw = std::max(2, side >= S(80) ? S(3) : S(2));
    HPEN pen = MakeRoundPen(lw, col);
    HGDIOBJ op = SelectObject(dc, pen), ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
    RoundRect(dc, cx - rad, cy - rad * 7 / 10, cx + rad, cy + rad * 7 / 10, rad, rad);
    SelectObject(dc, op); SelectObject(dc, ob);
    DeleteObject(pen);
    const int ax = cx + rad * 2 / 5, ay = cy - rad * 7 / 10;
    POINT arr[3] = {{ax - lw, ay - lw * 2}, {ax + lw * 2, ay}, {ax - lw, ay + lw * 2}};
    FillPolyRgb(dc, arr, 3, Ref(col));
}

// Crisp small clock icon for the track table duration header.
void DrawClockIcon(HDC dc, RECT r, Rgb col) {
    const int cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
    const int rad = std::max(S(5), S(6));
    HPEN pen = MakeRoundPen(std::max(1, S(1)), col);
    HGDIOBJ op = SelectObject(dc, pen), ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
    Ellipse(dc, cx - rad, cy - rad, cx + rad + 1, cy + rad + 1);
    MoveToEx(dc, cx, cy - rad / 2 - 1, nullptr);
    LineTo(dc, cx, cy);
    LineTo(dc, cx + rad / 2, cy + 1);
    SelectObject(dc, op); SelectObject(dc, ob);
    DeleteObject(pen);
}

// Crisp Spotify green Pin icon for pinned playlists in Your Library.
void DrawPinIcon(HDC dc, RECT r, Rgb col) {
    const int cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
    HPEN pen = MakeRoundPen(std::max(1, S(1)), col);
    HBRUSH br = CreateSolidBrush(Ref(col));
    HGDIOBJ op = SelectObject(dc, pen), ob = SelectObject(dc, br);
    POINT head[4] = {{cx - S(1), cy - S(4)}, {cx + S(4), cy + S(1)}, {cx + S(1), cy + S(3)}, {cx - S(3), cy - S(1)}};
    Polygon(dc, head, 4);
    MoveToEx(dc, cx - S(1), cy + S(1), nullptr);
    LineTo(dc, cx - S(4), cy + S(4));
    SelectObject(dc, op); SelectObject(dc, ob);
    DeleteObject(pen); DeleteObject(br);
}

// Spotify Lyrics microphone icon + active green dot beneath.
void DrawLyricsMicIcon(HDC dc, RECT r, bool active, Rgb col) {
    const int cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2 - (active ? S(2) : 0);
    HPEN pen = MakeRoundPen(std::max(1, S(2)), col);
    HGDIOBJ op = SelectObject(dc, pen), ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
    // Capsule head
    RoundRect(dc, cx - S(3), cy - S(7), cx + S(4), cy + S(1), S(6), S(6));
    // Stand stem & base
    MoveToEx(dc, cx - S(5), cy - S(1), nullptr);
    LineTo(dc, cx - S(3), cy + S(3));
    LineTo(dc, cx + S(3), cy + S(3));
    LineTo(dc, cx + S(5), cy - S(1));
    MoveToEx(dc, cx, cy + S(3), nullptr);
    LineTo(dc, cx, cy + S(6));
    MoveToEx(dc, cx - S(3), cy + S(6), nullptr);
    LineTo(dc, cx + S(3), cy + S(6));
    SelectObject(dc, op); SelectObject(dc, ob);
    DeleteObject(pen);
    if (active) {
        const int d = std::max(3, S(4));
        FillSolid(dc, {cx - d / 2, r.bottom - d, cx - d / 2 + d, r.bottom}, Ref(P().accent));
    }
}

// Spotify Queue bars icon + active green dot beneath.
void DrawQueueBarsIcon(HDC dc, RECT r, bool active, Rgb col) {
    const int cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2 - (active ? S(2) : 0);
    const int w = S(12), t = std::max(2, S(2));
    const int x0 = cx - w / 2;
    // Top "next up" mini pill + two list bars beneath
    FillRoundRect(dc, {x0, cy - S(6), x0 + w, cy - S(6) + S(4)}, S(2), Ref(col));
    FillSolid(dc, {x0, cy + S(1), x0 + w, cy + S(1) + t}, Ref(col));
    FillSolid(dc, {x0, cy + S(5), x0 + w - S(2), cy + S(5) + t}, Ref(col));
    if (active) {
        const int d = std::max(3, S(4));
        FillSolid(dc, {cx - d / 2, r.bottom - d, cx - d / 2 + d, r.bottom}, Ref(P().accent));
    }
}

// Three crisp green equalizer bars for the active playing row.
void DrawEqBarsIcon(HDC dc, RECT r, Rgb col) {
    const int cx = (r.left + r.right) / 2, bot = (r.top + r.bottom) / 2 + S(5);
    const int bw = std::max(2, S(2)), gap = S(2);
    const int h[3] = {S(6), S(11), S(8)};
    const int x0 = cx - (3 * bw + 2 * gap) / 2;
    for (int i = 0; i < 3; ++i)
        FillSolid(dc, {x0 + i * (bw + gap), bot - h[i], x0 + i * (bw + gap) + bw, bot}, Ref(col));
}

// Crisp three-dots ("•••") button icon.
void DrawMoreDotsIcon(HDC dc, RECT r, Rgb col) {
    const int cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
    const int d = std::max(3, S(4)), sp = S(6);
    SetDCBrushColor(dc, Ref(col));
    HGDIOBJ ob = SelectObject(dc, GetStockObject(DC_BRUSH)), op = SelectObject(dc, GetStockObject(NULL_PEN));
    for (int i = -1; i <= 1; ++i)
        Ellipse(dc, cx + i * sp - d / 2, cy - d / 2, cx + i * sp + (d + 1) / 2, cy + (d + 1) / 2);
    SelectObject(dc, ob); SelectObject(dc, op);
}

// Spotify's signature diagonal purple-to-lavender Liked Songs tile with a crisp centered white heart.
void DrawLikedSongsArt(HDC dc, RECT r) {
    const int w = std::max(1, (int)(r.right - r.left)), h = std::max(1, (int)(r.bottom - r.top));
    const int gw = std::min(w, 64), gh = std::min(h, 64);
    std::vector<uint32_t> px((size_t)gw * (size_t)gh);
    for (int y = 0; y < gh; ++y) {
        for (int x = 0; x < gw; ++x) {
            const double t = std::clamp((x / (double)gw + y / (double)gh) * 0.5, 0.0, 1.0);
            px[(size_t)y * (size_t)gw + (size_t)x] = t < 0.55 ? BlendRgb(0x450AF5, 0x7A6FF0, t / 0.55)
                                                              : BlendRgb(0x7A6FF0, 0xB8E3D8, (t - 0.55) / 0.45);
        }
    }
    BITMAPINFO bi{};
    bi.bmiHeader = {sizeof(BITMAPINFOHEADER), gw, -gh, 1, 32, BI_RGB};
    SetStretchBltMode(dc, HALFTONE);
    StretchDIBits(dc, r.left, r.top, w, h, 0, 0, gw, gh, px.data(), &bi, DIB_RGB_COLORS, SRCCOPY);
    const int side = std::min(w, h);
    const int hs = std::clamp(side * 45 / 100, S(14), S(64));
    RECT hr{(r.left + r.right - hs) / 2, (r.top + r.bottom - hs) / 2,
            (r.left + r.right + hs) / 2, (r.top + r.bottom + hs) / 2};
    DrawHeartIcon(dc, hr, true, 0xFFFFFF);
}

// Real Spotify Browse / Genre card: vibrant smooth gradient, bold white title at top-left,
// and a stylish angled vinyl/album graphic peeking at the bottom-right (no giant single letters!).
void DrawGenreCardArt(HDC dc, RECT r, const std::wstring& title, Rgb tint) {
    const Rgb hi = BlendRgb(tint, 0xFFFFFF, 0.12);
    const Rgb lo = BlendRgb(tint, 0x000000, 0.34);
    FillGradientDiag(dc, r, hi, lo);

    // Subtle decorative tilted record sleeve in bottom-right corner
    const int w = (int)(r.right - r.left), h = (int)(r.bottom - r.top);
    const int sq = std::max(S(32), std::min(w, h) * 46 / 100);
    const int bx = r.right - sq * 72 / 100, by = r.bottom - sq * 72 / 100;
    POINT tilt[4] = {
        {bx + sq / 6, by},
        {bx + sq + sq / 6, by + sq / 5},
        {bx + sq - sq / 10, by + sq + sq / 5},
        {bx - sq / 10, by + sq},
    };
    const Rgb sleeve = BlendRgb(tint, 0x000000, 0.48);
    SetDCBrushColor(dc, Ref(sleeve));
    SetDCPenColor(dc, Ref(BlendRgb(tint, 0xFFFFFF, 0.20)));
    HGDIOBJ ob = SelectObject(dc, GetStockObject(DC_BRUSH)), op = SelectObject(dc, GetStockObject(DC_PEN));
    Polygon(dc, tilt, 4);
    // Inner bright disc emblem on the tilted sleeve
    const int dcx = bx + sq / 2, dcy = by + sq * 58 / 100, dr = std::max(S(8), sq / 4);
    SetDCBrushColor(dc, Ref(BlendRgb(tint, 0xFFFFFF, 0.35)));
    SelectObject(dc, GetStockObject(NULL_PEN));
    Ellipse(dc, dcx - dr, dcy - dr, dcx + dr, dcy + dr);
    SelectObject(dc, ob); SelectObject(dc, op);

    RECT tr{r.left + S(12), r.top + S(12), r.right - S(12), r.bottom - S(12)};
    DrawTxtWrap(dc, title.c_str(), tr, 0xFFFFFF, s_sp && s_sp->fontGenre ? s_sp->fontGenre : g.fontBold);
}

void DrawMagnifierIcon(HDC dc, RECT r, COLORREF col) {
    const int cx = (r.left + r.right) / 2 - S(1), cy = (r.top + r.bottom) / 2 - S(1);
    const int rad = std::max(S(4), std::min<int>(r.right - r.left, r.bottom - r.top) / 4);
    HPEN pen = CreatePen(PS_SOLID, std::max(1, S(2)), col);
    HGDIOBJ op = SelectObject(dc, pen), ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
    Ellipse(dc, cx - rad, cy - rad, cx + rad + 1, cy + rad + 1);
    MoveToEx(dc, cx + rad - S(1), cy + rad - S(1), nullptr);
    LineTo(dc, cx + rad + S(3), cy + rad + S(3));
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
                bool circular = false, Rgb tint = kNoRgb, bool likedStyle = false, bool editorial = false, int radius = 6,
                const TrackId collage[4] = nullptr, bool isGenre = false) {
    const int saved = SaveDC(dc);
    HRGN rgn = circular ? CreateEllipticRgn(r.left, r.top, r.right, r.bottom)
                        : CreateRoundRectRgn(r.left, r.top, r.right + 1, r.bottom + 1, S(radius) * 2, S(radius) * 2);
    if (rgn) SelectClipRgn(dc, rgn);

    if (likedStyle) {
        DrawLikedSongsArt(dc, r);
    } else if (isGenre) {
        DrawGenreCardArt(dc, r, name, tint != kNoRgb ? tint : 0x503750);
    } else {
        // Check for a 4-cover Spotify 2x2 playlist mosaic first when collage tracks are provided.
        const ArtImage* imgs[4] = {};
        int loaded = 0;
        if (collage && !circular) {
            for (int i = 0; i < 4 && collage[i] != kNone; ++i) {
                imgs[i] = LookupCover(LocalCoverKey(collage[i]), collage[i]);
                if (imgs[i] && !imgs[i]->Empty()) ++loaded;
            }
        }
        if (loaded == 4) {
            const int mx = (r.left + r.right) / 2, my = (r.top + r.bottom) / 2;
            DrawCoverArt(dc, {r.left, r.top, mx, my}, *imgs[0]);
            DrawCoverArt(dc, {mx, r.top, r.right, my}, *imgs[1]);
            DrawCoverArt(dc, {r.left, my, mx, r.bottom}, *imgs[2]);
            DrawCoverArt(dc, {mx, my, r.right, r.bottom}, *imgs[3]);
        } else {
            const ArtImage* img = LookupCover(coverKey, tr);
            if (!img && collage) {
                for (int i = 0; i < 4; ++i) if (imgs[i] && !imgs[i]->Empty()) { img = imgs[i]; break; }
            }
            if (img && !img->Empty()) {
                DrawCoverArt(dc, r, *img);
            } else if (tint != kNoRgb) {
                const Rgb hi = BlendRgb(tint, 0xFFFFFF, 0.16);
                const Rgb lo = BlendRgb(tint, 0x000000, 0.36);
                FillGradientDiag(dc, r, hi, lo);
                if (!editorial) {
                    if (SameLoose(ToUtf8(name), "On Repeat")) DrawRepeatIcon(dc, r, 0xE8FFF2);
                    else DrawMusicNoteIcon(dc, r, BlendRgb(TextOn(tint), tint, 0.25));
                }
            } else {
                const Rgb hi = 0x2E2E2E, lo = 0x1A1A1A;
                FillGradientDiag(dc, r, hi, lo);
                DrawMusicNoteIcon(dc, r, 0x8C8C8C);
            }
        }
        // Spotify-style colored side bar + dark gradient scrim + bold label on Made For You mixes
        if (editorial && (r.bottom - r.top) >= S(90)) {
            const Rgb barCol = tint != kNoRgb ? tint : P().accent;
            RECT scrim{r.left, r.bottom - S(42), r.right, r.bottom};
            FillGradientV(dc, scrim, BlendRgb(0x000000, barCol, 0.14), BlendRgb(0x000000, barCol, 0.30));
            FillSolid(dc, {r.left, r.bottom - S(6), r.right, r.bottom}, Ref(barCol));
            FillSolid(dc, {r.left, r.bottom - S(34), r.left + S(5), r.bottom - S(12)}, Ref(barCol));
            RECT lbl{r.left + S(12), r.bottom - S(36), r.right - S(8), r.bottom - S(10)};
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
                     Rgb tint, bool active, bool hov, bool circular = false, bool likedStyle = false, bool pinned = false,
                     const TrackId collage[4] = nullptr) {
    if (active || hov) FillRoundRect(dc, row, S(6), Ref(active ? P().select : P().hover));
    const int artSz = S(46);
    RECT art{row.left + S(8), row.top + (row.bottom - row.top - artSz) / 2,
             row.left + S(8) + artSz, row.top + (row.bottom - row.top + artSz) / 2};
    DrawArtBox(dc, art, ck, tr, title, circular, tint, likedStyle, false, 4, collage);
    const int tx = art.right + S(12);
    DrawTxt(dc, title, {tx, row.top + S(7), row.right - S(8), row.top + S(27)},
            DT_LEFT | DT_END_ELLIPSIS, active ? P().playing : P().text,
            s_sp && s_sp->fontCard ? s_sp->fontCard : g.fontBold);
    int sx = tx;
    if (pinned) {
        DrawPinIcon(dc, {sx, row.top + S(31), sx + S(12), row.top + S(43)}, P().accent);
        sx += S(15);
    }
    DrawTxt(dc, sub, {sx, row.top + S(27), row.right - S(8), row.bottom - S(6)},
            DT_LEFT | DT_END_ELLIPSIS, P().sub, s_sp && s_sp->fontSmall ? s_sp->fontSmall : g.font);
}

void PaintSpotifyNav(HDC dc, RECT rc) {
    SpotifyState& s = Sp();
    EnsurePinnedLoaded();
    FillSolid(dc, rc, Ref(P().bg));
    SetBkMode(dc, TRANSPARENT);
    s.navHits.clear();
    const PageEntry* cur = CurrentPage();
    const PageKind ck = cur ? cur->kind : PageKind::Home;
    const int pad = S(14);
    int y = S(14) - s.navScroll;
    const int startY = y;

    // Header: "Your Library" + crisp centered "+" (Create playlist)
    {
        DrawTxt(dc, L"Your Library", {pad, y, rc.right - S(46), y + S(28)}, DT_LEFT, P().text,
                s.fontCard ? s.fontCard : g.fontBold);
        RECT addBtn{rc.right - S(38), y, rc.right - S(10), y + S(28)};
        const int idx = (int)s.navHits.size();
        if (s.navHover == idx) FillAACircle(dc, addBtn, P().hover, P().bg);
        DrawPlusIcon(dc, addBtn, s.navHover == idx ? P().text : P().sub);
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
    std::wstring favSub = L"Playlist \x2022 " + SongCountLabel(favCount);

    const int rowH = S(58);
    auto pushItem = [&](const wchar_t* title, const wchar_t* sub, const std::string& cov, TrackId tr, Rgb tint,
                        bool active, uint8_t kind, int idx, bool circ = false, bool liked = false, bool pinned = false,
                        const TrackId collage[4] = nullptr) {
        if (y + rowH >= 0 && y <= rc.bottom) {
            RECT row{S(6), y, rc.right - S(10), y + rowH};
            PaintNavLibItem(dc, row, title, sub, cov, tr, tint, active, s.navHover == (int)s.navHits.size(),
                            circ, liked, pinned, collage);
            s.navHits.push_back({row, kind, idx});
        }
        y += rowH + S(2);
    };

    const bool showPlaylists = cordinalUi || s.navFilter == 0 || s.navFilter == 1;
    const bool showArtists = cordinalUi || s.navFilter == 0 || s.navFilter == 2;
    const bool showAlbums = cordinalUi || s.navFilter == 0 || s.navFilter == 3;

    // 1. Pinned Liked Songs + user-pinned playlists (up to 3) right at the top, just like Spotify!
    if (showPlaylists) {
        pushItem(L"Liked Songs", favSub.c_str(), "", kNone, 0x5B3CE6,
                 cur && cur->kind == PageKind::Playlist && cur->playlistIndex < 0 && cur->mix == MixPreset::Favorites && !cur->flags,
                 1, 0, false, true, true);
        for (int i = 1; i < (int)g.playlists.size(); ++i) {
            const Playlist& pl = g.playlists[i];
            if (pl.kind == PlaylistKind::NowPlaying || pl.kind == PlaylistKind::Inbox || pl.name == L"Favorites") continue;
            if (!IsPinnedPlaylist(pl.name)) continue;
            size_t cnt = 0;
            TrackId col[4]{kNone, kNone, kNone, kNone};
            TrackId rep = FirstPlaylistTrack(pl, &cnt, col);
            std::wstring sub = (cordinalUi && pl.kind == PlaylistKind::Auto) ? L"Auto-playlist" : L"Playlist";
            if (cnt > 0) sub += L" \x2022 " + SongCountLabel(cnt);
            pushItem(pl.name.c_str(), sub.c_str(), rep != kNone ? LocalCoverKey(rep) : "", rep, kNoRgb,
                     cur && cur->kind == PageKind::Playlist && cur->playlistIndex == i, 3, i, false, false, true, col);
        }
    }

    // 2. Top local artists (circular portraits)
    if (showArtists) {
        const size_t maxArt = (!cordinalUi && s.navFilter == 2) ? s.navArtists.size() : 3;
        for (size_t i = 0; i < s.navArtists.size() && i < maxArt; ++i) {
            const Card& art = s.navArtists[i];
            std::wstring wt = FromUtf8(art.t.title);
            pushItem(wt.c_str(), L"Artist", CardCoverKey(art), art.coverTrack, kNoRgb,
                     cur && cur->kind == PageKind::Artist && SameLoose(cur->artist, art.t.title), 5, (int)i, true);
        }
    }

    // 3. On Repeat mix & unpinned User/Auto playlists (with 2x2 album collages!)
    if (showPlaylists) {
        TrackId mixCol[4]{kNone, kNone, kNone, kNone};
        TrackId repMix = FirstMixTrack(MixPreset::OnRepeat, mixCol);
        pushItem(L"On Repeat", cordinalUi ? L"Mix \x2022 Made for you" : L"Playlist \x2022 Made for you",
                 repMix != kNone ? LocalCoverKey(repMix) : "", repMix, 0x1A6B4A,
                 cur && cur->kind == PageKind::Playlist && cur->playlistIndex < 0 && cur->mix == MixPreset::OnRepeat && !cur->flags,
                 2, (int)MixPreset::OnRepeat, false, false, false, mixCol);

        for (int i = 1; i < (int)g.playlists.size(); ++i) {
            const Playlist& pl = g.playlists[i];
            if (pl.kind == PlaylistKind::NowPlaying || pl.kind == PlaylistKind::Inbox || pl.name == L"Favorites") continue;
            if (IsPinnedPlaylist(pl.name)) continue;
            size_t cnt = 0;
            TrackId col[4]{kNone, kNone, kNone, kNone};
            TrackId rep = FirstPlaylistTrack(pl, &cnt, col);
            std::wstring sub = (cordinalUi && pl.kind == PlaylistKind::Auto) ? L"Auto-playlist" : L"Playlist";
            if (cnt > 0) sub += L" \x2022 " + SongCountLabel(cnt);
            pushItem(pl.name.c_str(), sub.c_str(), rep != kNone ? LocalCoverKey(rep) : "", rep, kNoRgb,
                     cur && cur->kind == PageKind::Playlist && cur->playlistIndex == i, 3, i, false, false, false, col);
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
    const int maxS = std::max(0, s.navContentH - (int)rc.bottom);
    if (s.navScroll > maxS) s.navScroll = maxS;
    if (maxS > 0) {
        const int sbW = S(6), trH = std::max(1, (int)rc.bottom - S(16));
        const int thH = std::max(S(28), trH * (int)rc.bottom / std::max(1, s.navContentH));
        const int thY = S(8) + (trH - thH) * s.navScroll / maxS;
        FillRoundRect(dc, {rc.right - sbW - S(2), thY, rc.right - S(2), thY + thH}, sbW, Ref(0x3A3A3A));
    }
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
    const TrackId* colPtr = c.collage[0] != kNone ? c.collage : nullptr;
    DrawArtBox(dc, art, CardCoverKey(c), c.coverTrack, wt, c.circular, c.tint, c.likedStyle, c.editorialBadge, 6, colPtr, c.isGenre);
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
    DrawTxt(dc, s.shelfTitles[si].c_str(), {pad, y, w - pad - S(76), y + S(30)}, DT_LEFT | DT_END_ELLIPSIS,
            P().text, s.fontH2 ? s.fontH2 : g.fontBold);
    if (maxOff > 0) {
        const int btnSz = S(28);
        RECT rR{w - pad - btnSz, y + S(1), w - pad, y + S(1) + btnSz};
        RECT rL{rR.left - btnSz - S(6), y + S(1), rR.left - S(6), y + S(1) + btnSz};
        const bool canL = s.shelfOffset[si] > 0, canR = s.shelfOffset[si] < maxOff;
        const bool hovL = canL && PtInRect(&rL, s.mouse) != FALSE;
        const bool hovR = canR && PtInRect(&rR, s.mouse) != FALSE;
        FillAACircle(dc, rL, hovL ? 0x333333 : canL ? P().surface2 : 0x1A1A1A, P().bg);
        FillAACircle(dc, rR, hovR ? 0x333333 : canR ? P().surface2 : 0x1A1A1A, P().bg);
        DrawChevronIcon(dc, rL, true, canL ? P().text : 0x505050);
        DrawChevronIcon(dc, rR, false, canR ? P().text : 0x505050);
        if (canL) s.hits.push_back({rL, HitZone::ShelfLeft, si, 0});
        if (canR) s.hits.push_back({rR, HitZone::ShelfRight, si, 0});
    }
    y += S(34);
    int x = pad - S(10);  // align cover art flush with heading pad
    for (int i = s.shelfOffset[si]; i < (int)cards.size() && x + cardW <= w - pad + S(24); ++i) {
        PaintCard(dc, {x, y, x + cardW, y + cardH}, cards[i], si, i);
        x += cardW + gap;
    }
    y += cardH + S(22);
}

std::vector<int> VisiblePageTrackOrder() {
    SpotifyState& s = Sp();
    std::vector<int> order;
    order.reserve(s.pageTracks.size());
    const std::string filt = LowerAscii(ToUtf8(s.playlistFilter));
    for (int i = 0; i < (int)s.pageTracks.size(); ++i) {
        if (!filt.empty()) {
            const auto& t = s.pageTracks[i].t;
            if (LowerAscii(t.title).find(filt) == std::string::npos &&
                LowerAscii(t.artist).find(filt) == std::string::npos &&
                LowerAscii(t.album).find(filt) == std::string::npos)
                continue;
        }
        order.push_back(i);
    }
    if (s.sortCol > 0 && order.size() > 1) {
        const PageEntry* cur = CurrentPage();
        const bool sortByAlbum = !cur || cur->kind != PageKind::Album;
        auto less = [&](int a, int b) {
            const auto& ta = s.pageTracks[a].t;
            const auto& tb = s.pageTracks[b].t;
            int cmp = 0;
            if (s.sortCol == 1) cmp = LowerAscii(ta.title).compare(LowerAscii(tb.title));
            else if (s.sortCol == 2) cmp = sortByAlbum ? LowerAscii(ta.album).compare(LowerAscii(tb.album))
                                                       : LowerAscii(ta.artist).compare(LowerAscii(tb.artist));
            else if (s.sortCol == 3) cmp = (ta.durationSec < tb.durationSec) ? -1 : (ta.durationSec > tb.durationSec ? 1 : 0);
            return s.sortAsc ? (cmp < 0) : (cmp > 0);
        };
        for (size_t i = 1; i < order.size(); ++i) {
            int val = order[i];
            size_t j = i;
            while (j > 0 && less(val, order[j - 1])) { order[j] = order[j - 1]; --j; }
            order[j] = val;
        }
    }
    return order;
}

void PaintTrackTable(HDC dc, int& y, int w, int pad) {
    SpotifyState& s = Sp();
    HFONT sm = s.fontSmall ? s.fontSmall : g.font;
    const PageEntry* cur = CurrentPage();
    const bool isAlbum = cur && cur->kind == PageKind::Album;
    const bool isLikedPage = cur && cur->kind == PageKind::Playlist && cur->playlistIndex < 0 &&
                             cur->mix == MixPreset::Favorites && !cur->flags;
    const bool showThumb = !isAlbum;
    const bool sortable = cur && (cur->kind == PageKind::Playlist || cur->kind == PageKind::Album);
    const bool localPage = !s.pageTracks.empty() && s.pageAllOwned;
    const bool showDlCol = !localPage;
    const bool showAlbumCol = showThumb && w >= S(620);
    const int rowH = showThumb ? S(54) : S(44);
    const int artSz = S(40);

    // Compute aligned column boundaries shared between the header and every row.
    const int rightEdge = w - pad;
    const int moreL = rightEdge - S(30);
    const int timeR = moreL - S(4), timeL = timeR - S(56);
    const int dlR = showDlCol ? timeL - S(4) : timeL;
    const int dlL = showDlCol ? dlR - S(26) : dlR;
    const int heartR = dlL - S(6), heartL = heartR - S(26);
    const int numL = pad + S(8), numR = pad + S(38);
    const int titleL = numR + S(8);
    const int bodyR = heartL - S(10);
    const int albumL = showAlbumCol ? titleL + std::clamp((bodyR - titleL) * 56 / 100, S(200), S(480)) : bodyR;
    const int titleR = showAlbumCol ? albumL - S(16) : bodyR;

    RECT hNum{numL, y, numR, y + S(22)};
    RECT hTitle{titleL, y, titleR, y + S(22)};
    RECT hAlbum{albumL, y, bodyR, y + S(22)};
    RECT hTime{timeL, y, timeR, y + S(22)};

    auto hdrLabel = [&](const wchar_t* base, int col) {
        std::wstring out(base);
        if (s.sortCol == col) out += s.sortAsc ? L" \x25B4" : L" \x25BE";
        return out;
    };
    DrawTxt(dc, L"#", hNum, DT_CENTER, s.sortCol == 0 && sortable ? P().text : P().faint, sm);
    DrawTxt(dc, hdrLabel(L"Title", 1).c_str(), hTitle, DT_LEFT, s.sortCol == 1 ? P().accent : P().faint, sm);
    if (showAlbumCol)
        DrawTxt(dc, hdrLabel(L"Album", 2).c_str(), hAlbum, DT_LEFT, s.sortCol == 2 ? P().accent : P().faint, sm);
    if (s.sortCol == 3)
        DrawTxt(dc, hdrLabel(L"Time", 3).c_str(), hTime, DT_RIGHT, P().accent, sm);
    else
        DrawClockIcon(dc, {hTime.right - S(16), hTime.top + S(3), hTime.right, hTime.bottom - S(3)}, P().faint);
    if (sortable) {
        s.hits.push_back({hNum, HitZone::SortHeader, 0, 0});
        s.hits.push_back({hTitle, HitZone::SortHeader, 1, 0});
        if (showAlbumCol) s.hits.push_back({hAlbum, HitZone::SortHeader, 2, 0});
        s.hits.push_back({hTime, HitZone::SortHeader, 3, 0});
    }
    y += S(24);
    FillSolid(dc, {pad, y, w - pad, y + 1}, Ref(P().border));
    y += S(8);

    const auto order = VisiblePageTrackOrder();
    if (order.empty()) {
        const wchar_t* msg = !s.playlistFilter.empty()
            ? L"No songs in this playlist match your filter."
            : isLikedPage
                ? L"Songs you like will appear here. Click the heart on any song to save it."
                : (cur && cur->kind == PageKind::Playlist)
                    ? L"This playlist is empty. Add songs from Recommended below or right-click any track."
                    : nullptr;
        if (msg) {
            DrawTxt(dc, msg, {pad + S(8), y + S(4), w - pad, y + S(32)}, DT_LEFT | DT_END_ELLIPSIS, P().sub, g.font);
            y += S(40);
        }
        return;
    }

    for (size_t vi = 0; vi < order.size(); ++vi) {
        const int idx = order[vi];
        const TrackRow& r = s.pageTracks[idx];
        RECT rr{pad, y, w - pad, y + rowH};
        const bool hov = PtInRect(&rr, s.mouse) != FALSE;
        const bool isPlay = g.playing != kNone &&
                            ((r.localId != kNone && g.playing == r.localId) ||
                             (r.localId == kNone && !r.t.title.empty() && g_lib.Contains(g.playing) &&
                              SameLoose(g_lib.View(g_lib[g.playing].title), r.t.title)));
        if (hov) FillRoundRect(dc, rr, S(6), Ref(P().hover));

        RECT cNum{numL, rr.top, numR, rr.bottom};
        RECT cMore{moreL, rr.top + (rowH - S(26)) / 2, rightEdge - S(4), rr.top + (rowH + S(26)) / 2};
        RECT cTime{timeL, rr.top, timeR, rr.bottom};
        RECT cDl{dlL, rr.top + (rowH - S(24)) / 2, dlR, rr.top + (rowH + S(24)) / 2};
        RECT cHeart{heartL, rr.top + (rowH - S(24)) / 2, heartR, rr.top + (rowH + S(24)) / 2};

        if (isPlay && !hov) {
            DrawEqBarsIcon(dc, cNum, P().playing);
        } else if (hov) {
            DrawPlayTri(dc, {cNum.left, rr.top + (rowH - S(26)) / 2, cNum.right, rr.top + (rowH + S(26)) / 2},
                        Ref(isPlay ? P().playing : P().text));
        } else {
            std::wstring num = std::to_wstring(r.trackNo ? r.trackNo : (unsigned)(vi + 1));
            DrawTxt(dc, num.c_str(), cNum, DT_CENTER, P().sub, g.font);
        }

        int textL = titleL;
        std::wstring wt = FromUtf8(r.t.title), wa = FromUtf8(r.t.artist), walb = FromUtf8(r.t.album);
        if (showThumb) {
            RECT ar{titleL, rr.top + (rowH - artSz) / 2, titleL + artSz, rr.top + (rowH + artSz) / 2};
            std::string ck = r.localId != kNone ? LocalCoverKey(r.localId)
                                                : (r.t.ThumbnailUrl().empty() ? "" : "url:" + r.t.ThumbnailUrl());
            DrawArtBox(dc, ar, ck, r.localId, wt, false, kNoRgb, false, false, 4);
            textL = ar.right + S(12);
        }
        const int textTop = rr.top + (showThumb ? S(7) : S(4));
        const int textMid = rr.top + (showThumb ? S(28) : S(23));
        const int textBot = rr.bottom - (showThumb ? S(6) : S(4));
        DrawTxt(dc, wt.c_str(), {textL, textTop, titleR, textMid},
                DT_LEFT | DT_END_ELLIPSIS, isPlay ? P().playing : P().text, s.fontCard ? s.fontCard : g.fontBold);

        // Clickable artist name on the second line (plus album only when narrow & non-duplicate).
        const int maxArtistW = std::max(0, titleR - textL);
        int artW = !wa.empty() ? std::min<int>(MeasureTextW(dc, wa.c_str(), sm) + S(2), maxArtistW) : 0;
        RECT cArtist{textL, textMid, textL + artW, textBot};
        const bool hovArtist = !r.t.artist.empty() && PtInRect(&cArtist, s.mouse) != FALSE;
        if (!wa.empty()) {
            DrawTxt(dc, wa.c_str(), cArtist, DT_LEFT | DT_END_ELLIPSIS, hovArtist ? P().text : P().sub, sm);
            if (hovArtist) FillSolid(dc, {cArtist.left, cArtist.bottom - S(2), cArtist.right, cArtist.bottom - S(1)}, Ref(P().text));
        }
        if (!showAlbumCol && !isAlbum && !r.t.album.empty() && !SameLoose(r.t.album, r.t.title) && cArtist.right + S(12) < titleR) {
            std::wstring albPart = (wa.empty() ? L"" : L" \x2022 ") + walb;
            DrawTxt(dc, albPart.c_str(), {cArtist.right, textMid, titleR, textBot},
                    DT_LEFT | DT_END_ELLIPSIS, P().sub, sm);
        }

        // Dedicated aligned Album column on Playlist / Artist / Search pages.
        RECT cAlbum{};
        if (showAlbumCol && !r.t.album.empty()) {
            const int aw = std::min<int>(MeasureTextW(dc, walb.c_str(), sm) + S(2), std::max(0, bodyR - albumL));
            cAlbum = {albumL, rr.top + (rowH - S(20)) / 2, albumL + aw, rr.top + (rowH + S(20)) / 2};
            const bool hovAlb = PtInRect(&cAlbum, s.mouse) != FALSE;
            DrawTxt(dc, walb.c_str(), cAlbum, DT_LEFT | DT_END_ELLIPSIS, hovAlb ? P().text : P().sub, sm);
            if (hovAlb) FillSolid(dc, {cAlbum.left, cAlbum.bottom - S(2), cAlbum.right, cAlbum.bottom - S(1)}, Ref(P().text));
        }

        // Dedicated Likes heart column: always visible green heart when liked, outlined heart on hover.
        const bool hovHeart = PtInRect(&cHeart, s.mouse) != FALSE;
        if (r.favorite || hov) {
            DrawHeartIcon(dc, {cHeart.left + S(3), cHeart.top + S(3), cHeart.right - S(3), cHeart.bottom - S(3)},
                          r.favorite, r.favorite ? (hovHeart ? P().accent2 : P().accent) : (hovHeart ? P().text : P().sub));
        }

        // Download / ownership indicator only on online/mixed pages so local playlists stay clean.
        DlState dlSt = DlState::Queued; int dlPct = 0;
        const bool hasDl = !r.t.id.empty() && FindDownloadState(TrackKey(r.t), dlSt, dlPct);
        if (showDlCol || (hasDl && (dlSt == DlState::Queued || dlSt == DlState::Downloading || dlSt == DlState::Failed))) {
            if (hasDl && (dlSt == DlState::Queued || dlSt == DlState::Downloading))
                DrawProgressRing(dc, {cDl.left + S(2), cDl.top + S(2), cDl.right - S(2), cDl.bottom - S(2)}, dlPct);
            else if (r.owned && showDlCol)
                DrawTxt(dc, L"\x2713", cDl, DT_CENTER, P().sub, g.fontBold);
            else if (!r.owned && (hov || hasDl))
                DrawTxt(dc, L"\x2193", cDl, DT_CENTER, dlSt == DlState::Failed ? P().error : P().sub, g.fontBold);
        }

        std::wstring dur = FormatSec(r.t.durationSec);
        DrawTxt(dc, dur.c_str(), cTime, DT_RIGHT, P().sub, g.font);
        if (hov) DrawMoreDotsIcon(dc, cMore, PtInRect(&cMore, s.mouse) ? P().text : P().sub);

        s.hits.push_back({rr, HitZone::RowPlay, idx, 0});
        if (!r.t.artist.empty() && artW > 0) s.hits.push_back({cArtist, HitZone::RowArtist, idx, 0});
        if (showAlbumCol && !r.t.album.empty() && !IsRectEmpty(&cAlbum)) s.hits.push_back({cAlbum, HitZone::RowAlbum, idx, 0});
        s.hits.push_back({cHeart, HitZone::RowHeart, idx, 0});
        if (!r.owned && showDlCol) s.hits.push_back({cDl, HitZone::RowDownload, idx, 0});
        s.hits.push_back({cMore, HitZone::RowMore, idx, 0});
        y += rowH;
    }
}

void PaintHero(HDC dc, int& y, int w, int pad, const wchar_t* badge, bool circularArt, bool showDl, const wchar_t* dlLabel) {
    SpotifyState& s = Sp();
    double hue = s.heroHue;
    LookupCover(s.heroCoverKey, s.heroCoverTrack, &hue, true);
    if (hue >= 0 && !IsAchromaticCover(hue)) s.heroHue = hue;
    const PageEntry* cur = CurrentPage();
    const bool likedHero = cur && cur->kind == PageKind::Playlist && cur->playlistIndex < 0 &&
                           cur->mix == MixPreset::Favorites && !cur->flags;
    Rgb accentBase = likedHero ? 0x5B3CE6 : (s.heroHue >= 0 ? HsvColor(s.heroHue, 0.56, 0.46) : P().accent);
    Rgb topCol = BlendRgb(P().bg, accentBase, likedHero ? 0.68 : 0.60);
    const int heroH = S(224);
    const int playSz = S(56);
    // Seamless Spotify wash extending behind both the cover header AND the action buttons row.
    const int washH = heroH + playSz + S(44);
    FillGradientV(dc, {0, y, w, y + washH}, topCol, P().bg);

    const int artSz = S(176);
    RECT art{pad, y + S(24), pad + artSz, y + S(24) + artSz};
    // Soft concentric drop shadow beneath the hero cover art.
    for (int sh = 3; sh >= 1; --sh) {
        const Rgb shCol = BlendRgb(topCol, 0x000000, sh == 3 ? 0.16 : sh == 2 ? 0.28 : 0.40);
        RECT srSh{art.left - sh * S(2), art.top + sh * S(2), art.right + sh * S(2), art.bottom + sh * S(4)};
        if (circularArt) {
            SetDCBrushColor(dc, Ref(shCol));
            HGDIOBJ ob = SelectObject(dc, GetStockObject(DC_BRUSH)), op = SelectObject(dc, GetStockObject(NULL_PEN));
            Ellipse(dc, srSh.left, srSh.top, srSh.right, srSh.bottom);
            SelectObject(dc, ob); SelectObject(dc, op);
        } else {
            FillRoundRect(dc, srSh, S(8 + sh * 2), Ref(shCol));
        }
    }
    const TrackId* colPtr = s.heroCollage[0] != kNone ? s.heroCollage : nullptr;
    DrawArtBox(dc, art, s.heroCoverKey, s.heroCoverTrack, s.heroTitle, circularArt,
               s.heroHue >= 0 ? HsvColor(s.heroHue, 0.4, 0.32) : kNoRgb, likedHero, false, 6, colPtr);

    const int tx = art.right + S(24);
    DrawTxt(dc, badge, {tx, y + S(48), w - pad, y + S(64)}, DT_LEFT, P().text, s.fontSmall ? s.fontSmall : g.fontBold);
    s.renameBoxRc = {tx, y + S(68), w - pad, y + S(122)};
    if (!(s.renameEdit && IsWindowVisible(s.renameEdit))) {
        DrawTxt(dc, s.heroTitle.c_str(), s.renameBoxRc, DT_LEFT | DT_END_ELLIPSIS, P().text, s.fontH1 ? s.fontH1 : g.fontBold);
    }
    int my = y + S(128);
    if (!s.heroSub.empty()) {
        RECT sr{tx, my, w - pad, my + S(22)};
        DrawTxt(dc, s.heroSub.c_str(), sr, DT_LEFT | DT_END_ELLIPSIS, P().text, s.fontCard ? s.fontCard : g.fontBold);
        if (!s.heroArtistName.empty() && cur && cur->kind == PageKind::Album)
            s.hits.push_back({sr, HitZone::HeroArtist, 0, 0});
        my += S(25);
    }
    DrawTxt(dc, s.heroMeta.c_str(), {tx, my, w - pad, my + S(22)}, DT_LEFT | DT_END_ELLIPSIS, BlendRgb(P().text, P().sub, 0.65), g.font);
    y += heroH + S(14);

    // Check if the actively playing track belongs to this page so the hero button shows Pause.
    bool pagePlaying = false;
    if (g.playing != kNone && !g.engine.Paused()) {
        for (const TrackRow& r : s.pageTracks) {
            if (r.localId != kNone && r.localId == g.playing) { pagePlaying = true; break; }
        }
    }
    const Rgb playBg = BlendRgb(topCol, P().bg, std::clamp((double)(heroH + S(14) + playSz / 2) / washH, 0.0, 1.0));
    RECT playRc{pad, y, pad + playSz, y + playSz};
    FillAACircle(dc, playRc, PtInRect(&playRc, s.mouse) ? P().accent2 : P().accent, playBg);
    if (pagePlaying) DrawPauseBars(dc, playRc, Ref(TextOn(P().accent)));
    else DrawPlayTri(dc, playRc, Ref(TextOn(P().accent)));
    s.hits.push_back({playRc, HitZone::HeroPlay, 0, 0});

    int ax = playRc.right + S(18);
    RECT shRc{ax, y + S(10), ax + S(108), y + playSz - S(10)};
    const bool hovSh = PtInRect(&shRc, s.mouse) != FALSE;
    FillRoundRect(dc, shRc, shRc.bottom - shRc.top, Ref(hovSh ? P().select : P().surface2),
                  Ref(g.shuffle ? P().accent : P().border));
    const Rgb shInk = g.shuffle ? P().accent : P().text;
    DrawShuffleIcon(dc, {shRc.left + S(12), shRc.top + S(4), shRc.left + S(32), shRc.bottom - S(4)}, shInk);
    DrawTxt(dc, L"Shuffle", {shRc.left + S(32), shRc.top, shRc.right - S(10), shRc.bottom}, DT_CENTER, shInk, g.fontBold);
    s.hits.push_back({shRc, HitZone::HeroShuffle, 0, 0});
    ax = shRc.right + S(10);

    if (showDl) {
        RECT dlRc{ax, y + S(10), ax + S(146), y + playSz - S(10)};
        FillRoundRect(dc, dlRc, dlRc.bottom - dlRc.top, Ref(!s.pageAllOwned && PtInRect(&dlRc, s.mouse) ? P().select : P().surface2),
                      Ref(s.pageAllOwned ? P().accent : P().border));
        DrawTxt(dc, s.pageAllOwned ? L"In library \x2713" : dlLabel, dlRc, DT_CENTER, s.pageAllOwned ? P().accent : P().text, g.fontBold);
        if (!s.pageAllOwned) s.hits.push_back({dlRc, HitZone::HeroDownload, 0, 0});
        ax = dlRc.right + S(10);
    }

    if (cur && cur->kind == PageKind::Artist && !s.heroArtistName.empty()) {
        RECT infoRc{ax, y + S(10), ax + S(124), y + playSz - S(10)};
        FillRoundRect(dc, infoRc, infoRc.bottom - infoRc.top, Ref(PtInRect(&infoRc, s.mouse) ? P().select : P().surface2), Ref(P().border));
        DrawTxt(dc, L"Artist info...", infoRc, DT_CENTER, P().text, g.font);
        s.hits.push_back({infoRc, HitZone::HeroArtistInfo, 0, 0});
        ax = infoRc.right + S(10);
    }

    if (cur && (cur->kind == PageKind::Playlist || cur->kind == PageKind::Album)) {
        RECT moreRc{ax, y + S(11), ax + S(34), y + playSz - S(11)};
        const bool hovM = PtInRect(&moreRc, s.mouse) != FALSE;
        if (hovM) FillAACircle(dc, moreRc, P().hover, playBg);
        DrawMoreDotsIcon(dc, moreRc, hovM ? P().text : BlendRgb(P().text, P().sub, 0.55));
        s.hits.push_back({moreRc, HitZone::HeroMore, 0, 0});
        ax = moreRc.right + S(10);
    }

    // Right-aligned "Find in playlist" pill/search toggle on Playlist pages (just like Spotify!)
    s.filterBoxRc = {};
    if (cur && cur->kind == PageKind::Playlist && !s.pageTracks.empty()) {
        if (s.filterOpen) {
            const int fw = std::min(S(210), std::max(S(120), w - pad - ax - S(8)));
            s.filterBoxRc = {w - pad - fw, y + S(11), w - pad, y + playSz - S(11)};
            FillRoundRect(dc, s.filterBoxRc, s.filterBoxRc.bottom - s.filterBoxRc.top, Ref(P().surface2), Ref(P().border));
            DrawMagnifierIcon(dc, {s.filterBoxRc.left + S(8), s.filterBoxRc.top + S(6),
                                   s.filterBoxRc.left + S(26), s.filterBoxRc.bottom - S(6)}, Ref(P().sub));
            if (s.filterEdit) {
                RECT er{s.filterBoxRc.left + S(28), s.filterBoxRc.top + S(6),
                        std::max(S(40), (int)(s.filterBoxRc.right - s.filterBoxRc.left) - S(38)),
                        std::max(S(16), (int)(s.filterBoxRc.bottom - s.filterBoxRc.top) - S(12))};
                if (!EqualRect(&er, &s.lastFilterEditRc)) {
                    s.lastFilterEditRc = er;
                    MoveWindow(s.filterEdit, er.left, er.top, er.right, er.bottom, FALSE);
                }
                if (!IsWindowVisible(s.filterEdit)) ShowWindow(s.filterEdit, SW_SHOWNA);
            }
        } else {
            s.lastFilterEditRc = {};
            if (s.filterEdit && IsWindowVisible(s.filterEdit)) ShowWindow(s.filterEdit, SW_HIDE);
            RECT fBtn{w - pad - S(34), y + S(11), w - pad, y + playSz - S(11)};
            const bool hovF = PtInRect(&fBtn, s.mouse) != FALSE;
            if (hovF) FillAACircle(dc, fBtn, P().hover, playBg);
            DrawMagnifierIcon(dc, {fBtn.left + S(7), fBtn.top + S(7), fBtn.right - S(7), fBtn.bottom - S(7)},
                              Ref(hovF ? P().text : BlendRgb(P().text, P().sub, 0.55)));
            s.hits.push_back({fBtn, HitZone::HeroFilter, 0, 0});
        }
    } else if (s.filterEdit && IsWindowVisible(s.filterEdit)) {
        s.lastFilterEditRc = {};
        ShowWindow(s.filterEdit, SW_HIDE);
    }

    y += playSz + S(22);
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
        // Smooth band-free atmospheric Spotify top gradient wash fading into #121212
        if (s.scroll < S(240)) {
            double washHue = 265.0;
            for (const Card& jc : s.jumpCards) {
                double h = -1;
                LookupCover(CardCoverKey(jc), jc.coverTrack, &h);
                if (h >= 0 && !IsAchromaticCover(h)) { washHue = h; break; }
            }
            const Rgb topWash = BlendRgb(P().bg, HsvColor(washHue, 0.48, 0.38), 0.44);
            const int washH = S(230);
            FillGradientV(dc, {0, -s.scroll, w, washH - s.scroll}, topWash, P().bg);
        }

        // Top filter pills: All · New Releases · Charts · Discover · Genres / Moods (+ subtle Refresh)
        static const wchar_t* const kPills[] = {L"All", L"New Releases", L"Charts", L"Discover", L"Genres / Moods"};
        int px = pad;
        for (int i = 0; i < 5; ++i) {
            const int pw = MeasureTextW(dc, kPills[i], s.homeFilter == i ? g.fontBold : g.font) + S(26);
            RECT pr{px, y, px + pw, y + S(32)};
            DrawPill(dc, pr, kPills[i], s.homeFilter == i, PtInRect(&pr, s.mouse) != FALSE, true);
            s.hits.push_back({pr, HitZone::HomeFilter, i, 0});
            px += pw + S(8);
        }
        if (online::Config().searchMusic && !s.homeLoading && w - pad - px > S(84)) {
            const int rw = S(76);
            RECT rr{w - pad - rw, y, w - pad, y + S(32)};
            DrawPill(dc, rr, L"Refresh", false, PtInRect(&rr, s.mouse) != FALSE, true);
            s.hits.push_back({rr, HitZone::HeroRefreshHome, 0, 0});
        }
        y += S(48);

        // 2x4 "Jump back in" grid with vertically centered titles & 2x2 playlist collages
        if (s.homeFilter == 0 && !s.jumpCards.empty()) {
            const int cols = w >= S(920) ? 4 : w >= S(640) ? 3 : 2;
            const int gap = S(10), ch = S(56);
            const int cw = (w - 2 * pad - (cols - 1) * gap) / cols;
            const size_t showN = std::min<size_t>(s.jumpCards.size(), (size_t)cols * 2);
            for (size_t i = 0; i < showN; ++i) {
                const int col = (int)(i % cols), row = (int)(i / cols);
                RECT cr{pad + col * (cw + gap), y + row * (ch + gap), pad + col * (cw + gap) + cw, y + row * (ch + gap) + ch};
                const bool hov = PtInRect(&cr, s.mouse) != FALSE;
                const Rgb cardBg = hov ? 0x3A3A3A : 0x262626;
                FillRoundRect(dc, cr, S(6), Ref(cardBg));
                std::wstring wt = FromUtf8(s.jumpCards[i].t.title);
                const TrackId* colPtr = s.jumpCards[i].collage[0] != kNone ? s.jumpCards[i].collage : nullptr;
                DrawArtBox(dc, {cr.left, cr.top, cr.left + ch, cr.bottom}, CardCoverKey(s.jumpCards[i]),
                           s.jumpCards[i].coverTrack, wt, false, s.jumpCards[i].tint, s.jumpCards[i].likedStyle, false, 4, colPtr);
                RECT tr{cr.left + ch + S(12), cr.top + S(6), cr.right - (hov ? S(50) : S(10)), cr.bottom - S(6)};
                HFONT tf = s.fontCard ? s.fontCard : g.fontBold;
                // Measure wrapped height so 1-line and 2-line titles both sit vertically dead-center!
                RECT calc = tr;
                HGDIOBJ of = SelectObject(dc, tf);
                int th = DrawTextW(dc, wt.c_str(), -1, &calc, DT_LEFT | DT_WORDBREAK | DT_CALCRECT | DT_NOPREFIX);
                SelectObject(dc, of);
                const int availH = (int)(tr.bottom - tr.top);
                if (th > 0 && th < availH) {
                    tr.top += (availH - th) / 2;
                    tr.bottom = tr.top + th + S(2);
                }
                DrawTxtWrap(dc, wt.c_str(), tr, P().text, tf);
                s.hits.push_back({cr, HitZone::CardOpen, -1, (int)i});
                if (hov) {
                    const int pb = S(38);
                    RECT pbRc{cr.right - pb - S(8), cr.top + (ch - pb) / 2, cr.right - S(8), cr.top + (ch + pb) / 2};
                    FillAACircle(dc, pbRc, PtInRect(&pbRc, s.mouse) ? P().accent2 : P().accent, cardBg);
                    DrawPlayTri(dc, pbRc, Ref(TextOn(P().accent)));
                    s.hits.push_back({pbRc, HitZone::CardPlay, -1, (int)i});
                }
            }
            y += (int)((showN + cols - 1) / cols) * (ch + gap) + S(22);
        }

        if (!online::Config().searchMusic) {
            RECT ban{pad, y, w - pad, y + S(48)};
            FillRoundRect(dc, ban, S(8), Ref(P().surface2), Ref(P().border));
            DrawTxt(dc, L"Online discovery is off. Turn it on for Charts, New Releases, Daily Mix, and Discover Weekly.",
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

        // Spotify-style "Recommended — Based on what's in this playlist" for user static playlists!
        if (!isAlbum && cur && cur->playlistIndex >= 1 && cur->playlistIndex < (int)g.playlists.size() &&
            g.playlists[cur->playlistIndex].kind == PlaylistKind::Static && !s.recommendedTracks.empty()) {
            y += S(28);
            DrawTxt(dc, L"Recommended", {pad, y, w - pad - S(100), y + S(28)}, DT_LEFT, P().text, s.fontH2 ? s.fontH2 : g.fontBold);
            RECT refRc{w - pad - S(80), y + S(2), w - pad, y + S(28)};
            DrawPill(dc, refRc, L"Refresh", false, PtInRect(&refRc, s.mouse) != FALSE);
            s.hits.push_back({refRc, HitZone::RecRefresh, 0, 0});
            y += S(28);
            DrawTxt(dc, L"Based on what's in this playlist", {pad, y, w - pad, y + S(18)}, DT_LEFT, P().sub, s.fontSmall ? s.fontSmall : g.font);
            y += S(26);
            const int rowH = S(52);
            HFONT sm = s.fontSmall ? s.fontSmall : g.font;
            for (size_t i = 0; i < s.recommendedTracks.size(); ++i) {
                const TrackRow& r = s.recommendedTracks[i];
                RECT rr{pad, y, w - pad, y + rowH};
                const bool hov = PtInRect(&rr, s.mouse) != FALSE;
                if (hov) FillRoundRect(dc, rr, S(6), Ref(P().hover));
                const int artSz = S(40);
                RECT ar{rr.left + S(8), rr.top + (rowH - artSz) / 2, rr.left + S(8) + artSz, rr.top + (rowH + artSz) / 2};
                DrawArtBox(dc, ar, LocalCoverKey(r.localId), r.localId, FromUtf8(r.t.title), false, kNoRgb, false, false, 4);
                if (hov) {
                    const int pb = S(26);
                    RECT pbRc{(ar.left + ar.right - pb) / 2, (ar.top + ar.bottom - pb) / 2,
                              (ar.left + ar.right + pb) / 2, (ar.top + ar.bottom + pb) / 2};
                    FillAACircle(dc, pbRc, 0x121212, P().hover);
                    DrawPlayTri(dc, pbRc, Ref(0xFFFFFF));
                }
                RECT addRc{rr.right - S(74), rr.top + (rowH - S(28)) / 2, rr.right - S(10), rr.top + (rowH + S(28)) / 2};
                const bool hovAdd = PtInRect(&addRc, s.mouse) != FALSE;
                FillRoundRect(dc, addRc, addRc.bottom - addRc.top, Ref(hovAdd ? P().accent : P().surface2),
                              Ref(hovAdd ? P().accent : P().border));
                DrawTxt(dc, L"Add", addRc, DT_CENTER, hovAdd ? TextOn(P().accent) : P().text, g.fontBold);
                const int tl = ar.right + S(12), tr = addRc.left - S(12);
                DrawTxt(dc, FromUtf8(r.t.title).c_str(), {tl, rr.top + S(7), tr, rr.top + S(27)},
                        DT_LEFT | DT_END_ELLIPSIS, P().text, s.fontCard ? s.fontCard : g.fontBold);
                std::wstring sub = FromUtf8(r.t.artist);
                if (!r.t.album.empty() && !SameLoose(r.t.album, r.t.title))
                    sub += (sub.empty() ? L"" : L" \x2022 ") + FromUtf8(r.t.album);
                DrawTxt(dc, sub.c_str(), {tl, rr.top + S(27), tr, rr.bottom - S(6)}, DT_LEFT | DT_END_ELLIPSIS, P().sub, sm);
                s.hits.push_back({rr, HitZone::RecPlay, (int)i, 0});
                s.hits.push_back({addRc, HitZone::RecAdd, (int)i, 0});
                y += rowH;
            }
        }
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

        // Spotify-style "About" card connected to cordinal's Artist info (MusicBrainz + Wikipedia)
        if (s.hasArtistBio && (!s.artistBio.summary.empty() || !s.artistBio.name.empty())) {
            DrawTxt(dc, L"About", {pad, y, w - pad, y + S(30)}, DT_LEFT, P().text, s.fontH2 ? s.fontH2 : g.fontBold);
            y += S(36);
            const int cardW = std::min(S(720), w - 2 * pad);
            std::wstring bioTxt = FromUtf8(s.artistBio.summary);
            RECT calc{0, 0, cardW - S(36), 0};
            HGDIOBJ of = SelectObject(dc, g.font);
            int bioH = bioTxt.empty() ? 0 : DrawTextW(dc, bioTxt.c_str(), -1, &calc, DT_LEFT | DT_WORDBREAK | DT_CALCRECT | DT_NOPREFIX);
            SelectObject(dc, of);
            bioH = std::min(bioH, S(130));
            const int cardH = S(32) + (bioH ? bioH + S(12) : 0) + S(42);
            RECT box{pad, y, pad + cardW, y + cardH};
            FillRoundRect(dc, box, S(10), Ref(0x1E1E1E), Ref(P().border));
            int by = box.top + S(16);
            if (bioH > 0) {
                DrawTxtWrap(dc, bioTxt.c_str(), {box.left + S(18), by, box.right - S(18), by + bioH + S(4)}, P().sub, g.font);
            }
            RECT fullBtn{box.left + S(18), box.bottom - S(42), box.left + S(176), box.bottom - S(14)};
            DrawPill(dc, fullBtn, L"Full artist info...", false, PtInRect(&fullBtn, s.mouse) != FALSE);
            s.hits.push_back({fullBtn, HitZone::HeroArtistInfo, 0, 0});
            y += cardH + S(24);
        }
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

void ReloadCurrentPage() {
    if (!s_sp) return;
    if (const PageEntry* cur = CurrentPage()) {
        PageEntry copy = *cur;
        LoadPage(copy);
    }
}

void FinishInlineRename(bool commit);

LRESULT CALLBACK InlineEditSubclass(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR uid, DWORD_PTR) {
    if (msg == WM_KEYDOWN) {
        if (uid == 2) {  // renameEdit
            if (wp == VK_RETURN) { FinishInlineRename(true); return 0; }
            if (wp == VK_ESCAPE) { FinishInlineRename(false); return 0; }
        } else if (uid == 1 && wp == VK_ESCAPE && s_sp) {  // filterEdit
            s_sp->filterOpen = false;
            s_sp->playlistFilter.clear();
            SetWindowTextW(h, L"");
            ShowWindow(h, SW_HIDE);
            if (s_sp->view) { SetFocus(s_sp->view); InvalidateRect(s_sp->view, nullptr, FALSE); }
            return 0;
        }
    } else if (msg == WM_CHAR && (wp == L'\r' || wp == 27)) {
        return 0;
    } else if (msg == WM_NCDESTROY) {
        RemoveWindowSubclass(h, InlineEditSubclass, uid);
    }
    return DefSubclassProc(h, msg, wp, lp);
}

void StartInlineRename(int plIdx) {
    if (!s_sp || plIdx < 1 || plIdx >= (int)g.playlists.size()) return;
    if (g.playlists[plIdx].kind != PlaylistKind::Static) return;
    SpotifyState& s = *s_sp;
    if (!s.renameEdit && s.view) {
        s.renameEdit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL,
                                       0, 0, 0, 0, s.view, (HMENU)(INT_PTR)9002, g.inst, nullptr);
        if (s.renameEdit) {
            if (s.fontH2) SendMessageW(s.renameEdit, WM_SETFONT, (WPARAM)s.fontH2, FALSE);
            SetWindowSubclass(s.renameEdit, InlineEditSubclass, 2, 0);
        }
    }
    if (!s.renameEdit) return;
    s.renamePlIdx = plIdx;
    SetWindowTextW(s.renameEdit, g.playlists[plIdx].name.c_str());
    RECT r = s.renameBoxRc;
    if (IsRectEmpty(&r)) r = {S(220), S(78), S(560), S(118)};
    MoveWindow(s.renameEdit, r.left, r.top, std::max(S(180), (int)(r.right - r.left)), S(38), TRUE);
    ShowWindow(s.renameEdit, SW_SHOW);
    SetFocus(s.renameEdit);
    SendMessageW(s.renameEdit, EM_SETSEL, 0, -1);
    InvalidateSpotify();
}

void FinishInlineRename(bool commit) {
    if (!s_sp || !s_sp->renameEdit || !IsWindowVisible(s_sp->renameEdit)) return;
    SpotifyState& s = *s_sp;
    const int idx = s.renamePlIdx;
    std::wstring next = WindowText(s.renameEdit);
    ShowWindow(s.renameEdit, SW_HIDE);
    s.renamePlIdx = -1;
    if (commit && idx >= 1 && idx < (int)g.playlists.size() && g.playlists[idx].kind == PlaylistKind::Static) {
        while (!next.empty() && iswspace(next.front())) next.erase(next.begin());
        while (!next.empty() && iswspace(next.back())) next.pop_back();
        if (!next.empty() && next != g.playlists[idx].name) {
            const std::wstring oldName = g.playlists[idx].name;
            g.playlists[idx].name = next;
            for (auto& pn : s.pinnedPlaylists) if (pn == oldName) pn = next;
            SavePinnedPlaylists();
            g.dirty = true;
            RefreshTabs();
            s.heroTitle = next;
            RebuildHomeShelves();
        }
    }
    InvalidateSpotify();
}

void SaveCurrentAsLocalPlaylist() {
    if (!s_sp || s_sp->pageTracks.empty()) return;
    std::vector<TrackId> local;
    std::vector<online::SearchTrack> missing;
    for (const TrackRow& r : s_sp->pageTracks) {
        if (r.localId != kNone && g_lib.Contains(r.localId)) local.push_back(r.localId);
        else if (!r.t.title.empty()) missing.push_back(r.t);
    }
    const std::wstring base = s_sp->heroTitle.empty() ? L"Playlist" : s_sp->heroTitle;
    const std::wstring name = UniquePlaylistName(base);
    NewPlaylist(name);
    const int plIdx = g.active;
    if (plIdx >= 1 && plIdx < (int)g.playlists.size()) {
        g.playlists[plIdx].items = std::move(local);
        g.dirty = true;
        RefreshTabs();
    }
    if (!missing.empty()) SpotifyQueueDownloadPlaylist(ToUtf8(name), missing);
    ShowMessage(L"Saved playlist \"" + name + L"\" to Your Library.");
    RebuildHomeShelves();
    InvalidateSpotify();
}

void ShowPlaylistPopup(int plIdx, POINT screenPt) {
    if (!s_sp || plIdx < 1 || plIdx >= (int)g.playlists.size()) return;
    const Playlist& pl = g.playlists[plIdx];
    const uint64_t ident = pl.identity;
    const bool isStatic = pl.kind == PlaylistKind::Static;
    const bool pinned = IsPinnedPlaylist(pl.name);
    enum { kPlay = 1, kShuffle, kQueue, kPin, kRename, kDup, kDedupe, kDelete };
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, kPlay, L"&Play");
    AppendMenuW(m, MF_STRING, kShuffle, L"&Shuffle play");
    AppendMenuW(m, MF_STRING, kQueue, L"Add to &queue");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (pinned ? MF_CHECKED : 0), kPin, pinned ? L"U&npin from Your Library" : L"&Pin to Your Library");
    if (isStatic) AppendMenuW(m, MF_STRING, kRename, L"&Rename playlist");
    AppendMenuW(m, MF_STRING, kDup, L"D&uplicate playlist");
    if (isStatic && pl.items.size() > 1) AppendMenuW(m, MF_STRING, kDedupe, L"Remove d&uplicates");
    if (isStatic) {
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(m, MF_STRING, kDelete, L"&Delete playlist");
    }
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, screenPt.x, screenPt.y, 0, g.hwnd, nullptr);
    DestroyMenu(m);
    if (!cmd || plIdx >= (int)g.playlists.size() || g.playlists[plIdx].identity != ident) return;

    auto getTracks = [&]() {
        std::vector<TrackId> ids = g.playlists[plIdx].items;
        if (g.playlists[plIdx].kind == PlaylistKind::Auto && !g.playlists[plIdx].rules.empty()) {
            AutoPlaylist ap;
            if (ParseAutoPlaylist(g.playlists[plIdx].rules, ap)) EvaluateAutoPlaylist(ap, ids, 1);
        }
        return ids;
    };
    if (cmd == kPlay || cmd == kShuffle) {
        auto ids = getTracks();
        if (cmd == kShuffle && ids.size() > 1) {
            for (size_t i = ids.size() - 1; i > 0; --i) std::swap(ids[i], ids[g.rng() % (i + 1)]);
        }
        if (!ids.empty()) PlayList(ids, 0);
    } else if (cmd == kQueue) {
        auto ids = getTracks();
        if (!ids.empty()) QueueTracks(ids, false);
    } else if (cmd == kPin) {
        TogglePinPlaylist(g.playlists[plIdx].name);
    } else if (cmd == kRename) {
        const PageEntry* cur = CurrentPage();
        if (!cur || cur->kind != PageKind::Playlist || cur->playlistIndex != plIdx) {
            PageEntry p; p.kind = PageKind::Playlist; p.playlistIndex = plIdx;
            NavigateTo(std::move(p));
        }
        StartInlineRename(plIdx);
    } else if (cmd == kDup) {
        auto ids = getTracks();
        std::wstring dupName = UniquePlaylistName(g.playlists[plIdx].name + L" copy");
        NewPlaylist(dupName);
        if (g.active >= 1 && g.active < (int)g.playlists.size()) {
            g.playlists[g.active].items = std::move(ids);
            g.dirty = true;
            RefreshTabs();
        }
        RebuildHomeShelves();
        InvalidateSpotify();
    } else if (cmd == kDedupe) {
        auto& targetPl = g.playlists[plIdx];
        auto& items = targetPl.items;
        const size_t beforeCount = items.size();
        std::vector<TrackId> beforeItems = items;
        std::vector<uint32_t> mapping(beforeCount, UINT32_MAX);
        size_t w = 0;
        for (size_t i = 0; i < beforeCount; ++i) {
            bool dup = false;
            for (size_t j = 0; j < w; ++j) if (items[j] == items[i]) { dup = true; break; }
            if (!dup) { mapping[i] = (uint32_t)w; items[w++] = items[i]; }
        }
        items.resize(w);
        if (items.size() < beforeCount) {
            RecordPlaylistEdit(targetPl, std::move(beforeItems), L"remove duplicates");
            RemapOccurrences(plIdx, mapping);
            g.dirty = true;
            RefreshTabs();
            ShowMessage(L"Removed " + std::to_wstring(beforeCount - items.size()) + L" duplicate songs.");
            ReloadCurrentPage();
        }
    } else if (cmd == kDelete) {
        const std::wstring delName = g.playlists[plIdx].name;
        auto& pins = s_sp->pinnedPlaylists;
        pins.erase(std::remove(pins.begin(), pins.end(), delName), pins.end());
        SavePinnedPlaylists();
        RemovePlaylist(plIdx);
        for (PageEntry& he : s_sp->history) {
            if (he.kind == PageKind::Playlist && he.playlistIndex > plIdx) --he.playlistIndex;
        }
        RebuildHomeShelves();
        const PageEntry* cur = CurrentPage();
        if (cur && cur->kind == PageKind::Playlist && cur->playlistIndex == plIdx) {
            PageEntry h; h.kind = PageKind::Home; h.title = "Home";
            NavigateTo(std::move(h));
        } else {
            InvalidateSpotify();
        }
    }
}

void ShowMixPopup(MixPreset mix, POINT screenPt) {
    if (!s_sp) return;
    enum { kPlay = 1, kShuffle, kQueue };
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, kPlay, L"&Play");
    AppendMenuW(m, MF_STRING, kShuffle, L"&Shuffle play");
    AppendMenuW(m, MF_STRING, kQueue, L"Add to &queue");
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, screenPt.x, screenPt.y, 0, g.hwnd, nullptr);
    DestroyMenu(m);
    if (!cmd) return;
    AutoPlaylist ap;
    std::vector<TrackId> ids;
    const std::string rules = MixRules(mix);
    if (!rules.empty() && ParseAutoPlaylist(rules, ap)) EvaluateAutoPlaylist(ap, ids, 1);
    if (ids.empty()) return;
    if (cmd == kPlay) PlayList(ids, 0);
    else if (cmd == kShuffle) {
        if (ids.size() > 1)
            for (size_t i = ids.size() - 1; i > 0; --i) std::swap(ids[i], ids[g.rng() % (i + 1)]);
        PlayList(ids, 0);
    } else if (cmd == kQueue) {
        QueueTracks(ids, false);
    }
}

void ShowHeroMoreMenu(POINT screenPt) {
    if (!s_sp) return;
    const PageEntry* cur = CurrentPage();
    if (!cur) return;
    if (cur->kind == PageKind::Playlist && cur->playlistIndex >= 1 && cur->playlistIndex < (int)g.playlists.size()) {
        ShowPlaylistPopup(cur->playlistIndex, screenPt);
        return;
    }
    if (cur->kind == PageKind::Playlist && cur->playlistIndex < 0 && !cur->flags) {
        ShowMixPopup(cur->mix, screenPt);
        return;
    }
    enum { kPlay = 1, kShuffle, kQueue, kSaveCopy };
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, kPlay, L"&Play");
    AppendMenuW(m, MF_STRING, kShuffle, L"&Shuffle play");
    AppendMenuW(m, MF_STRING, kQueue, L"Add owned songs to &queue");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, kSaveCopy, L"&Save copy to Your Library");
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, screenPt.x, screenPt.y, 0, g.hwnd, nullptr);
    DestroyMenu(m);
    if (cmd == kPlay) PlayFromPageTracks(0, false);
    else if (cmd == kShuffle) PlayFromPageTracks(0, true);
    else if (cmd == kQueue) {
        std::vector<TrackId> ids;
        for (const TrackRow& r : s_sp->pageTracks)
            if (r.localId != kNone && g_lib.Contains(r.localId)) ids.push_back(r.localId);
        if (!ids.empty()) QueueTracks(ids, false);
    } else if (cmd == kSaveCopy) {
        SaveCurrentAsLocalPlaylist();
    }
}

void ShowTrackContextMenu(int rowIdx, POINT screenPt) {
    if (!s_sp || rowIdx < 0 || rowIdx >= (int)s_sp->pageTracks.size()) return;
    SpotifyState& s = *s_sp;
    const TrackRow r = s.pageTracks[rowIdx];
    const PageEntry* cur = CurrentPage();
    const bool inStaticPl = cur && cur->kind == PageKind::Playlist && cur->playlistIndex >= 1 &&
                            cur->playlistIndex < (int)g.playlists.size() &&
                            g.playlists[cur->playlistIndex].kind == PlaylistKind::Static && r.origIndex >= 0;
    const uint64_t targetPlId = inStaticPl ? g.playlists[cur->playlistIndex].identity : 0;

    enum {
        kPlay = 1, kPlayNext, kAddQueue, kHeart, kArtist, kAlbum, kArtistInfo,
        kDownload, kRemoveFromPl, kMoveUp, kMoveDown, kNewPlAdd, kEditTags, kAddPlBase = 100
    };
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, kPlay, L"&Play");
    if (r.localId != kNone && g_lib.Contains(r.localId)) {
        AppendMenuW(m, MF_STRING, kPlayNext, L"Play &next");
        AppendMenuW(m, MF_STRING, kAddQueue, L"Add to &queue");
    }
    AppendMenuW(m, MF_STRING, kHeart, r.favorite ? L"Remove from &Liked Songs" : L"Save to &Liked Songs");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);

    // "Add to playlist" submenu for local tracks
    std::vector<uint64_t> addPlIdentities;
    if (r.localId != kNone && g_lib.Contains(r.localId)) {
        HMENU addSub = CreatePopupMenu();
        AppendMenuW(addSub, MF_STRING, kNewPlAdd, L"&New playlist...");
        bool sep = false;
        for (int i = 1; i < (int)g.playlists.size(); ++i) {
            if (g.playlists[i].kind != PlaylistKind::Static || g.playlists[i].Folder()) continue;
            if (!sep) { AppendMenuW(addSub, MF_SEPARATOR, 0, nullptr); sep = true; }
            AppendMenuW(addSub, MF_STRING, kAddPlBase + (int)addPlIdentities.size(), g.playlists[i].name.c_str());
            addPlIdentities.push_back(g.playlists[i].identity);
        }
        AppendMenuW(m, MF_POPUP, (UINT_PTR)addSub, L"Add to &playlist");
    }
    if (inStaticPl) {
        const auto& items = g.playlists[cur->playlistIndex].items;
        AppendMenuW(m, MF_STRING | (r.origIndex > 0 ? MF_ENABLED : MF_GRAYED), kMoveUp, L"Move &up");
        AppendMenuW(m, MF_STRING | (r.origIndex + 1 < (int)items.size() ? MF_ENABLED : MF_GRAYED), kMoveDown, L"Move &down");
        AppendMenuW(m, MF_STRING, kRemoveFromPl, L"&Remove from this playlist");
    }
    if (!r.owned) {
        AppendMenuW(m, MF_STRING, kDownload, L"&Download to library");
    }
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    if (!r.t.artist.empty()) {
        AppendMenuW(m, MF_STRING, kArtist, L"Go to &artist");
        AppendMenuW(m, MF_STRING, kArtistInfo, L"Artist &info...");
    }
    if (!r.t.album.empty()) AppendMenuW(m, MF_STRING, kAlbum, L"Go to al&bum");
    if (r.localId != kNone && g_lib.Contains(r.localId)) {
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(m, MF_STRING, kEditTags, L"&Edit tags / info...");
    }

    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, screenPt.x, screenPt.y, 0, g.hwnd, nullptr);
    DestroyMenu(m);
    if (!cmd || !s_sp || s_sp->shuttingDown) return;

    auto findByIdentity = [](uint64_t id) -> int {
        if (!id) return -1;
        for (int i = 1; i < (int)g.playlists.size(); ++i)
            if (g.playlists[i].identity == id && g.playlists[i].kind == PlaylistKind::Static) return i;
        return -1;
    };

    if (cmd == kPlay) PlayFromPageTracks((size_t)rowIdx, false);
    else if (cmd == kPlayNext && r.localId != kNone) QueueTracks({r.localId}, true);
    else if (cmd == kAddQueue && r.localId != kNone) QueueTracks({r.localId}, false);
    else if (cmd == kHeart) {
        if (r.localId != kNone && g_lib.Contains(r.localId)) { ToggleFavorites({r.localId}); RefreshPageOwnership(); InvalidateSpotify(); }
        else SpotifyQueueDownload(r.t, true);
    } else if (cmd == kArtist && !r.t.artist.empty()) {
        SpotifyOpenArtist(r.t.artist);
    } else if (cmd == kArtistInfo && !r.t.artist.empty()) {
        ShowArtistInfoFor(r.t.artist);
    } else if (cmd == kAlbum && !r.t.album.empty()) {
        SpotifyOpenAlbum(r.t.artist, r.t.album);
    } else if (cmd == kDownload && !r.owned) {
        SpotifyQueueDownload(r.t, false);
    } else if (cmd == kEditTags && r.localId != kNone && g_lib.Contains(r.localId)) {
        ShowTagEditor({r.localId});
    } else if (cmd == kNewPlAdd && r.localId != kNone && g_lib.Contains(r.localId)) {
        std::wstring name = UniquePlaylistName(FromUtf8(r.t.title.empty() ? "Playlist" : r.t.title));
        NewPlaylist(name);
        if (g.active >= 1 && g.active < (int)g.playlists.size()) {
            g.playlists[g.active].items.push_back(r.localId);
            g.dirty = true;
            RefreshTabs();
        }
        ShowMessage(L"Created \"" + name + L"\" with 1 song.");
        RebuildHomeShelves();
        InvalidateSpotify();
    } else if (cmd >= kAddPlBase && r.localId != kNone && g_lib.Contains(r.localId)) {
        size_t idx = (size_t)(cmd - kAddPlBase);
        int dst = idx < addPlIdentities.size() ? findByIdentity(addPlIdentities[idx]) : -1;
        if (dst >= 1) {
            AppendToList(dst, {r.localId});
            RebuildHomeShelves();
            InvalidateSpotify();
        }
    } else if (targetPlId) {
        int plIdx = findByIdentity(targetPlId);
        if (plIdx < 1) return;
        auto& pl = g.playlists[plIdx];
        auto& items = pl.items;
        if (r.origIndex >= 0 && r.origIndex < (int)items.size()) {
            if (cmd == kRemoveFromPl) {
                std::vector<TrackId> before = items;
                std::vector<uint32_t> mapping(items.size(), UINT32_MAX);
                for (size_t i = 0; i < items.size(); ++i)
                    if ((int)i != r.origIndex) mapping[i] = (uint32_t)(i > (size_t)r.origIndex ? i - 1 : i);
                items.erase(items.begin() + r.origIndex);
                RecordPlaylistEdit(pl, std::move(before), L"remove");
                RemapOccurrences(plIdx, mapping);
                g.dirty = true;
                RefreshTabs();
                ReloadCurrentPage();
            } else if (cmd == kMoveUp && r.origIndex > 0) {
                std::vector<TrackId> before = items;
                std::vector<uint32_t> mapping(items.size());
                for (size_t i = 0; i < items.size(); ++i) mapping[i] = (uint32_t)i;
                std::swap(mapping[r.origIndex], mapping[r.origIndex - 1]);
                std::swap(items[r.origIndex], items[r.origIndex - 1]);
                RecordPlaylistEdit(pl, std::move(before), L"reorder");
                RemapOccurrences(plIdx, mapping);
                g.dirty = true;
                ReloadCurrentPage();
            } else if (cmd == kMoveDown && r.origIndex + 1 < (int)items.size()) {
                std::vector<TrackId> before = items;
                std::vector<uint32_t> mapping(items.size());
                for (size_t i = 0; i < items.size(); ++i) mapping[i] = (uint32_t)i;
                std::swap(mapping[r.origIndex], mapping[r.origIndex + 1]);
                std::swap(items[r.origIndex], items[r.origIndex + 1]);
                RecordPlaylistEdit(pl, std::move(before), L"reorder");
                RemapOccurrences(plIdx, mapping);
                g.dirty = true;
                ReloadCurrentPage();
            }
        }
    }
}

void HandleViewClick(POINT pt) {
    SpotifyState& s = Sp();
    if (s.renameEdit && IsWindowVisible(s.renameEdit)) FinishInlineRename(true);
    for (int i = (int)s.hits.size() - 1; i >= 0; --i) {
        const HitZone& hz = s.hits[i];
        if (!PtInRect(&hz.rc, pt)) continue;
        switch (hz.kind) {
            case HitZone::HomeFilter: s.homeFilter = hz.a; s.scroll = 0; RebuildHomeShelves(); InvalidateSpotify(); return;
            case HitZone::HeroRefreshHome: StartHomeFetch(true); InvalidateSpotify(); return;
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
            case HitZone::RowArtist:
                if (hz.a >= 0 && hz.a < (int)s.pageTracks.size() && !s.pageTracks[hz.a].t.artist.empty())
                    SpotifyOpenArtist(s.pageTracks[hz.a].t.artist);
                return;
            case HitZone::RowAlbum:
                if (hz.a >= 0 && hz.a < (int)s.pageTracks.size() && !s.pageTracks[hz.a].t.album.empty())
                    SpotifyOpenAlbum(s.pageTracks[hz.a].t.artist, s.pageTracks[hz.a].t.album);
                return;
            case HitZone::RowMore: {
                POINT sp = pt;
                if (s.view) ClientToScreen(s.view, &sp);
                ShowTrackContextMenu(hz.a, sp);
                return;
            }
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
            case HitZone::SortHeader:
                if (s.sortCol == hz.a) {
                    if (hz.a == 0) s.sortAsc = true;
                    else s.sortAsc = !s.sortAsc;
                } else {
                    s.sortCol = hz.a;
                    s.sortAsc = true;
                }
                InvalidateSpotify();
                return;
            case HitZone::HeroPlay: {
                bool onThisPage = false;
                if (g.playing != kNone) {
                    for (const TrackRow& tr : s.pageTracks)
                        if (tr.localId != kNone && tr.localId == g.playing) { onThisPage = true; break; }
                }
                if (onThisPage) { TogglePause(); InvalidateSpotify(); }
                else PlayFromPageTracks(0, false);
                return;
            }
            case HitZone::HeroShuffle: PlayFromPageTracks(0, true); return;
            case HitZone::HeroArtist:
                if (!s.heroArtistName.empty()) SpotifyOpenArtist(s.heroArtistName);
                return;
            case HitZone::HeroArtistInfo:
                if (!s.heroArtistName.empty()) ShowArtistInfoFor(s.heroArtistName);
                return;
            case HitZone::HeroMore: {
                POINT sp{hz.rc.left, hz.rc.bottom};
                if (s.view) ClientToScreen(s.view, &sp);
                ShowHeroMoreMenu(sp);
                return;
            }
            case HitZone::HeroFilter: {
                s.filterOpen = true;
                if (!s.filterEdit && s.view) {
                    s.filterEdit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL,
                                                   0, 0, 0, 0, s.view, (HMENU)(INT_PTR)9001, g.inst, nullptr);
                    if (s.filterEdit) {
                        if (g.font) SendMessageW(s.filterEdit, WM_SETFONT, (WPARAM)g.font, FALSE);
                        SendMessageW(s.filterEdit, EM_SETCUEBANNER, FALSE, (LPARAM)L"Find in playlist");
                        SetWindowSubclass(s.filterEdit, InlineEditSubclass, 1, 0);
                    }
                }
                InvalidateSpotify();
                if (s.filterEdit) { ShowWindow(s.filterEdit, SW_SHOW); SetFocus(s.filterEdit); }
                return;
            }
            case HitZone::HeroDownload:
                if (!s.loadedAlbumList.tracks.empty()) SpotifyQueueDownloadAlbum(s.loadedAlbumList);
                else {
                    std::vector<online::SearchTrack> toDl;
                    for (const TrackRow& r : s.pageTracks) if (!r.owned && !r.t.title.empty()) toDl.push_back(r.t);
                    if (!toDl.empty()) SpotifyQueueDownloadPlaylist(ToUtf8(s.heroTitle), toDl);
                }
                return;
            case HitZone::RecAdd:
                if (const PageEntry* cur = CurrentPage(); cur && cur->playlistIndex >= 1 &&
                    cur->playlistIndex < (int)g.playlists.size() && hz.a >= 0 && hz.a < (int)s.recommendedTracks.size()) {
                    TrackId addId = s.recommendedTracks[hz.a].localId;
                    if (addId != kNone && g_lib.Contains(addId)) {
                        AppendToList(cur->playlistIndex, {addId});
                        ReloadCurrentPage();
                    }
                }
                return;
            case HitZone::RecPlay:
                if (hz.a >= 0 && hz.a < (int)s.recommendedTracks.size() && s.recommendedTracks[hz.a].localId != kNone)
                    PlayList({s.recommendedTracks[hz.a].localId}, 0);
                return;
            case HitZone::RecRefresh:
                ++s.recSeed;
                if (const PageEntry* cur = CurrentPage(); cur && cur->playlistIndex >= 1)
                    BuildPlaylistRecommendations(cur->playlistIndex);
                InvalidateSpotify();
                return;
            case HitZone::EnableOnline:
                if (const Tweak* t = FindTweak("online.search_music")) SetTweak(*t, 1);
                else { online::Config().searchMusic = true; SavePreferencesSoon(); }
                OnlineSearchSettingChanged();
                StartHomeFetch(true);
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
    if (msg == WM_RBUTTONUP) {
        POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        for (const NavHit& nh : s_sp->navHits) {
            if (!PtInRect(&nh.rc, pt)) continue;
            if (nh.kind == 3) {
                POINT sp = pt; ClientToScreen(hwnd, &sp);
                ShowPlaylistPopup(nh.index, sp);
                return 0;
            }
            if (nh.kind == 1) {
                POINT sp = pt; ClientToScreen(hwnd, &sp);
                ShowMixPopup(MixPreset::Favorites, sp);
                return 0;
            }
            if (nh.kind == 2) {
                POINT sp = pt; ClientToScreen(hwnd, &sp);
                ShowMixPopup((MixPreset)nh.index, sp);
                return 0;
            }
        }
        return 0;
    }
    if (msg == WM_LBUTTONDOWN) {
        POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        for (const NavHit& nh : s_sp->navHits) {
            if (!PtInRect(&nh.rc, pt)) continue;
            if (nh.kind == 6) {
                const std::wstring name = UniquePlaylistName(L"My Playlist");
                NewPlaylist(name);
                if (g.active >= 1 && g.active < (int)g.playlists.size()) {
                    PageEntry p; p.kind = PageKind::Playlist; p.playlistIndex = g.active;
                    NavigateTo(std::move(p));
                    RebuildHomeShelves();
                }
                InvalidateSpotify();
                return 0;
            }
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
    if (msg == WM_CTLCOLOREDIT) {
        HDC edc = (HDC)wp;
        SetTextColor(edc, Ref(P().text));
        SetBkColor(edc, Ref(P().surface2));
        return (LRESULT)(g.fieldBrush ? g.fieldBrush : GetStockObject(BLACK_BRUSH));
    }
    if (msg == WM_COMMAND) {
        const int id = LOWORD(wp), code = HIWORD(wp);
        if (id == 9001 && code == EN_CHANGE && s_sp->filterEdit) {
            s_sp->playlistFilter = WindowText(s_sp->filterEdit);
            s_sp->scroll = 0;
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        if (id == 9002 && code == EN_KILLFOCUS) { FinishInlineRename(true); return 0; }
    }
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
    if (msg == WM_RBUTTONUP) {
        POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        for (int i = (int)s_sp->hits.size() - 1; i >= 0; --i) {
            const HitZone& hz = s_sp->hits[i];
            if (!PtInRect(&hz.rc, pt)) continue;
            if (hz.kind == HitZone::RowPlay || hz.kind == HitZone::RowArtist || hz.kind == HitZone::RowAlbum || hz.kind == HitZone::RowMore) {
                POINT sp = pt; ClientToScreen(hwnd, &sp);
                ShowTrackContextMenu(hz.a, sp);
                return 0;
            }
            if (hz.kind == HitZone::RecPlay && hz.a >= 0 && hz.a < (int)s_sp->recommendedTracks.size()) {
                const TrackRow r = s_sp->recommendedTracks[hz.a];
                if (r.localId != kNone && g_lib.Contains(r.localId)) {
                    POINT sp = pt; ClientToScreen(hwnd, &sp);
                    enum { kPlay = 1, kAddPl, kHeart, kArtist, kAlbum };
                    HMENU m = CreatePopupMenu();
                    AppendMenuW(m, MF_STRING, kPlay, L"&Play");
                    const PageEntry* cur = CurrentPage();
                    const bool canAdd = cur && cur->kind == PageKind::Playlist && cur->playlistIndex >= 1 &&
                                        cur->playlistIndex < (int)g.playlists.size() &&
                                        g.playlists[cur->playlistIndex].kind == PlaylistKind::Static;
                    const uint64_t targetPlId = canAdd ? g.playlists[cur->playlistIndex].identity : 0;
                    if (canAdd) AppendMenuW(m, MF_STRING, kAddPl, L"&Add to this playlist");
                    AppendMenuW(m, MF_STRING, kHeart, r.favorite ? L"Remove from &Liked Songs" : L"Save to &Liked Songs");
                    if (!r.t.artist.empty()) AppendMenuW(m, MF_STRING, kArtist, L"Go to &artist");
                    if (!r.t.album.empty()) AppendMenuW(m, MF_STRING, kAlbum, L"Go to al&bum");
                    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, sp.x, sp.y, 0, g.hwnd, nullptr);
                    DestroyMenu(m);
                    if (!cmd || !s_sp || s_sp->shuttingDown) return 0;
                    if (cmd == kPlay) PlayList({r.localId}, 0);
                    else if (cmd == kAddPl && targetPlId) {
                        for (int pi = 1; pi < (int)g.playlists.size(); ++pi) {
                            if (g.playlists[pi].identity == targetPlId && g.playlists[pi].kind == PlaylistKind::Static) {
                                AppendToList(pi, {r.localId});
                                ReloadCurrentPage();
                                break;
                            }
                        }
                    }
                    else if (cmd == kHeart) { ToggleFavorites({r.localId}); RefreshPageOwnership(); InvalidateSpotify(); }
                    else if (cmd == kArtist && !r.t.artist.empty()) SpotifyOpenArtist(r.t.artist);
                    else if (cmd == kAlbum && !r.t.album.empty()) SpotifyOpenAlbum(r.t.artist, r.t.album);
                }
                return 0;
            }
            if (hz.kind == HitZone::CardOpen) {
                if (const Card* c = CardAt(hz.a, hz.b)) {
                    if (c->action == CardAction::LocalPlaylist && c->playlistIndex >= 1) {
                        POINT sp = pt; ClientToScreen(hwnd, &sp);
                        ShowPlaylistPopup(c->playlistIndex, sp);
                        return 0;
                    }
                }
            }
        }
        return 0;
    }
    if (msg == WM_XBUTTONDOWN) {
        if (HIWORD(wp) == XBUTTON1) { NavigateBack(); return TRUE; }
        if (HIWORD(wp) == XBUTTON2) { NavigateForward(); return TRUE; }
    }
    if (msg == WM_SETCURSOR && LOWORD(lp) == HTCLIENT) {
        for (const HitZone& hz : s_sp->hits) if (PtInRect(&hz.rc, s_sp->mouse)) { SetCursor(LoadCursorW(nullptr, IDC_HAND)); return TRUE; }
    }
    if (msg == WM_KEYDOWN) {
        if (wp == VK_BACK) { NavigateBack(); return 0; }
        if (wp == VK_ESCAPE && s_sp->filterOpen) {
            s_sp->filterOpen = false;
            s_sp->playlistFilter.clear();
            if (s_sp->filterEdit) { SetWindowTextW(s_sp->filterEdit, L""); ShowWindow(s_sp->filterEdit, SW_HIDE); }
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        if (wp == VK_PRIOR || wp == VK_NEXT || wp == VK_DOWN || wp == VK_UP) {
            RECT rc{}; GetClientRect(hwnd, &rc);
            const int step = (wp == VK_PRIOR || wp == VK_NEXT) ? std::max(S(120), (int)rc.bottom - S(80)) : S(60);
            const int dir = (wp == VK_NEXT || wp == VK_DOWN) ? 1 : -1;
            s_sp->scroll = std::clamp(s_sp->scroll + dir * step, 0, std::max(0, s_sp->contentH - (int)rc.bottom));
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
    }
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
    const bool showLyrics = LyricsPanelShown();
    const bool lyricsFocus = showLyrics && LyricsExpanded();
    const bool showUpNext = g.layout.upNext && !lyricsFocus;
    const bool sideLyrics = showLyrics && !lyricsFocus;
    const int sideMax = std::clamp(g.layout.sideWidth, 220, 420);
    const int sideW = (sideLyrics || showUpNext) ? std::min(S(sideMax), std::max(S(210), W / 4)) : 0;
    s.upNextFrame = {};
    s.lyricsFrame = {};
    show(lyrics, showLyrics);
    show(UpNextPanel(), showUpNext);
    if (sideW > 0) {
        const int sx = mainRight - sideW;
        const int split = (sideLyrics && showUpNext) ? (midTop + midBot) / 2 : midBot;
        if (showUpNext) {
            s.upNextFrame = {sx, midTop, mainRight, split - (sideLyrics ? gap / 2 : 0)};
            place(UpNextPanel(), s.upNextFrame.left + S(4), s.upNextFrame.top + S(4),
                  std::max(0, (int)(s.upNextFrame.right - s.upNextFrame.left) - S(8)),
                  std::max(0, (int)(s.upNextFrame.bottom - s.upNextFrame.top) - S(8)));
        }
        if (sideLyrics) {
            const int lTop = showUpNext ? s.upNextFrame.bottom + gap : midTop;
            s.lyricsFrame = {sx, lTop, mainRight, midBot};
            place(lyrics, s.lyricsFrame.left + S(4), s.lyricsFrame.top + S(4),
                  std::max(0, (int)(s.lyricsFrame.right - s.lyricsFrame.left) - S(8)),
                  std::max(0, (int)(s.lyricsFrame.bottom - s.lyricsFrame.top) - S(8)));
        }
        mainRight = sx - gap;
    }

    s.mainFrame = {mainLeft, midTop, std::max<int>(mainLeft, mainRight), midBot};
    const int ix = s.mainFrame.left + S(4), iy = s.mainFrame.top + S(4);
    const int iw = std::max(0, (int)(s.mainFrame.right - s.mainFrame.left) - S(8));
    const int ih = std::max(0, (int)(s.mainFrame.bottom - s.mainFrame.top) - S(8));
    const PageEntry* cur = CurrentPage();
    const PageKind pk = cur ? cur->kind : PageKind::Home;
    const bool native = IsNativeCanvasPage(pk);
    const bool useRadio = !lyricsFocus && pk == PageKind::Radio && RadioActive();
    const bool useShelf = !lyricsFocus && pk == PageKind::Shelf && ShelfActive();
    const bool useLib = !lyricsFocus && (pk == PageKind::LibAlbums || pk == PageKind::LibArtists) && CanvasActive();
    const bool useList = !lyricsFocus && (pk == PageKind::LibTracks || ((pk == PageKind::LibAlbums || pk == PageKind::LibArtists) && !useLib));
    show(s.view, !lyricsFocus && !native); show(RadioView(), useRadio); show(ShelfView(), useShelf); show(g.libView, useLib); show(g.list, useList);
    if (lyricsFocus) place(lyrics, ix, iy, iw, ih);
    else if (!native) place(s.view, ix, iy, iw, ih);
    else if (useRadio) place(RadioView(), ix, iy, iw, ih);
    else if (useShelf) place(ShelfView(), ix, iy, iw, ih);
    else if (useLib) place(g.libView, ix, iy, iw, ih);
    else if (useList) place(g.list, ix, iy, iw, ih);

    // Bottom player bar: [Art + Title/Artist + Heart] | [Transport + Horizontal Seek/Waveform] | [Lyrics + Queue + EQ + Volume]
    g.playerRect = s.bottomBar;
    const int artSz = S(56), artY = s.bottomBar.top + (botH - artSz) / 2;
    g.artRect = {r.left + S(14), artY, r.left + S(14) + artSz, artY + artSz};
    const int leftW = std::clamp(W / 4, S(200), S(310)), heartSz = S(26), tx = g.artRect.right + S(12);
    const int maxTextR = std::max<int>(tx, r.left + leftW - heartSz - S(8));
    show(g.npTitle, true); show(g.npSub, true);
    place(g.npTitle, tx, artY + S(9), maxTextR - tx, S(18));
    place(g.npSub, tx, artY + S(29), maxTextR - tx, S(18));
    // Place the Heart directly beside the playing track's title/subtitle (never floating in empty space when stopped!).
    if (g.playing != kNone && g_lib.Contains(g.playing)) {
        int measuredW = maxTextR - tx;
        if (HDC mdc = GetDC(g.hwnd)) {
            const std::wstring nt = WindowText(g.npTitle), ns = WindowText(g.npSub);
            int w1 = MeasureTextW(mdc, nt.c_str(), g.fontBold ? g.fontBold : g.font);
            int w2 = MeasureTextW(mdc, ns.c_str(), g.font);
            measuredW = std::clamp(std::max(w1, w2) + S(8), S(48), std::max(S(48), maxTextR - tx));
            ReleaseDC(g.hwnd, mdc);
        }
        const int hx = tx + measuredW + S(4);
        s.btnHeart = {hx, s.bottomBar.top + (botH - heartSz) / 2, hx + heartSz, s.bottomBar.top + (botH + heartSz) / 2};
    } else {
        s.btnHeart = {};
    }

    const int volW = std::clamp(W / 10, S(86), S(116)), ry = s.bottomBar.top + (botH - S(26)) / 2;
    show(g.volume, true); show(g.speaker, true);
    place(g.volume, r.right - S(16) - volW, ry + S(2), volW, S(22));
    place(g.speaker, r.right - S(16) - volW - S(24), ry + S(4), S(20), S(18));
    const int qx = r.right - S(16) - volW - S(56);
    s.btnQueue = {qx, ry, qx + S(26), ry + S(26)};
    s.btnLyrics = {qx - S(30), ry, qx - S(4), ry + S(26)};
    s.btnEq = SpotifyShowCordinalUi() ? RECT{qx - S(62), ry, qx - S(34), ry + S(26)} : RECT{};

    const int rightAnchor = SpotifyShowCordinalUi() ? s.btnEq.left : s.btnLyrics.left;
    const int cL = std::max<int>(!IsRectEmpty(&s.btnHeart) ? s.btnHeart.right + S(18) : r.left + leftW + S(16), r.left + leftW + S(16));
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

    // Clean borderless rounded #121212 panels on #000000 shell (including right Lyrics / Up Next cards!)
    FillRoundRect(dc, s.railFrame, S(12), Ref(P().bg));
    FillRoundRect(dc, s.mainFrame, S(12), Ref(P().bg));
    if (!IsRectEmpty(&s.upNextFrame)) FillRoundRect(dc, s.upNextFrame, S(12), Ref(P().bg));
    if (!IsRectEmpty(&s.lyricsFrame)) FillRoundRect(dc, s.lyricsFrame, S(12), Ref(P().bg));

    // Rounded search pill with crisp magnifying glass + Spotify Browse crate icon
    const bool searchFocused = GetFocus() == g.search;
    FillRoundRect(dc, s.searchFrame, s.searchFrame.bottom - s.searchFrame.top, Ref(P().surface2),
                  searchFocused ? Ref(P().text) : Ref(0x2E2E2E));
    DrawMagnifierIcon(dc, {s.searchFrame.left + S(12), s.searchFrame.top + S(10),
                           s.searchFrame.left + S(32), s.searchFrame.bottom - S(10)},
                      searchFocused ? Ref(P().text) : Ref(P().sub));
    FillSolid(dc, {s.btnBrowse.left - S(4), s.searchFrame.top + S(9),
                   s.btnBrowse.left - S(3), s.searchFrame.bottom - S(9)}, Ref(0x383838));
    if (s.hoverChrome == 7) FillRoundRect(dc, s.btnBrowse, S(12), Ref(0x2A2A2A));
    DrawBrowseIcon(dc, s.btnBrowse, s.hoverChrome == 7 ? P().text : P().sub);

    // Top-bar circular Back, Forward, Home buttons with geometrically centered vector icons
    const PageEntry* cur = CurrentPage();
    const bool onHome = cur && cur->kind == PageKind::Home && !LyricsExpanded();
    FillAACircle(dc, s.btnBack, s.hoverChrome == 1 && SpotifyCanGoBack() ? P().hover : P().surface2, P().surface);
    DrawChevronIcon(dc, s.btnBack, true, SpotifyCanGoBack() ? P().text : 0x585858);
    FillAACircle(dc, s.btnFwd, s.hoverChrome == 2 && SpotifyCanGoForward() ? P().hover : P().surface2, P().surface);
    DrawChevronIcon(dc, s.btnFwd, false, SpotifyCanGoForward() ? P().text : 0x585858);
    FillAACircle(dc, s.btnHome, onHome ? 0x282828 : s.hoverChrome == 3 ? 0x262626 : P().surface2, P().surface);
    DrawHomeIcon(dc, s.btnHome, onHome, onHome ? P().text : P().sub);

    // Top-right Downloads pill
    const int dlCount = ActiveDownloadCount();
    const bool onDl = cur && cur->kind == PageKind::Downloads;
    FillRoundRect(dc, s.btnDownloads, s.btnDownloads.bottom - s.btnDownloads.top,
                  Ref(onDl ? P().text : dlCount > 0 ? P().accent : s.hoverChrome == 8 ? 0x2A2A2A : P().surface2));
    std::wstring dlTxt = dlCount > 0 ? (L"\x2193 " + std::to_wstring(dlCount) + L" saving") : L"\x2193 Downloads";
    DrawTxt(dc, dlTxt.c_str(), s.btnDownloads, DT_CENTER,
            (onDl || dlCount > 0) ? P().surface : P().text, g.fontBold);

    // Bottom bar Heart / Lyrics mic / Queue bars / EQ icons (crisp vectors + active green dots!)
    const bool has = g.playing != kNone && g_lib.Contains(g.playing);
    if (has && !IsRectEmpty(&s.btnHeart)) {
        const bool fav = g_lib.Favorite(g.playing), prev = DiscoverIsPreview(g.playing);
        if (s.hoverChrome == 4) FillAACircle(dc, s.btnHeart, P().hover, P().surface);
        DrawHeartIcon(dc, {s.btnHeart.left + S(3), s.btnHeart.top + S(3), s.btnHeart.right - S(3), s.btnHeart.bottom - S(3)},
                      fav, fav ? (s.hoverChrome == 4 ? P().accent2 : P().accent) : prev ? P().amber : s.hoverChrome == 4 ? P().text : P().sub);
    }
    if (SpotifyShowCordinalUi() && !IsRectEmpty(&s.btnEq))
        DrawTxt(dc, L"EQ", s.btnEq, DT_CENTER, g.eq.enabled ? P().accent : s.hoverChrome == 9 ? P().text : P().sub,
                s.fontSmall ? s.fontSmall : g.fontBold);
    const bool lyricsOn = LyricsPanelShown();
    const bool queueOn = g.layout.upNext && !LyricsExpanded();
    DrawLyricsMicIcon(dc, s.btnLyrics, lyricsOn, lyricsOn ? P().accent : s.hoverChrome == 5 ? P().text : P().sub);
    DrawQueueBarsIcon(dc, s.btnQueue, queueOn, queueOn ? P().accent : s.hoverChrome == 6 ? P().text : P().sub);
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
        else if (h == 3) {
            if (LyricsExpanded()) ToggleLyricsExpanded();
            PageEntry p; p.kind = PageKind::Home; p.title = "Home"; NavigateTo(std::move(p));
        }
        else if (h == 4) SpotifyTogglePlayingHeart();
        else if (h == 5) { ToggleLyricsPanel(); Layout(); InvalidateSpotify(); }
        else if (h == 6) {
            if (LyricsExpanded()) {
                ToggleLyricsExpanded();
                g.layout.upNext = true;
            } else {
                g.layout.upNext = !g.layout.upNext;
            }
            Layout();
            InvalidateSpotify();
        }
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

void SpotifyOpenAlbum(const std::string& artist, const std::string& album) {
    if (!SpotifyMode() || album.empty()) return;
    if (LyricsExpanded()) ToggleLyricsExpanded();
    PageEntry p; p.kind = PageKind::Album; p.artist = artist; p.album = album; p.title = album;
    if (!HasOwnedAlbum(p.artist, p.album)) p.flags = 1;
    NavigateTo(std::move(p));
}

void SpotifyOpenArtist(const std::string& artist) {
    if (!SpotifyMode() || artist.empty()) return;
    if (LyricsExpanded()) ToggleLyricsExpanded();
    PageEntry p; p.kind = PageKind::Artist; p.artist = artist; p.title = artist;
    NavigateTo(std::move(p));
}

void SpotifyOpenPlayingAlbum() {
    if (!SpotifyMode() || g.playing == kNone || !g_lib.Contains(g.playing)) return;
    const Track& t = g_lib[g.playing];
    if (!t.album) { RevealPlayingTrack(); return; }
    SpotifyOpenAlbum(TrackAlbumArtist(t), std::string(g_lib.View(t.album)));
}

void SpotifyOpenPlayingArtist() {
    if (!SpotifyMode() || g.playing == kNone || !g_lib.Contains(g.playing)) return;
    const Track& t = g_lib[g.playing];
    std::string art = t.artist ? std::string(g_lib.View(t.artist)) : TrackAlbumArtist(t);
    if (art.empty()) return;
    SpotifyOpenArtist(art);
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
    if (g.themeMode == ThemeMode::Spotify && g.playing != kNone && g.playing == s_sp->preResolvedTrackId &&
        s_sp->preResolvedIdx < s_sp->playContext.size()) {
        s_sp->playContextIdx = s_sp->preResolvedIdx;
        s_sp->preResolvedTrackId = kNone;
        s_sp->preResolvedIdx = SIZE_MAX;
        if (s_sp->playContextIdx + 1 < s_sp->playContext.size())
            StartResolveWorker(s_sp->playContext[s_sp->playContextIdx + 1], true, s_sp->playContextIdx + 1);
    }
    if (g.hwnd && SpotifyMode()) Layout();  // re-measure Heart position beside new track title
    InvalidateSpotify();
}

void SpotifyNotifyTrackSaved(TrackId) { if (s_sp) { RefreshPageOwnership(); InvalidateSpotify(); } }

void SpotifyOnlineChanged() {
    if (!s_sp) return;
    SpotifyState& s = *s_sp;
    s.homeFetched = false;
    s.homeFetchedAt = 0;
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
            if (!s.active || !s.coverGen.Accepts(m->gen)) return;
            if (m->slot < kCoverWorkers) s.coverSlots[m->slot].inFlightKey.clear();
            for (CoverEntry& ce : s.covers) {
                if (ce.key == m->key) {
                    ce.used = ++s.coverTick;
                    KickCoverWorkers();
                    return;
                }
            }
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
            s.homeLoading = false; s.homeFetched = true; s.homeFetchedAt = GetTickCount64(); s.homeFeed = std::move(m->home);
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
                    if (s.heroCoverKey.empty() && !wt.artworkUrl.empty()) {
                        s.heroCoverKey = "url:" + CompactRemoteUrl(wt.artworkUrl, true);
                        QueueCoverKey(s.heroCoverKey, kNone, true);
                    }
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
            if (m->hasArtistBio) { s.artistBio = std::move(m->artistBio); s.hasArtistBio = true; }
            if (m->ok) {
                if (!m->artist.name.empty()) { s.heroTitle = FromUtf8(m->artist.name); s.heroArtistName = m->artist.name; }
                if (!m->artist.pictureUrl.empty()) {
                    s.heroCoverKey = "url:" + CompactRemoteUrl(m->artist.pictureUrl, true);
                    QueueCoverKey(s.heroCoverKey, kNone, true);
                }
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
                for (size_t i = 0; i < s.shelfCards[0].size() && i < 6; ++i) PrefetchCardCovers(s.shelfCards[0][i], false);
                for (size_t i = 0; i < s.shelfCards[1].size() && i < 6; ++i) PrefetchCardCovers(s.shelfCards[1][i], false);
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
                if (!m->playlist.coverUrl.empty()) {
                    s.heroCoverKey = "url:" + CompactRemoteUrl(m->playlist.coverUrl, true);
                    QueueCoverKey(s.heroCoverKey, kNone, true);
                }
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
            for (int si = 0; si < 3; ++si)
                for (size_t i = 0; i < s.shelfCards[si].size() && i < 6; ++i)
                    PrefetchCardCovers(s.shelfCards[si][i], si == 0);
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
                if (g.themeMode != ThemeMode::Spotify || m->ctxIdx >= s.playContext.size() ||
                    TrackKey(s.playContext[m->ctxIdx]) != m->trackKey) {
                    if (!m->dir.empty()) DiscoverRemoveTree(m->dir);
                    return;
                }
                s.preResolvedTrackId = id; s.preResolvedIdx = m->ctxIdx;
                s.preResolvedQueued = false;
                if (g.queue.empty()) {
                    g.queue.push_back(id);
                    s.preResolvedQueued = true;
                    RefreshNext();
                }
            } else {
                PlayImmediateTrack(id);
                s.playContextIdx = m->ctxIdx;
                if (g.themeMode == ThemeMode::Spotify && m->ctxIdx + 1 < s.playContext.size())
                    StartResolveWorker(s.playContext[m->ctxIdx + 1], true, m->ctxIdx + 1);
            }
            InvalidateSpotify();
            return;
        }
        case JobKind::Download:
            for (DownloadItem& d : s.downloads) {
                if (d.id != m->dlId) continue;
                if (d.state == DlState::Failed && m->dlState != DlState::Failed) break;  // cancelled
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
                        if (found < 0) {
                            Playlist pl;
                            pl.name = wpl;
                            pl.kind = PlaylistKind::Static;
                            pl.identity = g.nextPlaylistIdentity++;
                            g.playlists.push_back(std::move(pl));
                            found = (int)g.playlists.size() - 1;
                            RefreshTabs();
                        }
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

void SpotifyRemapTracks(const std::vector<TrackId>& mapping) {
    if (!s_sp) return;
    auto remap = [&](TrackId& id) {
        if (id == kNone) return;
        id = id < mapping.size() ? mapping[id] : kNone;
    };
    auto remapCard = [&](Card& c) {
        remap(c.coverTrack);
        for (TrackId& id : c.collage) remap(id);
    };
    for (PageEntry& p : s_sp->history) remap(p.coverTrack);
    for (Card& c : s_sp->jumpCards) remapCard(c);
    for (Card& c : s_sp->navAlbums) remapCard(c);
    for (Card& c : s_sp->navArtists) remapCard(c);
    for (auto& shelf : s_sp->shelfCards)
        for (Card& c : shelf) remapCard(c);
    remap(s_sp->heroCoverTrack);
    for (TrackId& id : s_sp->heroCollage) remap(id);
    for (TrackRow& r : s_sp->pageTracks) remap(r.localId);
    for (TrackRow& r : s_sp->recommendedTracks) remap(r.localId);
    for (DownloadItem& d : s_sp->downloads) remap(d.savedId);
    if (s_sp->preResolvedTrackId != kNone) {
        remap(s_sp->preResolvedTrackId);
        if (s_sp->preResolvedTrackId == kNone) s_sp->preResolvedQueued = false;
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
    for (HFONT* f : {&s_sp->fontH1, &s_sp->fontH2, &s_sp->fontCard, &s_sp->fontSmall, &s_sp->fontGenre}) if (*f) DeleteObject(*f);
    if (s_sp->filterEdit) DestroyWindow(s_sp->filterEdit);
    if (s_sp->renameEdit) DestroyWindow(s_sp->renameEdit);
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
