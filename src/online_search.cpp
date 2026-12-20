// Unified online song search implementation (online_search.h).
#include "online_search.h"

#include "library.h"
#include "web_remote.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <mutex>
#include <thread>

namespace online {
namespace {

constexpr unsigned kSearchTimeoutMs = 10000;
constexpr size_t kMaxCacheEntries = 32;
constexpr size_t kMaxCachedTracks = 48;

std::string LowerAscii(std::string_view text) {
    std::string out(text);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
    return out;
}

bool WordInList(std::string_view w, const char* packed) {
    if (w.empty()) return false;
    const char* p = packed;
    while (*p) {
        while (*p == ' ') ++p;
        const char* start = p;
        while (*p && *p != ' ') ++p;
        if ((size_t)(p - start) == w.size() && std::char_traits<char>::compare(start, w.data(), w.size()) == 0)
            return true;
    }
    return false;
}

const char kMediaWords[] =
    "song songs music track tracks tune tunes beat beats hit hits anthem anthems banger bangers jam jams "
    "ballad ballads classic classics essential essentials playlist playlists mix vibe vibes radio soundtrack "
    "soundtracks ost";

const char kPluralMediaWords[] =
    "songs music tracks tunes beats hits anthems bangers jams ballads classics essentials playlist playlists "
    "mix vibes soundtracks ost";

const char kQualWords[] =
    "best top greatest popular famous trending viral ultimate good great nice cool awesome favorite favourite "
    "favorites favourites iconic legendary new old latest recent hot biggest most";

const char kFillerWords[] =
    "from of in the a an for to by with and or my all time ever give me some find show play what are like "
    "era decade year years list";

const char kGenreMoodWords[] =
    "rap hip hop hiphop rock pop jazz blues metal punk indie folk country soul funk disco rnb reggae ska "
    "classical electronic edm house techno trance dubstep dnb ambient lofi lo fi synthwave phonk trap drill "
    "grime kpop jpop latin salsa bossa afrobeat afrobeats reggaeton cumbia bachata flamenco bollywood celtic "
    "motown surf dub vgm citypop dreampop synthpop vaporwave hyperpop garage ukg boom bap nu gospel emo "
    "grunge shoegaze alt alternative hardcore prog psychedelic swing opera bluegrass americana chill sad happy "
    "workout gym study studying sleep sleeping focus party driving roadtrip summer winter rainy rain night "
    "midnight sunset beach morning acoustic piano guitar instrumental anime christmas xmas holiday festive "
    "love romantic heartbreak angry rage confident motivational cinematic epic cozy warm groovy funky jazzy "
    "relaxing relax calm upbeat energetic hype dark melancholy mellow retro oldies throwback dance club "
    "gaming coding coffee cafe meditation running cardio lifting breakup nostalgic smooth soft heavy hard";

const char* const kJunkWords[] = {
    "karaoke", "tribute", "lullaby", "lullabies", "ringtone", "8-bit", "8bit", "cover band",
    "originally performed", "sped up", "slowed", "nightcore", "8d audio", "commentary",
    "piano collections", "guitar collections", "music box", "instrumental cover",
};

const char* const kSeasonalWords[] = {
    "christmas", "xmas", "santa", "jingle", "mistletoe", "rudolph", "sleigh", "kalikimaka",
    "holly jolly", "feliz navidad", "silent night", "frosty", "winter wonderland", "underneath the tree",
    "noel", "carol",
};

uint16_t ParseYear4(std::string_view raw) {
    if (raw.size() < 4) return 0;
    uint16_t y = 0;
    for (size_t i = 0; i < 4; ++i) {
        if (raw[i] < '0' || raw[i] > '9') return 0;
        y = (uint16_t)(y * 10 + (raw[i] - '0'));
    }
    return (y >= 1900 && y <= 2099) ? y : 0;
}

uint16_t ParseDecadeToken(std::string_view tok) {
    if (tok.size() == 3 && tok[2] == 's' && tok[1] == '0' && tok[0] >= '0' && tok[0] <= '9') {
        const uint16_t d = (uint16_t)(tok[0] - '0') * 10;
        if (d >= 50) return (uint16_t)(1900 + d);
        if (d <= 20) return (uint16_t)(2000 + d);
    }
    if (tok.size() == 5 && tok[4] == 's' && tok[3] == '0') {
        const uint16_t y = ParseYear4(tok.substr(0, 4));
        if (y >= 1950 && y <= 2020) return y;
    }
    static const char* const kWords[] = {"fifties", "sixties", "seventies", "eighties", "nineties"};
    for (size_t i = 0; i < std::size(kWords); ++i)
        if (tok == kWords[i]) return (uint16_t)(1950 + i * 10);
    return 0;
}

std::string ShortDecade(uint16_t decade) {
    if (decade >= 1950 && decade <= 1990) return std::to_string(decade - 1900) + "s";
    if (decade >= 2000 && decade <= 2020) return std::to_string(decade) + "s";
    return {};
}

// Tiny stable descending insertion sort (N <= ~120); avoids std::stable_sort's per-type template bloat.
template <typename T>
void StableSortByScore(std::vector<T>& items, std::vector<int>& scores) {
    for (size_t i = 1; i < items.size(); ++i) {
        int sc = scores[i];
        T item = std::move(items[i]);
        size_t j = i;
        while (j > 0 && scores[j - 1] < sc) {
            scores[j] = scores[j - 1];
            items[j] = std::move(items[j - 1]);
            --j;
        }
        scores[j] = sc;
        items[j] = std::move(item);
    }
}

std::vector<std::string> TokenizeQuery(std::string_view text) {
    std::string low = LowerAscii(text);
    // Normalize decade apostrophes like 80's -> 80s and '80s -> 80s before splitting.
    std::string cleaned;
    cleaned.reserve(low.size());
    for (size_t i = 0; i < low.size(); ++i) {
        char c = low[i];
        if (c == '\'' && i + 1 < low.size() && low[i + 1] == 's' && i > 0 && low[i - 1] >= '0' && low[i - 1] <= '9')
            continue;
        if (c == '\'' && i + 2 < low.size() && low[i + 1] >= '0' && low[i + 1] <= '9') continue;
        if (c == '&') {
            // Keep "r&b" as "rnb".
            if (i > 0 && low[i - 1] == 'r' && i + 1 < low.size() && low[i + 1] == 'b') {
                cleaned += 'n';
                continue;
            }
            cleaned += ' ';
            continue;
        }
        unsigned char uc = (unsigned char)c;
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || uc >= 0x80) cleaned += c;
        else cleaned += ' ';
    }
    std::vector<std::string> out;
    for (size_t i = 0; i < cleaned.size();) {
        while (i < cleaned.size() && cleaned[i] == ' ') ++i;
        size_t j = i;
        while (j < cleaned.size() && cleaned[j] != ' ') ++j;
        if (j > i) out.push_back(cleaned.substr(i, j - i));
        i = j;
    }
    return out;
}

std::string JoinWords(const std::vector<std::string>& words) {
    std::string out;
    for (size_t i = 0; i < words.size(); ++i) {
        if (i) out += ' ';
        out += words[i];
    }
    return out;
}

bool HasJunkTerm(std::string_view text, std::string_view queryLower) {
    std::string low = LowerAscii(text);
    for (std::string_view j : kJunkWords) {
        if (low.find(j) != std::string::npos && queryLower.find(j) == std::string::npos) return true;
    }
    return false;
}

bool HasSeasonalTerm(std::string_view text, std::string_view queryLower) {
    for (std::string_view sw : kSeasonalWords)
        if (queryLower.find(sw) != std::string::npos) return false;
    if (queryLower.find("holiday") != std::string::npos || queryLower.find("winter") != std::string::npos ||
        queryLower.find("festive") != std::string::npos)
        return false;
    std::string low = LowerAscii(text);
    for (std::string_view sw : kSeasonalWords)
        if (low.find(sw) != std::string::npos) return true;
    return false;
}

int TrackQualityDelta(const SearchTrack& t, std::string_view queryLower, bool filterSeasonal) {
    int delta = 0;
    const std::string hay = t.title + " " + t.artist + " " + t.album;
    if (HasJunkTerm(hay, queryLower)) delta -= 95;
    if (filterSeasonal && HasSeasonalTerm(hay, queryLower)) delta -= 120;
    if (t.durationSec > 0 && t.durationSec < 70) delta -= 35;  // skip short skits/intros
    if (t.durationSec > 900 && queryLower.find("classical") == std::string::npos &&
        queryLower.find("mix") == std::string::npos && queryLower.find("ambient") == std::string::npos)
        delta -= 25;
    return delta;
}

bool MentionsOtherDecade(std::string_view lowerText, uint16_t wantedDecade) {
    static constexpr uint16_t kDecades[] = {1950, 1960, 1970, 1980, 1990, 2000, 2010, 2020};
    for (uint16_t d : kDecades) {
        if (d == wantedDecade) continue;
        const std::string full = std::to_string(d) + "s";
        if (lowerText.find(full) != std::string::npos) return true;
        if (d <= 1990) {
            const std::string sh = std::to_string(d - 1900) + "s";
            if (lowerText.find(sh) != std::string::npos) return true;
        }
    }
    return false;
}

bool MatchesDecadeText(std::string_view lowerText, uint16_t decade) {
    if (!decade) return false;
    const std::string full = std::to_string(decade) + "s";
    if (lowerText.find(full) != std::string::npos) return true;
    const std::string shortD = ShortDecade(decade);
    if (!shortD.empty() && lowerText.find(shortD) != std::string::npos) return true;
    if (decade == 1980 && lowerText.find("eighties") != std::string::npos) return true;
    if (decade == 1990 && lowerText.find("nineties") != std::string::npos) return true;
    if (decade == 1970 && lowerText.find("seventies") != std::string::npos) return true;
    if (decade == 1960 && lowerText.find("sixties") != std::string::npos) return true;
    return false;
}

std::string TrimUtf8(std::string_view text) {
    size_t a = 0, b = text.size();
    while (a < b && (unsigned char)text[a] <= ' ') ++a;
    while (b > a && (unsigned char)text[b - 1] <= ' ') --b;
    std::string out;
    bool space = false;
    for (size_t i = a; i < b; ++i) {
        unsigned char c = (unsigned char)text[i];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            space = !out.empty();
            continue;
        }
        if (space) out += ' ';
        space = false;
        out += (char)c;
    }
    return out;
}

unsigned ParseUInt(std::string_view text) {
    if (text.empty()) return 0;
    unsigned long long val = 0;
    for (char c : text) {
        if (c < '0' || c > '9') break;
        val = val * 10 + (unsigned)(c - '0');
        if (val > 86400000ull) return 0;
    }
    return (unsigned)val;
}

std::string StableFallbackId(const SearchTrack& t) {
    return (t.isAlbum ? "album:" : "name:") + t.artist + "\x1f" + t.title;
}

int MetadataScore(const SearchTrack& t) {
    int score = 0;
    if (t.source == "deezer") score += 3;
    else if (t.source == "itunes") score += 2;
    else score += 1;
    if (!t.album.empty()) score += 2;
    if (t.albumId != 0) ++score;
    if (t.durationSec > 0 || (t.isAlbum && t.trackCount > 0)) score += 2;
    if (!t.artworkUrl.empty()) ++score;
    return score;
}

uint64_t ParseAlbumId(std::string_view s) {
    if (s.empty() || s.size() > 20) return 0;
    uint64_t v = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return 0;
        v = v * 10 + (uint64_t)(c - '0');
    }
    return v;
}

std::string UpgradeItunesArt(std::string art) {
    if (!art.starts_with("https://")) return {};
    size_t sz = art.rfind("100x100");
    if (sz != std::string::npos) art = art.substr(0, sz) + "600x600" + art.substr(sz + 7);
    return art;
}

std::string DeezerCoverUrl(const web::JsonValue& obj) {
    for (const char* key : {"cover_xl", "cover_big", "cover_medium"}) {
        const std::string& url = obj.String(key);
        if (url.starts_with("https://")) return url;
    }
    return {};
}

std::string DeezerPictureUrl(const web::JsonValue& obj) {
    for (const char* key : {"picture_big", "picture_medium", "picture_xl"}) {
        const std::string& url = obj.String(key);
        if (url.starts_with("https://")) return url;
    }
    return {};
}

std::string ValidReleaseDate(std::string_view raw) {
    if (raw.size() < 4) return {};
    for (size_t i = 0; i < 4; ++i)
        if (raw[i] < '0' || raw[i] > '9') return {};
    if (raw.size() >= 10 && raw[4] == '-' && raw[7] == '-') return std::string(raw.substr(0, 10));
    return std::string(raw.substr(0, 4));
}

void FinaliseAlbumTracks(WebFetchTrackList& list) {
    unsigned maxDisc = 1;
    for (const WebTrack& w : list.tracks)
        if (w.discNo > maxDisc) maxDisc = w.discNo;
    const bool multiDisc = maxDisc > 1;
    const unsigned total = (unsigned)list.tracks.size();
    for (size_t i = 0; i < list.tracks.size(); ++i) {
        WebTrack& w = list.tracks[i];
        if (!multiDisc) {
            w.discNo = 0;
            w.discTotal = 0;
            if (w.trackNo == 0) w.trackNo = (unsigned)(i + 1);
            w.trackTotal = total;
            continue;
        }
        const unsigned d = w.discNo ? w.discNo : 1;
        unsigned inDisc = 0, before = 0;
        for (size_t j = 0; j < list.tracks.size(); ++j) {
            const unsigned dj = list.tracks[j].discNo ? list.tracks[j].discNo : 1;
            if (dj != d) continue;
            ++inDisc;
            if (j <= i) ++before;
        }
        w.discNo = d;
        w.discTotal = maxDisc;
        if (w.trackNo == 0) w.trackNo = before;
        w.trackTotal = inDisc;
    }
}

struct AlbumSchema {
    const char* site;
    const char* idKey;
    const char* titleKey;
    const char* discKey;
    const char* trackKey;
    const char* durKey;
    bool nestedArtist;
    bool durMillis;
    bool itunesFilter;
};

void ParseAlbumTrackArray(const web::JsonValue& arr, const AlbumSchema& s, const std::string& cover,
                          WebFetchTrackList& out) {
    out.playlist = false;
    if (arr.kind != web::JsonValue::Kind::Array) return;
    for (const auto& item : arr.items) {
        if (s.itunesFilter) {
            const std::string& wrapper = item.String("wrapperType");
            const std::string& kind = item.String("kind");
            if ((!wrapper.empty() && wrapper != "track") || (!kind.empty() && kind != "song")) continue;
        }
        std::string title = TrimUtf8(item.String(s.titleKey));
        if (title.empty()) continue;
        std::string artist = TrimUtf8(s.nestedArtist ? item["artist"].String("name") : item.String("artistName"));
        if (artist.empty()) artist = out.albumArtist;
        WebTrack w;
        w.site = s.site;
        w.id = TrimUtf8(item.String(s.idKey));
        if (w.id.empty()) w.id = "name:" + artist + "\x1f" + title;
        w.title = std::move(title);
        w.artist = std::move(artist);
        w.album = out.title;
        w.artworkUrl = cover;
        const unsigned rawDur = ParseUInt(item.String(s.durKey));
        w.durationSec = s.durMillis ? (rawDur ? (rawDur + 500) / 1000 : 0) : rawDur;
        w.discNo = ParseUInt(item.String(s.discKey));
        w.trackNo = ParseUInt(item.String(s.trackKey));
        out.tracks.push_back(std::move(w));
    }
    if (!out.tracks.empty()) FinaliseAlbumTracks(out);
}

Reply SearchGet(const SearchFetchFn& fetch, Cancel& cancel, const std::string& url) {
    return fetch ? fetch(url) : Get(url, cancel, kSearchTimeoutMs);
}

bool FetchAlbumById(const SearchFetchFn& fetch, Cancel& cancel, bool deezer, uint64_t id,
                    const SearchTrack& fallback, WebFetchTrackList& out) {
    if (!id || cancel.Stopped()) return false;
    const std::string idStr = std::to_string(id);
    if (deezer) {
        const Reply album = SearchGet(fetch, cancel, "https://api.deezer.com/album/" + idStr);
        if (cancel.Stopped() || album.status != 200) return false;
        const Reply tracks = SearchGet(fetch, cancel, "https://api.deezer.com/album/" + idStr + "/tracks?limit=200");
        if (cancel.Stopped()) return false;
        return ParseDeezerAlbum(album.body, tracks.status == 200 ? std::string_view(tracks.body) : std::string_view{},
                                fallback, out);
    }
    const Reply lookup =
        SearchGet(fetch, cancel, "https://itunes.apple.com/lookup?id=" + idStr + "&entity=song&limit=200");
    return !cancel.Stopped() && lookup.status == 200 && ParseItunesAlbum(lookup.body, fallback, out);
}

bool SameLoose(std::string_view a, std::string_view b) {
    const std::string la = LooseTitle(a), lb = LooseTitle(b);
    return !la.empty() && la == lb;
}

std::vector<std::string> LooseWords(std::string_view text) {
    std::string loose = LooseTitle(text);
    std::vector<std::string> words;
    for (size_t i = 0; i < loose.size();) {
        while (i < loose.size() && loose[i] == ' ') ++i;
        size_t j = i;
        while (j < loose.size() && loose[j] != ' ') ++j;
        if (j > i) words.push_back(loose.substr(i, j - i));
        i = j;
    }
    return words;
}

bool ContainsAllWords(const std::vector<std::string>& needle, const std::vector<std::string>& hay) {
    if (needle.empty()) return false;
    for (const std::string& w : needle) {
        bool found = false;
        for (const std::string& h : hay) {
            if (h == w || (w.size() >= 3 && h.starts_with(w))) {
                found = true;
                break;
            }
        }
        if (!found) return false;
    }
    return true;
}

bool TrackMatchesAllWords(const SearchTrack& t, const std::vector<std::string>& queryWords) {
    return ContainsAllWords(queryWords, LooseWords(t.title + " " + t.artist + " " + t.album));
}

bool AlbumStrongMatch(const SearchTrack& album, std::string_view clean, const std::vector<std::string>& queryWords) {
    return SameLoose(album.title, clean) || SameLoose(album.artist, clean) ||
           ContainsAllWords(queryWords, LooseWords(album.artist + " " + album.title));
}

void PushParsedAlbum(std::vector<SearchTrack>& out, const char* source, uint64_t albumId, std::string_view title,
                     std::string_view artist, std::string artworkUrl, unsigned trackCount, uint16_t year = 0) {
    if (!albumId) return;
    std::string cleanTitle = TrimUtf8(title);
    if (cleanTitle.empty()) return;
    SearchTrack a;
    a.source = source;
    a.albumId = albumId;
    a.id = "album:" + std::to_string(albumId);
    a.title = cleanTitle;
    a.album = std::move(cleanTitle);
    a.artist = TrimUtf8(artist);
    a.artworkUrl = std::move(artworkUrl);
    a.trackCount = trackCount;
    a.year = year;
    a.isAlbum = true;
    out.push_back(std::move(a));
}

uint64_t FindMatchingAlbumId(const web::JsonValue& arr, const char* idKey, const char* titleKey,
                               bool nestedArtist, std::string_view cleanAlbum, std::string_view cleanArtist) {
    if (arr.kind != web::JsonValue::Kind::Array) return 0;
    uint64_t fallbackId = 0;
    for (const auto& item : arr.items) {
        const uint64_t id = ParseAlbumId(TrimUtf8(item.String(idKey)));
        if (!id) continue;
        const std::string title = TrimUtf8(item.String(titleKey));
        if (!SameLoose(title, cleanAlbum)) continue;
        const std::string artist =
            TrimUtf8(nestedArtist ? item["artist"].String("name") : item.String("artistName"));
        if (cleanArtist.empty() || SameLoose(artist, cleanArtist)) return id;
        if (!fallbackId) fallbackId = id;
    }
    return fallbackId;
}

struct CacheEntry {
    std::string key;
    SearchIntent intent = SearchIntent::Direct;
    std::string modeLabel;
    std::vector<SearchTrack> tracks;
};

std::mutex& CacheMutex() {
    static auto* m = new std::mutex;
    return *m;
}

std::vector<CacheEntry>& Cache() {
    static auto* c = new std::vector<CacheEntry>;
    return *c;
}

bool LookupCache(const std::string& key, SearchReply& out) {
    std::lock_guard lock(CacheMutex());
    auto& cache = Cache();
    for (size_t i = 0; i < cache.size(); ++i) {
        if (cache[i].key != key) continue;
        out.intent = cache[i].intent;
        out.modeLabel = cache[i].modeLabel;
        out.tracks = cache[i].tracks;
        if (i + 1 < cache.size()) {
            CacheEntry moved = std::move(cache[i]);
            cache.erase(cache.begin() + (ptrdiff_t)i);
            cache.push_back(std::move(moved));
        }
        return true;
    }
    return false;
}

void StoreCache(const std::string& key, SearchIntent intent, const std::string& modeLabel,
                const std::vector<SearchTrack>& tracks) {
    std::lock_guard lock(CacheMutex());
    auto& cache = Cache();
    for (size_t i = 0; i < cache.size(); ++i) {
        if (cache[i].key == key) {
            cache.erase(cache.begin() + (ptrdiff_t)i);
            break;
        }
    }
    if (cache.size() >= kMaxCacheEntries) cache.erase(cache.begin());
    cache.push_back({key, intent, modeLabel, tracks});
}

// Two-tier diversity for discovery mixes: max 1 track per artist in the first `strictLead` rows
// (e.g. the whole first screen) and max `maxPerArtist` in `leadCount`, deferring repeats to the tail.
void DiversifyDiscovery(std::vector<SearchTrack>& tracks, size_t strictLead, size_t maxPerArtist, size_t leadCount) {
    if (tracks.size() <= 1) return;
    std::vector<SearchTrack> front, deferred;
    front.reserve(tracks.size());
    std::vector<std::pair<std::string, size_t>> counts;
    for (SearchTrack& t : tracks) {
        if (t.isAlbum || front.size() >= leadCount) {
            front.push_back(std::move(t));
            continue;
        }
        std::string a = LooseTitle(t.artist);
        if (a.empty()) a = LowerAscii(t.artist);
        size_t seen = 0;
        for (auto& kv : counts) {
            if (kv.first == a) {
                seen = kv.second;
                break;
            }
        }
        const size_t cap = front.size() < strictLead ? 1 : maxPerArtist;
        if (seen < cap) {
            bool updated = false;
            for (auto& kv : counts) {
                if (kv.first == a) {
                    ++kv.second;
                    updated = true;
                    break;
                }
            }
            if (!updated) counts.push_back({std::move(a), 1});
            front.push_back(std::move(t));
        } else {
            deferred.push_back(std::move(t));
        }
    }
    for (SearchTrack& t : deferred) front.push_back(std::move(t));
    tracks = std::move(front);
}

// Prevents duplicate covers of the exact same song title (e.g. multiple "White Christmas" versions)
// from crowding a discovery grid while keeping albums untouched.
void DedupeDiscoveryTitles(std::vector<SearchTrack>& tracks) {
    std::vector<SearchTrack> out;
    out.reserve(tracks.size());
    std::vector<std::string> seenTitles;
    for (SearchTrack& t : tracks) {
        if (t.isAlbum) {
            out.push_back(std::move(t));
            continue;
        }
        std::string lt = LooseTitle(t.title);
        if (lt.empty()) lt = LowerAscii(t.title);
        if (std::find(seenTitles.begin(), seenTitles.end(), lt) != seenTitles.end()) continue;
        seenTitles.push_back(std::move(lt));
        out.push_back(std::move(t));
    }
    tracks = std::move(out);
}

int ScorePlaylist(const SearchPlaylist& pl, const AnalyzedQuery& aq, std::string_view queryLower) {
    if (!pl.id || pl.title.empty()) return -1000;
    const std::string titleLow = LowerAscii(pl.title);
    const std::string creatorLow = LowerAscii(pl.creator);
    int score = 0;
    if (pl.trackCount > 0 && pl.trackCount < 5) score -= 45;
    else if (pl.trackCount >= 20 && pl.trackCount <= 220) score += 16;
    else if (pl.trackCount >= 8 && pl.trackCount <= 500) score += 6;

    if (creatorLow.find("deezer") != std::string::npos) score += 32;
    if (HasJunkTerm(pl.title, queryLower)) score -= 60;
    if (HasSeasonalTerm(pl.title, queryLower)) score -= 90;

    int matched = 0;
    int expected = 0;
    if (aq.decade) {
        ++expected;
        if (MatchesDecadeText(titleLow, aq.decade)) {
            ++matched;
            score += 44;
        } else if (MentionsOtherDecade(titleLow, aq.decade)) {
            score -= 48;
        }
    }
    const std::vector<std::string> titleWords = TokenizeQuery(pl.title);
    for (const std::string& tw : aq.topicWords) {
        if (ParseDecadeToken(tw)) continue;
        ++expected;
        bool hit = false;
        for (const std::string& pw : titleWords) {
            if (pw == tw || (tw.size() >= 4 && pw.starts_with(tw))) {
                hit = true;
                break;
            }
            if (tw == "rap" && (pw == "hip" || pw == "hiphop")) {
                hit = true;
                break;
            }
            if ((tw == "hip" || tw == "hiphop") && pw == "rap") {
                hit = true;
                break;
            }
        }
        if (hit) {
            ++matched;
            score += 22;
        }
    }
    if (expected > 0 && matched == expected) score += 36;
    return score;
}

bool IsPluralOrMassMedia(std::string_view w) { return WordInList(w, kPluralMediaWords); }

}  // namespace

WebTrack SearchTrack::ToWebTrack() const {
    WebTrack w;
    w.site = source.empty() ? std::string("deezer") : source;
    w.id = !id.empty() ? id : StableFallbackId(*this);
    w.title = title;
    w.artist = artist;
    w.album = album;
    w.artworkUrl = artworkUrl;
    w.durationSec = durationSec;
    w.trackNo = trackNo;
    w.trackTotal = trackTotal;
    w.discNo = discNo;
    w.discTotal = discTotal;
    return w;
}

std::string SearchTrack::ThumbnailUrl() const {
    if (!artworkUrl.starts_with("https://")) return {};
    std::string out = artworkUrl;
    if (source == "deezer" || out.find("dzcdn.net") != std::string::npos) {
        for (const char* big : {"1000x1000", "500x500"}) {
            const size_t pos = out.rfind(big);
            if (pos != std::string::npos) {
                out.replace(pos, std::char_traits<char>::length(big), "250x250");
                return out;
            }
        }
    } else if (source == "itunes" || out.find("mzstatic.com") != std::string::npos) {
        const size_t pos = out.rfind("600x600");
        if (pos != std::string::npos) {
            out.replace(pos, 7, "200x200");
            return out;
        }
    }
    return out;
}

bool SearchableQuery(std::wstring_view query) {
    std::string q = NormalizeSearchQuery(query);
    if (q.size() < 2) return false;
    std::string low = LowerAscii(q);
    if (low.find("missing:") != std::string::npos) return false;
    return true;
}

std::string NormalizeSearchQuery(std::wstring_view query) {
    std::string s = TrimUtf8(ToUtf8(std::wstring(query)));
    if (s.size() >= 2 && s.front() == '"' && s.back() == '"')
        s = TrimUtf8(std::string_view(s).substr(1, s.size() - 2));
    return s;
}

AnalyzedQuery AnalyzeSearchQuery(std::string_view query) {
    AnalyzedQuery out;
    const std::vector<std::string> tokens = TokenizeQuery(query);
    if (tokens.empty()) return out;

    // 0. Artist similarity / radio queries: "songs like Daft Punk", "music similar to Radiohead",
    // "artists like Kendrick Lamar", "similar to Pink Floyd", "sounds like Tame Impala".
    for (size_t i = 0; i < tokens.size(); ++i) {
        size_t after = 0;
        if (tokens[i] == "similar" && i + 1 < tokens.size() && tokens[i + 1] == "to") {
            after = i + 2;
        } else if (tokens[i] == "like" && i > 0 &&
                   (WordInList(tokens[i - 1], kMediaWords) || tokens[i - 1] == "artist" ||
                    tokens[i - 1] == "artists" || tokens[i - 1] == "bands" || tokens[i - 1] == "sounds")) {
            after = i + 1;
        }
        if (after > 0 && after < tokens.size() && tokens.size() - after <= 5) {
            std::vector<std::string> seed(tokens.begin() + (ptrdiff_t)after, tokens.end());
            out.intent = SearchIntent::Similar;
            out.topicWords = seed;
            out.topic = JoinWords(seed);
            out.playlistQuery = out.topic + " radio";
            out.modeLabel = "Songs like " + out.topic;
            return out;
        }
    }

    // Natural-language activity / vibe queries: "songs to cry to", "music for studying", "beats for coding".
    if (tokens.size() >= 3 && IsPluralOrMassMedia(tokens[0]) && (tokens[1] == "for" || tokens[1] == "to")) {
        std::vector<std::string> words;
        for (size_t i = 2; i < tokens.size(); ++i)
            if (!WordInList(tokens[i], kFillerWords)) words.push_back(tokens[i]);
        if (!words.empty()) {
            out.intent = SearchIntent::Browse;
            out.topicWords = words;
            out.topic = JoinWords(words);
            out.playlistQuery = out.topic;
            out.modeLabel = "Picks for " + out.topic;
            return out;
        }
    }

    bool hasMedia = false;
    bool hasPluralMedia = false;
    bool hasQual = false;
    uint16_t decade = 0;
    std::vector<std::string> genreMood;
    std::vector<std::string> otherTopic;

    for (size_t i = 0; i < tokens.size(); ++i) {
        const std::string& tok = tokens[i];
        if (uint16_t d = ParseDecadeToken(tok)) {
            if (!decade) decade = d;
            continue;
        }
        // A 4-digit year like 1985 paired with "from"/"in"/media/genre behaves as its decade.
        if (tok.size() == 4) {
            const uint16_t y = ParseYear4(tok);
            if (y >= 1950 && y <= 2029 && i > 0 &&
                (tokens[i - 1] == "from" || tokens[i - 1] == "in" || tokens[i - 1] == "of")) {
                if (!decade) decade = (uint16_t)((y / 10) * 10);
                continue;
            }
        }
        if (WordInList(tok, kMediaWords)) {
            hasMedia = true;
            if (IsPluralOrMassMedia(tok)) hasPluralMedia = true;
            continue;
        }
        if (WordInList(tok, kQualWords)) {
            hasQual = true;
            continue;
        }
        if (WordInList(tok, kFillerWords)) continue;
        if (WordInList(tok, kGenreMoodWords)) genreMood.push_back(tok);
        else otherTopic.push_back(tok);
    }

    const std::string shortDec = ShortDecade(decade);

    // 1. Pure chart/popular request (e.g. "top songs", "best music", "popular hits").
    if (!decade && genreMood.empty() && otherTopic.empty() && (hasPluralMedia || (hasQual && hasMedia))) {
        out.intent = SearchIntent::Chart;
        out.topic = "top hits";
        out.playlistQuery = "top hits";
        out.modeLabel = "Popular charts";
        return out;
    }

    // 2. Genre / mood / activity / decade discovery (e.g. "rap songs", "best rock music from 1980s",
    // "90s hip hop", "chill lofi beats", "workout music").
    if ((decade || !genreMood.empty()) &&
        (hasPluralMedia || (hasQual && (hasMedia || otherTopic.empty())) || otherTopic.empty())) {
        out.intent = SearchIntent::Browse;
        out.decade = decade;
        std::vector<std::string> ordered;
        if (!shortDec.empty()) ordered.push_back(shortDec);
        for (const std::string& w : genreMood) ordered.push_back(w);
        for (const std::string& w : otherTopic) ordered.push_back(w);
        out.topicWords = ordered;
        out.topic = JoinWords(ordered);
        if (ordered.size() == 1 && (decade || hasQual || hasPluralMedia))
            out.playlistQuery = out.topic + " hits";
        else
            out.playlistQuery = out.topic;
        out.modeLabel = "Picks for " + out.topic;
        return out;
    }

    // 3. Artist top-tracks query (e.g. "best queen songs", "drake hits", "kendrick lamar songs").
    // Requires a trailing plural/mass media word and a non-media lead word so real titles like
    // "Songs About Jane" or "Artist A Song" stay Direct.
    if (!decade && genreMood.empty() && !otherTopic.empty() && otherTopic.size() <= 4 &&
        IsPluralOrMassMedia(tokens.back()) && !WordInList(tokens.front(), kMediaWords) &&
        otherTopic.front() != "about") {
        out.intent = SearchIntent::ArtistTop;
        out.topicWords = otherTopic;
        out.topic = JoinWords(otherTopic);
        out.playlistQuery = "best of " + out.topic;
        out.modeLabel = "Top tracks for " + out.topic;
        return out;
    }

    return out;
}

void PushParsedTrack(std::vector<SearchTrack>& out, SearchTrack& t, std::string_view title, std::string_view artist,
                     std::string_view album) {
    t.title = TrimUtf8(title);
    if (t.title.empty()) return;
    t.artist = TrimUtf8(artist);
    t.album = TrimUtf8(album);
    if (t.id.empty()) t.id = StableFallbackId(t);
    out.push_back(std::move(t));
}

void ParseDeezerTrackObj(const web::JsonValue& item, std::vector<SearchTrack>& out) {
    SearchTrack t;
    t.source = "deezer";
    t.id = item.String("id");
    const web::JsonValue& album = item["album"];
    t.albumId = ParseAlbumId(TrimUtf8(album.String("id")));
    t.durationSec = ParseUInt(item.String("duration"));
    t.rank = ParseUInt(item.String("rank"));
    t.trackNo = ParseUInt(item.String("track_position"));
    t.discNo = ParseUInt(item.String("disk_number"));
    t.artworkUrl = DeezerCoverUrl(album);
    PushParsedTrack(out, t, item.String("title"), item["artist"].String("name"), album.String("title"));
}

std::vector<SearchTrack> ParseDeezerSearchTracks(std::string_view json) {
    std::vector<SearchTrack> out;
    web::JsonValue root;
    if (!web::ParseJson(json, root) || root.kind != web::JsonValue::Kind::Object) return out;
    const web::JsonValue& data = root["data"];
    if (data.kind != web::JsonValue::Kind::Array) return out;
    for (const auto& item : data.items) ParseDeezerTrackObj(item, out);
    return out;
}

std::vector<SearchTrack> ParseDeezerSearchAlbums(std::string_view json) {
    std::vector<SearchTrack> out;
    web::JsonValue root;
    if (!web::ParseJson(json, root) || root.kind != web::JsonValue::Kind::Object) return out;
    const web::JsonValue& data = root["data"];
    if (data.kind != web::JsonValue::Kind::Array) return out;
    for (const auto& item : data.items) {
        // Track objects carry nested "album" and "duration"; skip them if a mock shares one reply.
        if (item["album"].kind == web::JsonValue::Kind::Object || !item.String("duration").empty()) continue;
        const uint64_t aid = ParseAlbumId(TrimUtf8(item.String("id")));
        PushParsedAlbum(out, "deezer", aid, item.String("title"), item["artist"].String("name"),
                        DeezerCoverUrl(item), ParseUInt(item.String("nb_tracks")),
                        ParseYear4(TrimUtf8(item.String("release_date"))));
    }
    return out;
}

std::vector<SearchPlaylist> ParseDeezerSearchPlaylists(std::string_view json) {
    std::vector<SearchPlaylist> out;
    web::JsonValue root;
    if (!web::ParseJson(json, root) || root.kind != web::JsonValue::Kind::Object) return out;
    const web::JsonValue& data = root["data"];
    if (data.kind != web::JsonValue::Kind::Array) return out;
    for (const auto& item : data.items) {
        const uint64_t pid = ParseAlbumId(TrimUtf8(item.String("id")));
        std::string title = TrimUtf8(item.String("title"));
        if (!pid || title.empty()) continue;
        SearchPlaylist p;
        p.id = pid;
        p.title = std::move(title);
        p.creator = TrimUtf8(item["user"].String("name"));
        p.coverUrl = DeezerPictureUrl(item);
        p.trackCount = ParseUInt(item.String("nb_tracks"));
        out.push_back(std::move(p));
    }
    return out;
}

std::vector<SearchArtist> ParseDeezerSearchArtists(std::string_view json) {
    std::vector<SearchArtist> out;
    web::JsonValue root;
    if (!web::ParseJson(json, root) || root.kind != web::JsonValue::Kind::Object) return out;
    const web::JsonValue& data = root["data"];
    if (data.kind != web::JsonValue::Kind::Array) return out;
    for (const auto& item : data.items) {
        const uint64_t aid = ParseAlbumId(TrimUtf8(item.String("id")));
        std::string name = TrimUtf8(item.String("name"));
        if (!aid || name.empty()) continue;
        out.push_back({aid, std::move(name), DeezerPictureUrl(item)});
    }
    return out;
}

std::vector<SearchTrack> ParseDeezerAlbumTrackList(std::string_view json, const SearchTrack& album) {
    std::vector<SearchTrack> out;
    web::JsonValue root;
    if (!web::ParseJson(json, root) || root.kind != web::JsonValue::Kind::Object) return out;
    const web::JsonValue& data = root["data"];
    if (data.kind != web::JsonValue::Kind::Array) return out;
    for (const auto& item : data.items) {
        SearchTrack t;
        t.source = "deezer";
        t.id = item.String("id");
        t.albumId = album.albumId;
        t.durationSec = ParseUInt(item.String("duration"));
        t.rank = ParseUInt(item.String("rank"));
        t.trackNo = ParseUInt(item.String("track_position"));
        t.discNo = ParseUInt(item.String("disk_number"));
        t.artworkUrl = album.artworkUrl;
        std::string artist = TrimUtf8(item["artist"].String("name"));
        if (artist.empty()) artist = album.artist;
        PushParsedTrack(out, t, item.String("title"), artist, album.title);
    }
    return out;
}

std::vector<SearchTrack> ParseItunesSearchTracks(std::string_view json) {
    std::vector<SearchTrack> out;
    web::JsonValue root;
    if (!web::ParseJson(json, root) || root.kind != web::JsonValue::Kind::Object) return out;
    const web::JsonValue& results = root["results"];
    if (results.kind != web::JsonValue::Kind::Array) return out;
    for (const auto& item : results.items) {
        const std::string kind = item.String("kind");
        if (!kind.empty() && kind != "song") continue;
        SearchTrack t;
        t.source = "itunes";
        t.id = item.String("trackId");
        t.albumId = ParseAlbumId(TrimUtf8(item.String("collectionId")));
        const unsigned ms = ParseUInt(item.String("trackTimeMillis"));
        t.durationSec = ms ? (ms + 500) / 1000 : 0;
        t.year = ParseYear4(TrimUtf8(item.String("releaseDate")));
        t.trackNo = ParseUInt(item.String("trackNumber"));
        t.discNo = ParseUInt(item.String("discNumber"));
        t.artworkUrl = UpgradeItunesArt(item.String("artworkUrl100"));
        PushParsedTrack(out, t, item.String("trackName"), item.String("artistName"), item.String("collectionName"));
    }
    return out;
}

std::vector<SearchTrack> ParseItunesSearchAlbums(std::string_view json) {
    std::vector<SearchTrack> out;
    web::JsonValue root;
    if (!web::ParseJson(json, root) || root.kind != web::JsonValue::Kind::Object) return out;
    const web::JsonValue& results = root["results"];
    if (results.kind != web::JsonValue::Kind::Array) return out;
    for (const auto& item : results.items) {
        const std::string& wt = item.String("wrapperType");
        if ((!wt.empty() && wt != "collection") || !item.String("trackId").empty()) continue;
        const uint64_t cid = ParseAlbumId(TrimUtf8(item.String("collectionId")));
        PushParsedAlbum(out, "itunes", cid, item.String("collectionName"), item.String("artistName"),
                        UpgradeItunesArt(item.String("artworkUrl100")), ParseUInt(item.String("trackCount")),
                        ParseYear4(TrimUtf8(item.String("releaseDate"))));
    }
    return out;
}

std::vector<SearchTrack> FromYouTubeCandidates(const std::vector<yt::Candidate>& candidates) {
    std::vector<SearchTrack> out;
    for (const yt::Candidate& c : candidates) {
        if (c.id.empty() || c.title.empty()) continue;
        SearchTrack t;
        t.source = "youtube";
        t.id = c.id;
        t.title = TrimUtf8(c.title);
        t.artist = TrimUtf8(c.channel);
        t.durationSec = c.durationSec;
        t.artworkUrl = "https://i.ytimg.com/vi/" + c.id + "/hqdefault.jpg";
        out.push_back(std::move(t));
    }
    return out;
}

void DedupeSearchTracks(std::vector<SearchTrack>& tracks, size_t maxResults) {
    std::vector<SearchTrack> out;
    struct Key {
        bool isAlbum = false;
        std::string artist;
        std::string title;
        bool operator==(const Key&) const = default;
    };
    std::vector<Key> keys;
    for (auto& t : tracks) {
        if (t.title.empty()) continue;
        std::string a = LooseTitle(t.artist);
        std::string title = LooseTitle(t.title);
        if (a.empty()) a = LowerAscii(t.artist);
        if (title.empty()) title = LowerAscii(t.title);
        Key key{t.isAlbum, std::move(a), std::move(title)};
        bool replaced = false;
        for (size_t i = 0; i < keys.size(); ++i) {
            if (keys[i] == key) {
                if (MetadataScore(t) > MetadataScore(out[i])) out[i] = std::move(t);
                replaced = true;
                break;
            }
        }
        if (!replaced) {
            keys.push_back(std::move(key));
            out.push_back(std::move(t));
        }
    }
    if (maxResults && out.size() > maxResults) out.resize(maxResults);
    tracks = std::move(out);
}

void FilterUnownedTracks(std::vector<SearchTrack>& tracks, const import::OwnedIndex& owned) {
    if (owned.Size() == 0) return;
    std::wstring unused;
    size_t write = 0;
    for (size_t i = 0; i < tracks.size(); ++i) {
        SearchTrack& t = tracks[i];
        if (!t.isAlbum && !t.artist.empty() && !t.title.empty() && owned.Find(t.artist, t.title, unused)) continue;
        if (write != i) tracks[write] = std::move(t);
        ++write;
    }
    tracks.resize(write);
}

void ClearSearchCache() {
    std::lock_guard lock(CacheMutex());
    Cache().clear();
    Cache().shrink_to_fit();
}

SearchReply SearchTracks(const std::string& query, const import::OwnedIndex& owned, Cancel& cancel,
                         size_t maxResults, const SearchFetchFn& fetch, const SearchYtFn& ytSearch) {
    SearchReply reply;
    const std::string clean = TrimUtf8(query);
    if (clean.size() < 2) {
        reply.ok = true;
        return reply;
    }
    const std::string cacheKey = LowerAscii(clean);
    if (LookupCache(cacheKey, reply)) {
        reply.ok = true;
        reply.fromCache = true;
        FilterUnownedTracks(reply.tracks, owned);
        if (maxResults && reply.tracks.size() > maxResults) reply.tracks.resize(maxResults);
        return reply;
    }

    auto doGet = [&](const std::string& url) {
        return fetch ? fetch(url) : Get(url, cancel, kSearchTimeoutMs);
    };

    const AnalyzedQuery aq = AnalyzeSearchQuery(clean);
    reply.intent = aq.intent;
    reply.modeLabel = aq.modeLabel;

    bool anyAnswered = false;
    std::vector<SearchTrack> found;

    auto fetchCuratedPlaylists = [&](const std::string& plQuery, const std::string& altQuery, size_t maxPlaylists) {
        std::vector<SearchPlaylist> playlists;
        const Reply pr = doGet("https://api.deezer.com/search/playlist?limit=10&q=" + UrlEncode(plQuery));
        if (cancel.Stopped()) return false;
        if (pr.status == 200) {
            anyAnswered = true;
            playlists = ParseDeezerSearchPlaylists(pr.body);
        }
        if (playlists.empty() && !altQuery.empty() && altQuery != plQuery && !cancel.Stopped()) {
            const Reply pr2 = doGet("https://api.deezer.com/search/playlist?limit=10&q=" + UrlEncode(altQuery));
            if (cancel.Stopped()) return false;
            if (pr2.status == 200) {
                anyAnswered = true;
                playlists = ParseDeezerSearchPlaylists(pr2.body);
            }
        }
        if (playlists.empty()) return true;

        std::vector<int> plScores;
        plScores.reserve(playlists.size());
        for (const SearchPlaylist& pl : playlists) plScores.push_back(ScorePlaylist(pl, aq, cacheKey));
        StableSortByScore(playlists, plScores);

        std::vector<std::string> poolKeys;
        std::vector<SearchTrack> poolTracks;
        std::vector<int> poolScores;

        const size_t pickCount = std::min(maxPlaylists, playlists.size());
        for (size_t pi = 0; pi < pickCount; ++pi) {
            if (cancel.Stopped()) return false;
            const SearchPlaylist& pl = playlists[pi];
            const bool editorial = LowerAscii(pl.creator).find("deezer") != std::string::npos;
            const Reply tr =
                doGet("https://api.deezer.com/playlist/" + std::to_string(pl.id) + "/tracks?limit=35");
            if (cancel.Stopped()) return false;
            if (tr.status != 200) continue;
            anyAnswered = true;
            std::vector<SearchTrack> list = ParseDeezerSearchTracks(tr.body);
            std::vector<std::string> seenInPlaylist;
            for (size_t pos = 0; pos < list.size(); ++pos) {
                SearchTrack& t = list[pos];
                std::string a = LooseTitle(t.artist);
                std::string ti = LooseTitle(t.title);
                if (a.empty()) a = LowerAscii(t.artist);
                if (ti.empty()) ti = LowerAscii(t.title);
                std::string k = a + "\x1f" + ti;
                if (std::find(seenInPlaylist.begin(), seenInPlaylist.end(), k) != seenInPlaylist.end()) continue;
                seenInPlaylist.push_back(k);

                const int posBonus = std::max(0, 24 - (int)pos);
                const int rankBonus = (int)std::min<uint32_t>(55, t.rank / 18000);
                const int qualDelta = TrackQualityDelta(t, cacheKey, true);
                const int contrib = (editorial ? 22 : 0) + posBonus + rankBonus + qualDelta;

                bool merged = false;
                for (size_t vi = 0; vi < poolKeys.size(); ++vi) {
                    if (poolKeys[vi] == k) {
                        poolScores[vi] += 120 + (editorial ? 14 : 0) + posBonus / 2;
                        if (MetadataScore(t) > MetadataScore(poolTracks[vi]) || t.rank > poolTracks[vi].rank)
                            poolTracks[vi] = std::move(t);
                        merged = true;
                        break;
                    }
                }
                if (!merged) {
                    poolKeys.push_back(std::move(k));
                    poolTracks.push_back(std::move(t));
                    poolScores.push_back(100 + contrib);
                }
            }
        }

        StableSortByScore(poolTracks, poolScores);
        for (SearchTrack& t : poolTracks) found.push_back(std::move(t));
        DedupeDiscoveryTitles(found);
        DiversifyDiscovery(found, 12, 2, 32);
        return true;
    };

    auto lookupDeezerArtist = [&](const std::string& name, SearchArtist& best) {
        const Reply ar = doGet("https://api.deezer.com/search/artist?limit=4&q=" + UrlEncode(name));
        if (cancel.Stopped()) return false;
        if (ar.status == 200) {
            anyAnswered = true;
            const auto artists = ParseDeezerSearchArtists(ar.body);
            for (const SearchArtist& a : artists) {
                if (SameLoose(a.name, name)) {
                    best = a;
                    return true;
                }
            }
            if (!artists.empty()) best = artists.front();
        }
        return true;
    };

    if (aq.intent == SearchIntent::Similar) {
        SearchArtist seed;
        if (!lookupDeezerArtist(aq.topic, seed)) {
            reply.error = "cancelled";
            return reply;
        }
        if (seed.id && !cancel.Stopped()) {
            reply.modeLabel = "Songs like " + seed.name;
            const Reply rr = doGet("https://api.deezer.com/artist/" + std::to_string(seed.id) + "/radio?limit=45");
            if (cancel.Stopped()) {
                reply.error = "cancelled";
                return reply;
            }
            if (rr.status == 200) {
                anyAnswered = true;
                std::vector<SearchTrack> radio = ParseDeezerSearchTracks(rr.body);
                std::vector<int> scores;
                scores.reserve(radio.size());
                int seedSeen = 0;
                for (size_t i = 0; i < radio.size(); ++i) {
                    int sc = 100 + (int)std::min<uint32_t>(55, radio[i].rank / 18000) + std::max(0, 20 - (int)i) +
                             TrackQualityDelta(radio[i], cacheKey, true);
                    if (SameLoose(radio[i].artist, seed.name)) {
                        ++seedSeen;
                        // Keep at most 1-2 anchor tracks by the seed artist so similar artists shine.
                        sc -= seedSeen <= 1 ? 15 : 80;
                    }
                    scores.push_back(sc);
                }
                StableSortByScore(radio, scores);
                found = std::move(radio);
                DedupeDiscoveryTitles(found);
                DiversifyDiscovery(found, 12, 2, 32);
            }
        }
        if (found.empty() && !cancel.Stopped()) {
            if (!fetchCuratedPlaylists(aq.playlistQuery, aq.topic, 3)) {
                reply.error = "cancelled";
                return reply;
            }
        }
    } else if (aq.intent == SearchIntent::Chart) {
        std::vector<SearchTrack> chartTracks;
        const Reply ch = doGet("https://api.deezer.com/chart/0/tracks?limit=45");
        if (cancel.Stopped()) {
            reply.error = "cancelled";
            return reply;
        }
        if (ch.status == 200) {
            anyAnswered = true;
            chartTracks = ParseDeezerSearchTracks(ch.body);
        }
        // Blend global charts with editorial "Top Hits" playlists and demote unrequested seasonal tracks.
        if (!cancel.Stopped()) {
            if (!fetchCuratedPlaylists("top hits", "global hits", 2)) {
                reply.error = "cancelled";
                return reply;
            }
        }
        if (!chartTracks.empty()) {
            std::vector<SearchTrack> merged;
            std::vector<int> scores;
            for (size_t i = 0; i < chartTracks.size(); ++i) {
                int sc = 135 + std::max(0, 30 - (int)i) + (int)std::min<uint32_t>(50, chartTracks[i].rank / 20000) +
                         TrackQualityDelta(chartTracks[i], cacheKey, true);
                merged.push_back(std::move(chartTracks[i]));
                scores.push_back(sc);
            }
            for (size_t i = 0; i < found.size(); ++i) {
                int sc = 120 + std::max(0, 26 - (int)i) + (int)std::min<uint32_t>(50, found[i].rank / 20000) +
                         TrackQualityDelta(found[i], cacheKey, true);
                merged.push_back(std::move(found[i]));
                scores.push_back(sc);
            }
            StableSortByScore(merged, scores);
            found = std::move(merged);
            DedupeDiscoveryTitles(found);
            DiversifyDiscovery(found, 12, 2, 32);
        }
        if (found.empty() && !cancel.Stopped()) {
            const Reply it = doGet("https://itunes.apple.com/search?media=music&entity=song&limit=40&term=top+hits");
            if (cancel.Stopped()) {
                reply.error = "cancelled";
                return reply;
            }
            if (it.status == 200) {
                anyAnswered = true;
                found = ParseItunesSearchTracks(it.body);
                DedupeDiscoveryTitles(found);
                DiversifyDiscovery(found, 12, 2, 32);
            }
        }
    } else if (aq.intent == SearchIntent::Browse) {
        if (!fetchCuratedPlaylists(aq.playlistQuery, aq.topic, 3)) {
            reply.error = "cancelled";
            return reply;
        }
        // Fallback to iTunes with decade and anti-junk scoring if Deezer playlists came up empty.
        if (found.empty() && !cancel.Stopped()) {
            const Reply it = doGet("https://itunes.apple.com/search?media=music&entity=song&limit=45&term=" +
                                   UrlEncode(aq.topic));
            if (cancel.Stopped()) {
                reply.error = "cancelled";
                return reply;
            }
            if (it.status == 200) {
                anyAnswered = true;
                std::vector<SearchTrack> list = ParseItunesSearchTracks(it.body);
                std::vector<int> scores;
                scores.reserve(list.size());
                for (size_t i = 0; i < list.size(); ++i) {
                    int sc = std::max(0, 30 - (int)i) + TrackQualityDelta(list[i], cacheKey, true);
                    if (aq.decade && list[i].year >= aq.decade && list[i].year <= aq.decade + 9) sc += 80;
                    scores.push_back(sc);
                }
                StableSortByScore(list, scores);
                for (SearchTrack& t : list) found.push_back(std::move(t));
                DedupeDiscoveryTitles(found);
                DiversifyDiscovery(found, 12, 2, 32);
            }
        }
    } else if (aq.intent == SearchIntent::ArtistTop) {
        const std::string encTopic = UrlEncode(aq.topic);
        std::vector<SearchTrack> tracks, albums;
        SearchArtist artist;
        if (!lookupDeezerArtist(aq.topic, artist)) {
            reply.error = "cancelled";
            return reply;
        }
        if (artist.id && !cancel.Stopped()) {
            reply.modeLabel = "Top tracks for " + artist.name;
            const Reply top = doGet("https://api.deezer.com/artist/" + std::to_string(artist.id) + "/top?limit=40");
            if (cancel.Stopped()) {
                reply.error = "cancelled";
                return reply;
            }
            if (top.status == 200) {
                anyAnswered = true;
                tracks = ParseDeezerSearchTracks(top.body);
            }
            const Reply al = doGet("https://api.deezer.com/artist/" + std::to_string(artist.id) + "/albums?limit=8");
            if (cancel.Stopped()) {
                reply.error = "cancelled";
                return reply;
            }
            if (al.status == 200) {
                anyAnswered = true;
                albums = ParseDeezerSearchAlbums(al.body);
                for (SearchTrack& a : albums)
                    if (a.artist.empty()) a.artist = artist.name;
            }
        }
        if (tracks.empty() && !cancel.Stopped()) {
            const Reply tr = doGet("https://api.deezer.com/search/track?limit=35&q=" + encTopic);
            if (cancel.Stopped()) {
                reply.error = "cancelled";
                return reply;
            }
            if (tr.status == 200) {
                anyAnswered = true;
                tracks = ParseDeezerSearchTracks(tr.body);
            }
        }
        if (albums.empty() && !cancel.Stopped()) {
            const Reply al = doGet("https://api.deezer.com/search/album?limit=6&q=" + encTopic);
            if (cancel.Stopped()) {
                reply.error = "cancelled";
                return reply;
            }
            if (al.status == 200) {
                anyAnswered = true;
                albums = ParseDeezerSearchAlbums(al.body);
            }
        }
        if (tracks.empty() && albums.empty() && !cancel.Stopped()) {
            const Reply itr =
                doGet("https://itunes.apple.com/search?media=music&entity=song&limit=35&term=" + encTopic);
            if (cancel.Stopped()) {
                reply.error = "cancelled";
                return reply;
            }
            if (itr.status == 200) {
                anyAnswered = true;
                tracks = ParseItunesSearchTracks(itr.body);
            }
            const Reply ial =
                doGet("https://itunes.apple.com/search?media=music&entity=album&limit=5&term=" + encTopic);
            if (cancel.Stopped()) {
                reply.error = "cancelled";
                return reply;
            }
            if (ial.status == 200) {
                anyAnswered = true;
                albums = ParseItunesSearchAlbums(ial.body);
            }
        }
        const std::vector<std::string> subjectWords = LooseWords(artist.name.empty() ? aq.topic : artist.name);
        std::vector<int> scores;
        scores.reserve(tracks.size());
        for (size_t i = 0; i < tracks.size(); ++i) {
            int sc = (int)std::min<uint32_t>(80, tracks[i].rank / 12000) + std::max(0, 20 - (int)i) +
                     TrackQualityDelta(tracks[i], cacheKey, false);
            if (SameLoose(tracks[i].artist, artist.name.empty() ? aq.topic : artist.name)) sc += 120;
            else if (ContainsAllWords(subjectWords, LooseWords(tracks[i].artist))) sc += 75;
            scores.push_back(sc);
        }
        StableSortByScore(tracks, scores);
        for (SearchTrack& t : tracks) found.push_back(std::move(t));
        for (SearchTrack& a : albums)
            if (SameLoose(a.artist, artist.name.empty() ? aq.topic : artist.name) ||
                ContainsAllWords(subjectWords, LooseWords(a.artist)))
                found.push_back(std::move(a));
    } else {
        const std::string enc = UrlEncode(clean);
        std::vector<SearchTrack> tracks, albums, albumTracks;

        auto queryCatalog = [&](const std::string& trackUrl, const std::string& albumUrl, bool deezer) {
            const Reply tr = doGet(trackUrl);
            if (cancel.Stopped()) return false;
            if (tr.status == 200) {
                anyAnswered = true;
                tracks = deezer ? ParseDeezerSearchTracks(tr.body) : ParseItunesSearchTracks(tr.body);
            }
            const Reply al = doGet(albumUrl);
            if (cancel.Stopped()) return false;
            if (al.status == 200) {
                anyAnswered = true;
                albums = deezer ? ParseDeezerSearchAlbums(al.body) : ParseItunesSearchAlbums(al.body);
            }
            return true;
        };

        // Clean catalog metadata first (Deezer, then iTunes), querying both tracks and albums so
        // searching an album or artist name surfaces the album and its songs too.
        if (!queryCatalog("https://api.deezer.com/search/track?limit=30&q=" + enc,
                          "https://api.deezer.com/search/album?limit=8&q=" + enc, true)) {
            reply.error = "cancelled";
            return reply;
        }
        if (tracks.empty() && albums.empty() && !cancel.Stopped()) {
            if (!queryCatalog("https://itunes.apple.com/search?media=music&entity=song&limit=30&term=" + enc,
                              "https://itunes.apple.com/search?media=music&entity=album&limit=6&term=" + enc, false)) {
                reply.error = "cancelled";
                return reply;
            }
        }

        const std::vector<std::string> queryWords = LooseWords(clean);
        auto hasAlbumTracks = [&](const SearchTrack& a) {
            for (const SearchTrack& t : tracks)
                if ((a.albumId && t.albumId == a.albumId) || (SameLoose(t.album, a.title) && SameLoose(t.artist, a.artist)))
                    return true;
            return false;
        };
        for (const SearchTrack& a : albums) {
            if (!a.albumId || cancel.Stopped()) continue;
            const bool albumQuery = SameLoose(a.title, clean) ||
                (!SameLoose(a.artist, clean) && ContainsAllWords(queryWords, LooseWords(a.artist + " " + a.title)));
            if (!albumQuery || hasAlbumTracks(a)) continue;
            if (a.source == "deezer") {
                const Reply ar = doGet("https://api.deezer.com/album/" + std::to_string(a.albumId) + "/tracks?limit=15");
                if (cancel.Stopped()) {
                    reply.error = "cancelled";
                    return reply;
                }
                if (ar.status == 200) albumTracks = ParseDeezerAlbumTrackList(ar.body, a);
            } else if (a.source == "itunes") {
                const Reply ar =
                    doGet("https://itunes.apple.com/lookup?id=" + std::to_string(a.albumId) + "&entity=song&limit=15");
                if (cancel.Stopped()) {
                    reply.error = "cancelled";
                    return reply;
                }
                if (ar.status == 200) albumTracks = ParseItunesSearchTracks(ar.body);
            }
            break;
        }

        std::vector<SearchTrack> strongAlbums, otherAlbums;
        for (SearchTrack& a : albums) {
            if (AlbumStrongMatch(a, clean, queryWords) && strongAlbums.size() < 4) strongAlbums.push_back(std::move(a));
            else otherAlbums.push_back(std::move(a));
        }

        const bool leadExactTrack = !tracks.empty() && SameLoose(tracks[0].title, clean);
        size_t trackStart = 0;
        if (leadExactTrack) {
            found.push_back(std::move(tracks[0]));
            trackStart = 1;
        }
        const size_t maxLeadAlbums = leadExactTrack ? 3 : 4;
        for (size_t i = 0; i < strongAlbums.size() && i < maxLeadAlbums; ++i)
            found.push_back(std::move(strongAlbums[i]));
        for (SearchTrack& t : albumTracks) found.push_back(std::move(t));
        // Tracks matching every query word precede partial matches while preserving provider popularity order.
        std::vector<SearchTrack> partialTracks;
        for (size_t i = trackStart; i < tracks.size(); ++i) {
            if (TrackMatchesAllWords(tracks[i], queryWords)) found.push_back(std::move(tracks[i]));
            else partialTracks.push_back(std::move(tracks[i]));
        }
        for (SearchTrack& t : partialTracks) found.push_back(std::move(t));
        for (size_t i = maxLeadAlbums; i < strongAlbums.size(); ++i) found.push_back(std::move(strongAlbums[i]));
        for (SearchTrack& a : otherAlbums) found.push_back(std::move(a));

        // Natural-language safety net: if direct catalog search returned nothing for a multi-word
        // query (e.g. "songs to drive at night"), try Deezer playlists before YouTube.
        if (found.empty() && queryWords.size() >= 2 && !cancel.Stopped()) {
            if (!fetchCuratedPlaylists(clean, {}, 2)) {
                reply.error = "cancelled";
                return reply;
            }
            if (!found.empty()) {
                reply.intent = SearchIntent::Browse;
                reply.modeLabel = "Playlists matching " + clean;
            }
        }
    }

    // YouTube search is the fallback when neither catalog had matches or answered.
    std::string ytError;
    if (found.empty() && !cancel.Stopped()) {
        std::vector<yt::Candidate> candidates;
        const bool ytOk = ytSearch ? ytSearch(clean, cancel.Flag(), candidates, ytError)
                                   : yt::Search(clean, cancel.Flag(), candidates, ytError);
        if (cancel.Stopped()) {
            reply.error = "cancelled";
            return reply;
        }
        if (ytOk) {
            anyAnswered = true;
            found = FromYouTubeCandidates(candidates);
        }
    }

    if (!anyAnswered) {
        reply.error = ytError.empty() ? "Online search couldn't reach Deezer, iTunes or YouTube." : ytError;
        return reply;
    }

    DedupeSearchTracks(found, kMaxCachedTracks);
    StoreCache(cacheKey, reply.intent, reply.modeLabel, found);
    FilterUnownedTracks(found, owned);
    if (maxResults && found.size() > maxResults) found.resize(maxResults);
    reply.ok = true;
    reply.tracks = std::move(found);
    return reply;
}

bool ParseDeezerAlbum(std::string_view albumJson, std::string_view tracksJson, const SearchTrack& fallback,
                      WebFetchTrackList& out) {
    out = {};
    web::JsonValue root;
    if (!web::ParseJson(albumJson, root) || root.kind != web::JsonValue::Kind::Object) return false;
    out.title = TrimUtf8(root.String("title"));
    if (out.title.empty()) out.title = TrimUtf8(fallback.album);
    out.albumArtist = TrimUtf8(root["artist"].String("name"));
    if (out.albumArtist.empty()) out.albumArtist = TrimUtf8(fallback.artist);
    out.date = ValidReleaseDate(TrimUtf8(root.String("release_date")));
    std::string cover = DeezerCoverUrl(root);
    if (cover.empty() && fallback.artworkUrl.starts_with("https://")) cover = fallback.artworkUrl;

    web::JsonValue tracksRoot;
    const web::JsonValue* data = nullptr;
    if (!tracksJson.empty() && web::ParseJson(tracksJson, tracksRoot) &&
        tracksRoot["data"].kind == web::JsonValue::Kind::Array && !tracksRoot["data"].items.empty()) {
        data = &tracksRoot["data"];
    } else if (root["tracks"]["data"].kind == web::JsonValue::Kind::Array) {
        data = &root["tracks"]["data"];
    }
    if (!data) return false;
    static const AlbumSchema kDeezer{"deezer", "id", "title", "disk_number", "track_position", "duration",
                                     true, false, false};
    ParseAlbumTrackArray(*data, kDeezer, cover, out);
    return !out.tracks.empty();
}

bool ParseItunesAlbum(std::string_view json, const SearchTrack& fallback, WebFetchTrackList& out) {
    out = {};
    web::JsonValue root;
    if (!web::ParseJson(json, root) || root.kind != web::JsonValue::Kind::Object) return false;
    const web::JsonValue& results = root["results"];
    if (results.kind != web::JsonValue::Kind::Array || results.items.empty()) return false;

    std::string cover;
    for (const auto& item : results.items) {
        const std::string& wt = item.String("wrapperType");
        if (wt != "collection" && !out.title.empty()) continue;
        if (wt == "collection" || out.title.empty()) {
            std::string t = TrimUtf8(item.String("collectionName"));
            if (!t.empty()) out.title = std::move(t);
        }
        if (wt == "collection" || out.albumArtist.empty()) {
            std::string a = TrimUtf8(item.String("artistName"));
            if (!a.empty()) out.albumArtist = std::move(a);
        }
        if (out.date.empty()) out.date = ValidReleaseDate(TrimUtf8(item.String("releaseDate")));
        if (cover.empty()) cover = UpgradeItunesArt(item.String("artworkUrl100"));
        if (wt == "collection") break;
    }
    if (out.title.empty()) out.title = TrimUtf8(fallback.album);
    if (out.albumArtist.empty()) out.albumArtist = TrimUtf8(fallback.artist);
    if (cover.empty() && fallback.artworkUrl.starts_with("https://")) cover = fallback.artworkUrl;
    static const AlbumSchema kItunes{"itunes", "trackId", "trackName", "discNumber", "trackNumber", "trackTimeMillis",
                                     false, true, true};
    ParseAlbumTrackArray(results, kItunes, cover, out);
    return !out.tracks.empty();
}

bool FetchSearchAlbum(const SearchTrack& track, Cancel& cancel, WebFetchTrackList& out, std::string& error,
                      const SearchFetchFn& fetch) {
    out = {};
    error.clear();
    const std::string cleanAlbum = TrimUtf8(track.album);
    const std::string cleanArtist = TrimUtf8(track.artist);
    if (cleanAlbum.empty() && !track.albumId) {
        error = "That song has no album information.";
        return false;
    }

    if (track.albumId && (track.source == "deezer" || track.source == "itunes") &&
        FetchAlbumById(fetch, cancel, track.source == "deezer", track.albumId, track, out))
        return true;

    if (!cancel.Stopped() && !cleanAlbum.empty()) {
        const std::string enc = UrlEncode(cleanArtist.empty() ? cleanAlbum : (cleanArtist + " " + cleanAlbum));
        struct Provider {
            const char* url;
            const char* arrKey;
            const char* idKey;
            const char* titleKey;
            bool deezer;
        };
        static const Provider providers[] = {
            {"https://api.deezer.com/search/album?limit=5&q=", "data", "id", "title", true},
            {"https://itunes.apple.com/search?media=music&entity=album&limit=5&term=", "results", "collectionId",
             "collectionName", false},
        };
        for (const Provider& p : providers) {
            if (cancel.Stopped()) break;
            const Reply r = SearchGet(fetch, cancel, p.url + enc);
            if (cancel.Stopped() || r.status != 200) continue;
            web::JsonValue root;
            if (!web::ParseJson(r.body, root)) continue;
            const uint64_t id = FindMatchingAlbumId(root[p.arrKey], p.idKey, p.titleKey, p.deezer, cleanAlbum, cleanArtist);
            if (id && FetchAlbumById(fetch, cancel, p.deezer, id, track, out)) return true;
        }
    }

    if (cancel.Stopped()) {
        error = "cancelled";
        return false;
    }
    error = cleanAlbum.empty() ? "Couldn't find the full tracklist for that album."
                               : "Couldn't find the full tracklist for \"" + cleanAlbum + "\".";
    return false;
}

bool FetchArtistProfile(const std::string& artistName, uint64_t artistId, Cancel& cancel, ArtistProfile& out,
                        std::string& error, const SearchFetchFn& fetch) {
    out = {};
    error.clear();
    const std::string clean = TrimUtf8(artistName);
    if (!artistId && clean.empty()) {
        error = "No artist specified.";
        return false;
    }
    auto doGet = [&](const std::string& url) { return SearchGet(fetch, cancel, url); };
    bool anyAnswered = false;

    if (!artistId) {
        const Reply r = doGet("https://api.deezer.com/search/artist?limit=5&q=" + UrlEncode(clean));
        if (cancel.Stopped()) { error = "cancelled"; return false; }
        if (r.status == 200) {
            anyAnswered = true;
            std::vector<SearchArtist> found = ParseDeezerSearchArtists(r.body);
            for (const SearchArtist& a : found) {
                if (SameLoose(a.name, clean)) {
                    out.id = a.id;
                    out.name = a.name;
                    out.pictureUrl = a.pictureUrl;
                    break;
                }
            }
            if (!out.id && !found.empty()) {
                out.id = found[0].id;
                out.name = found[0].name;
                out.pictureUrl = found[0].pictureUrl;
            }
        }
    } else {
        out.id = artistId;
        out.name = clean;
        const Reply r = doGet("https://api.deezer.com/artist/" + std::to_string(artistId));
        if (cancel.Stopped()) { error = "cancelled"; return false; }
        if (r.status == 200) {
            anyAnswered = true;
            web::JsonValue root;
            if (web::ParseJson(r.body, root) && root.kind == web::JsonValue::Kind::Object) {
                if (std::string n = TrimUtf8(root.String("name")); !n.empty()) out.name = std::move(n);
                if (std::string pic = DeezerPictureUrl(root); !pic.empty()) out.pictureUrl = std::move(pic);
            }
        }
    }

    if (out.id && !cancel.Stopped()) {
        const std::string base = "https://api.deezer.com/artist/" + std::to_string(out.id);
        const Reply top = doGet(base + "/top?limit=15");
        if (cancel.Stopped()) { error = "cancelled"; return false; }
        if (top.status == 200) {
            anyAnswered = true;
            out.topTracks = ParseDeezerSearchTracks(top.body);
            DedupeSearchTracks(out.topTracks, 12);
        }
        const Reply alb = doGet(base + "/albums?limit=24");
        if (cancel.Stopped()) { error = "cancelled"; return false; }
        if (alb.status == 200) {
            anyAnswered = true;
            out.albums = ParseDeezerSearchAlbums(alb.body);
            for (SearchTrack& a : out.albums)
                if (a.artist.empty()) a.artist = out.name;
            DedupeSearchTracks(out.albums, 20);
        }
        const Reply rel = doGet(base + "/related?limit=10");
        if (cancel.Stopped()) { error = "cancelled"; return false; }
        if (rel.status == 200) {
            anyAnswered = true;
            out.related = ParseDeezerSearchArtists(rel.body);
        }
    }

    // Fallback to iTunes songs & albums when Deezer didn't find anything.
    if (out.topTracks.empty() && out.albums.empty() && !clean.empty() && !cancel.Stopped()) {
        const std::string enc = UrlEncode(clean);
        const Reply tr = doGet("https://itunes.apple.com/search?media=music&entity=song&limit=15&term=" + enc);
        if (cancel.Stopped()) { error = "cancelled"; return false; }
        if (tr.status == 200) {
            anyAnswered = true;
            out.topTracks = ParseItunesSearchTracks(tr.body);
            DedupeSearchTracks(out.topTracks, 12);
        }
        const Reply al = doGet("https://itunes.apple.com/search?media=music&entity=album&limit=12&term=" + enc);
        if (cancel.Stopped()) { error = "cancelled"; return false; }
        if (al.status == 200) {
            anyAnswered = true;
            out.albums = ParseItunesSearchAlbums(al.body);
            DedupeSearchTracks(out.albums, 12);
        }
        if (out.name.empty()) out.name = clean;
    }

    if (out.name.empty()) out.name = clean;
    if (!anyAnswered) {
        error = "Couldn't reach Deezer or iTunes for that artist.";
        return false;
    }
    return !out.topTracks.empty() || !out.albums.empty() || !out.related.empty();
}

bool FetchOnlinePlaylist(uint64_t playlistId, Cancel& cancel, PlaylistDetail& out, std::string& error,
                         const SearchFetchFn& fetch) {
    out = {};
    error.clear();
    if (!playlistId) {
        error = "Invalid playlist.";
        return false;
    }
    const Reply r = SearchGet(fetch, cancel, "https://api.deezer.com/playlist/" + std::to_string(playlistId));
    if (cancel.Stopped()) { error = "cancelled"; return false; }
    if (r.status != 200) {
        error = "Couldn't load playlist.";
        return false;
    }
    web::JsonValue root;
    if (!web::ParseJson(r.body, root) || root.kind != web::JsonValue::Kind::Object) {
        error = "Playlist reply was unreadable.";
        return false;
    }
    out.id = playlistId;
    out.title = TrimUtf8(root.String("title"));
    out.creator = TrimUtf8(root["creator"].String("name"));
    if (out.creator.empty()) out.creator = TrimUtf8(root["user"].String("name"));
    out.coverUrl = DeezerPictureUrl(root);
    const web::JsonValue& data = root["tracks"]["data"];
    if (data.kind == web::JsonValue::Kind::Array)
        for (const auto& item : data.items) ParseDeezerTrackObj(item, out.tracks);
    DedupeSearchTracks(out.tracks, 50);
    if (out.tracks.empty()) {
        error = "Playlist had no playable tracks.";
        return false;
    }
    return true;
}

bool FetchHomeFeed(const HomeTaste& taste, const import::OwnedIndex& owned, Cancel& cancel,
                   HomeFeed& out, const SearchFetchFn& fetch) {
    out = {};
    auto doGet = [&](const std::string& url) { return SearchGet(fetch, cancel, url); };

    // Build up to 4 deduplicated seed artists: interleave recent listening with top all-time artists
    // so the Home feed feels responsive to what the user is playing right now as well as favorites.
    std::vector<std::string> seeds;
    auto pushSeed = [&](const std::string& raw) {
        const std::string clean = TrimUtf8(raw);
        if (clean.size() < 2) return;
        const std::string low = LowerAscii(clean);
        if (low == "various artists" || low == "unknown artist" || low == "various") return;
        for (const std::string& ex : seeds)
            if (SameLoose(ex, clean)) return;
        seeds.push_back(clean);
    };
    const size_t maxSeeds = 4;
    size_t ri = 0, ti = 0;
    while (seeds.size() < maxSeeds && (ri < taste.recentArtists.size() || ti < taste.topArtists.size())) {
        if (ti < taste.topArtists.size() && seeds.size() < maxSeeds) pushSeed(taste.topArtists[ti++]);
        if (ri < taste.recentArtists.size() && seeds.size() < maxSeeds) pushSeed(taste.recentArtists[ri++]);
    }

    struct SeedResult {
        bool answered = false;
        SearchArtist artist;
        std::vector<SearchTrack> albums;
        std::vector<SearchArtist> related;
        std::vector<SearchTrack> radioTracks;
        std::vector<SearchTrack> topTracks;
    };

    struct ChartResult {
        bool answered = false;
        std::vector<SearchTrack> tracks;
        std::vector<SearchTrack> albums;
        std::vector<SearchPlaylist> playlists;
    };

    ChartResult chartRes;
    SeedResult seedRes[4];

    auto runChart = [&]() {
        const Reply r = doGet("https://api.deezer.com/chart/0?limit=16");
        if (cancel.Stopped() || r.status != 200) return;
        chartRes.answered = true;
        web::JsonValue root;
        if (!web::ParseJson(r.body, root) || root.kind != web::JsonValue::Kind::Object) return;
        if (root["tracks"]["data"].kind == web::JsonValue::Kind::Array)
            for (const auto& item : root["tracks"]["data"].items) ParseDeezerTrackObj(item, chartRes.tracks);
        if (root["albums"]["data"].kind == web::JsonValue::Kind::Array) {
            for (const auto& item : root["albums"]["data"].items) {
                const uint64_t aid = ParseAlbumId(TrimUtf8(item.String("id")));
                PushParsedAlbum(chartRes.albums, "deezer", aid, item.String("title"),
                                item["artist"].String("name"), DeezerCoverUrl(item),
                                ParseUInt(item.String("nb_tracks")),
                                ParseYear4(TrimUtf8(item.String("release_date"))));
            }
        }
        if (root["playlists"]["data"].kind == web::JsonValue::Kind::Array) {
            for (const auto& item : root["playlists"]["data"].items) {
                const uint64_t pid = ParseAlbumId(TrimUtf8(item.String("id")));
                std::string title = TrimUtf8(item.String("title"));
                if (!pid || title.empty()) continue;
                chartRes.playlists.push_back({pid, std::move(title), TrimUtf8(item["user"].String("name")),
                                              DeezerPictureUrl(item), ParseUInt(item.String("nb_tracks"))});
            }
        }
    };

    auto runSeed = [&](size_t idx) {
        SeedResult& res = seedRes[idx];
        const std::string& seed = seeds[idx];
        const Reply ar = doGet("https://api.deezer.com/search/artist?limit=4&q=" + UrlEncode(seed));
        if (cancel.Stopped() || ar.status != 200) return;
        res.answered = true;
        std::vector<SearchArtist> matches = ParseDeezerSearchArtists(ar.body);
        for (const SearchArtist& m : matches)
            if (SameLoose(m.name, seed)) { res.artist = m; break; }
        if (!res.artist.id && !matches.empty()) res.artist = matches[0];
        if (!res.artist.id) return;

        const std::string base = "https://api.deezer.com/artist/" + std::to_string(res.artist.id);
        const Reply al = doGet(base + "/albums?limit=12");
        if (!cancel.Stopped() && al.status == 200) {
            res.albums = ParseDeezerSearchAlbums(al.body);
            for (SearchTrack& a : res.albums)
                if (a.artist.empty()) a.artist = res.artist.name;
        }
        const Reply rel = doGet(base + "/related?limit=10");
        if (!cancel.Stopped() && rel.status == 200) {
            res.related = ParseDeezerSearchArtists(rel.body);
        }
        const Reply rad = doGet(base + "/radio?limit=25");
        if (!cancel.Stopped() && rad.status == 200) {
            res.radioTracks = ParseDeezerSearchTracks(rad.body);
        }
        // Fallback when /radio is unavailable (e.g. sparse catalog or mock responses): pull top tracks
        // from the first 2 related artists.
        if (res.radioTracks.empty() && !res.related.empty() && !cancel.Stopped()) {
            for (size_t k = 0; k < res.related.size() && k < 2 && !cancel.Stopped(); ++k) {
                const Reply rt = doGet("https://api.deezer.com/artist/" + std::to_string(res.related[k].id) + "/top?limit=6");
                if (!cancel.Stopped() && rt.status == 200) {
                    for (SearchTrack& t : ParseDeezerSearchTracks(rt.body))
                        res.radioTracks.push_back(std::move(t));
                }
            }
        }
        if (idx < 2 && !cancel.Stopped()) {
            const Reply top = doGet(base + "/top?limit=8");
            if (!cancel.Stopped() && top.status == 200) res.topTracks = ParseDeezerSearchTracks(top.body);
        }
    };

    // Run live network fetches in parallel using a single uniform worker entry (avoids extra std::thread
    // / vector<thread> template instantiations); keep deterministic sequential execution for mock fetchers.
    if (!fetch && !seeds.empty()) {
        std::thread workers[5];
        auto runSlot = [&](int slot) {
            if (slot < 0) runChart();
            else runSeed((size_t)slot);
        };
        workers[0] = std::thread(runSlot, -1);
        for (size_t s = 0; s < seeds.size(); ++s) workers[1 + s] = std::thread(runSlot, (int)s);
        for (size_t i = 0; i <= seeds.size(); ++i) if (workers[i].joinable()) workers[i].join();
    } else {
        runChart();
        for (size_t s = 0; s < seeds.size() && !cancel.Stopped(); ++s) runSeed(s);
    }
    if (cancel.Stopped()) { out.error = "cancelled"; return false; }

    bool anyAnswered = chartRes.answered;
    for (size_t s = 0; s < seeds.size(); ++s) anyAnswered = anyAnswered || seedRes[s].answered;

    // Filter seasonal/junk items out of charts so trending shelves stay clean.
    if (!chartRes.tracks.empty()) {
        std::vector<int> scores;
        scores.reserve(chartRes.tracks.size());
        for (size_t i = 0; i < chartRes.tracks.size(); ++i) {
            scores.push_back(120 + std::max(0, 20 - (int)i) + TrackQualityDelta(chartRes.tracks[i], "", true));
        }
        StableSortByScore(chartRes.tracks, scores);
        out.chartTracks = std::move(chartRes.tracks);
    }
    for (SearchTrack& a : chartRes.albums) {
        if (!HasJunkTerm(a.title, "")) out.chartAlbums.push_back(std::move(a));
    }
    out.chartPlaylists = std::move(chartRes.playlists);

    // Count cross-seed affinity for related artists: artists suggested by 2+ of your favorites are
    // the strongest taste matches.
    auto isSeedArtist = [&](std::string_view name) {
        for (const std::string& s : seeds) if (SameLoose(s, name)) return true;
        for (size_t s = 0; s < seeds.size(); ++s) if (!seedRes[s].artist.name.empty() && SameLoose(seedRes[s].artist.name, name)) return true;
        return false;
    };

    std::vector<std::string> relNames;
    std::vector<int> relCounts;
    for (size_t s = 0; s < seeds.size(); ++s) {
        for (const SearchArtist& ra : seedRes[s].related) {
            if (isSeedArtist(ra.name)) continue;
            bool found = false;
            for (size_t i = 0; i < relNames.size(); ++i) {
                if (SameLoose(relNames[i], ra.name)) { ++relCounts[i]; found = true; break; }
            }
            if (!found) { relNames.push_back(ra.name); relCounts.push_back(1); }
        }
    }
    auto artistAffinity = [&](std::string_view name) {
        for (size_t i = 0; i < relNames.size(); ++i)
            if (SameLoose(relNames[i], name)) return relCounts[i];
        return 0;
    };

    // 1. "Because you listen to [Artist]" shelves (deduped against seeds, multi-seed overlaps first)
    for (size_t s = 0; s < seeds.size() && out.becauseShelves.size() < 2; ++s) {
        const SeedResult& sr = seedRes[s];
        if (!sr.artist.id || sr.related.empty()) continue;
        std::vector<SearchArtist> filtered;
        std::vector<int> scores;
        for (size_t i = 0; i < sr.related.size(); ++i) {
            const SearchArtist& ra = sr.related[i];
            if (isSeedArtist(ra.name)) continue;
            filtered.push_back(ra);
            scores.push_back(artistAffinity(ra.name) * 60 + std::max(0, 20 - (int)i));
        }
        if (filtered.empty()) continue;
        StableSortByScore(filtered, scores);
        HomeShelf shelf;
        shelf.title = "Because you listen to " + sr.artist.name;
        shelf.seedArtist = sr.artist.name;
        shelf.artists = std::move(filtered);
        out.becauseShelves.push_back(std::move(shelf));
    }

    // 2. "New releases for you" — verify artist match, drop tribute/karaoke/fan-cover albums,
    //    and score strongly by recency so genuinely new releases lead.
    std::vector<SearchTrack> relAlbums;
    std::vector<int> relAlbumScores;
    for (size_t s = 0; s < seeds.size(); ++s) {
        const SeedResult& sr = seedRes[s];
        if (!sr.artist.id) continue;
        const std::vector<std::string> seedWords = LooseWords(sr.artist.name);
        int takenForSeed = 0;
        std::vector<SearchTrack> cand = sr.albums;
        for (size_t i = 1; i < cand.size(); ++i)
            for (size_t j = i; j > 0 && cand[j - 1].year < cand[j].year; --j)
                std::swap(cand[j - 1], cand[j]);
        for (SearchTrack& a : cand) {
            if (takenForSeed >= 3) break;
            if (HasJunkTerm(a.title, "") || HasSeasonalTerm(a.title, "")) continue;
            if (!a.artist.empty() && !SameLoose(a.artist, sr.artist.name) &&
                !ContainsAllWords(seedWords, LooseWords(a.artist)))
                continue;
            int sc = (int)a.year * 25 + (a.year >= 2024 ? 120 : a.year >= 2020 ? 50 : 0) + (s < 2 ? 25 : 0);
            if (a.trackCount >= 5) sc += 18;  // prefer full albums/EPs over 1-track promos
            relAlbums.push_back(std::move(a));
            relAlbumScores.push_back(sc);
            ++takenForSeed;
        }
    }
    StableSortByScore(relAlbums, relAlbumScores);
    out.newReleases = std::move(relAlbums);

    // 3. Discover Weekly (unowned hidden gems & similar artists with overlap + quality + diversity)
    //    and Daily Mix (blending favorite artists with top discovered tracks).
    std::vector<std::string> dwKeys;
    std::vector<SearchTrack> dwPool;
    std::vector<int> dwScores;
    std::vector<SearchTrack> mixPool;
    std::vector<int> mixScores;

    auto pushCandidate = [&](std::vector<std::string>& keys, std::vector<SearchTrack>& pool,
                             std::vector<int>& scores, const SearchTrack& t, int sc) {
        if (t.title.empty() || t.artist.empty()) return;
        std::string a = LooseTitle(t.artist), ti = LooseTitle(t.title);
        if (a.empty()) a = LowerAscii(t.artist);
        if (ti.empty()) ti = LowerAscii(t.title);
        std::string k = a + "\x1f" + ti;
        for (size_t i = 0; i < keys.size(); ++i) {
            if (keys[i] == k) {
                scores[i] += 95;  // multi-seed overlap bonus!
                if (MetadataScore(t) > MetadataScore(pool[i]) || t.rank > pool[i].rank) pool[i] = t;
                return;
            }
        }
        keys.push_back(std::move(k));
        pool.push_back(t);
        scores.push_back(sc);
    };

    std::vector<std::string> mixKeys;
    for (size_t s = 0; s < seeds.size(); ++s) {
        const SeedResult& sr = seedRes[s];
        for (size_t i = 0; i < sr.radioTracks.size(); ++i) {
            const SearchTrack& t = sr.radioTracks[i];
            const int qual = TrackQualityDelta(t, "", true);
            if (qual <= -90) continue;  // hard-drop karaoke/tribute/unrequested seasonal junk
            const int rankBonus = (int)std::min<uint32_t>(55, t.rank / 18000);
            const int affBonus = artistAffinity(t.artist) * 45;
            const bool ownSeed = isSeedArtist(t.artist);
            const int dwSc = 100 + std::max(0, 20 - (int)i) + rankBonus + affBonus + qual + (ownSeed ? -75 : 25);
            pushCandidate(dwKeys, dwPool, dwScores, t, dwSc);
            const int mixSc = 110 + std::max(0, 18 - (int)i) + rankBonus + affBonus + qual + (ownSeed ? 20 : 10);
            pushCandidate(mixKeys, mixPool, mixScores, t, mixSc);
        }
        for (size_t i = 0; i < sr.topTracks.size(); ++i) {
            const SearchTrack& t = sr.topTracks[i];
            const int qual = TrackQualityDelta(t, "", true);
            if (qual <= -90) continue;
            const int mixSc = 135 + std::max(0, 15 - (int)i) + (int)std::min<uint32_t>(50, t.rank / 18000) + qual;
            pushCandidate(mixKeys, mixPool, mixScores, t, mixSc);
        }
    }

    StableSortByScore(dwPool, dwScores);
    FilterUnownedTracks(dwPool, owned);
    DedupeDiscoveryTitles(dwPool);
    DiversifyDiscovery(dwPool, 16, 2, 28);
    out.discoverWeekly = std::move(dwPool);

    StableSortByScore(mixPool, mixScores);
    DedupeDiscoveryTitles(mixPool);
    DiversifyDiscovery(mixPool, 14, 2, 24);
    out.dailyMix = std::move(mixPool);

    // Build Daily Mix subtitle ("Artist A, Artist B, Artist C and more")
    if (!out.dailyMix.empty()) {
        std::vector<std::string> names;
        for (const SearchTrack& t : out.dailyMix) {
            if (t.artist.empty()) continue;
            bool dup = false;
            for (const std::string& n : names) if (SameLoose(n, t.artist)) { dup = true; break; }
            if (!dup) names.push_back(t.artist);
            if (names.size() >= 3) break;
        }
        for (size_t i = 0; i < names.size(); ++i) {
            if (i) out.dailyMixSubtitle += ", ";
            out.dailyMixSubtitle += names[i];
        }
        if (names.size() >= 2) out.dailyMixSubtitle += " and more";
    }

    DedupeSearchTracks(out.newReleases, 12);
    DedupeSearchTracks(out.chartTracks, 12);
    DedupeSearchTracks(out.chartAlbums, 12);

    out.ok = anyAnswered;
    if (!anyAnswered) out.error = "Couldn't reach Deezer for Home recommendations.";
    return out.ok;
}

bool FetchHomeFeed(const std::vector<std::string>& seedArtists, const import::OwnedIndex& owned, Cancel& cancel,
                   HomeFeed& out, const SearchFetchFn& fetch) {
    HomeTaste taste;
    taste.topArtists = seedArtists;
    return FetchHomeFeed(taste, owned, cancel, out, fetch);
}

}  // namespace online
