// Unified online song search (Step 3 of docs/effortless-library.md): queries Deezer's and
// iTunes' keyless track-search APIs (with YouTube search as a fallback) on a worker thread,
// deduplicates against the local library so songs you already own are omitted, and keeps a small
// bounded in-memory LRU cache so re-typing a query doesn't re-hit the network.
#pragma once
#include "metadata_fetch.h"
#include "playlist_import.h"
#include "webfetch.h"
#include "ytaudio.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace online {

enum class SearchIntent : uint8_t { Direct, Browse, ArtistTop, Chart, Similar };

struct AnalyzedQuery {
    SearchIntent intent = SearchIntent::Direct;
    std::string topic;          // cleaned topic keywords (e.g. "80s rock", "rap", "queen")
    std::string playlistQuery;  // concise query for curated playlist search (e.g. "80s rock", "rap hits")
    std::string modeLabel;      // short plain label shown in the UI (empty for Direct)
    uint16_t decade = 0;        // 1950..2020 when a decade was requested, else 0
    std::vector<std::string> topicWords;
};

struct SearchPlaylist {
    uint64_t id = 0;
    std::string title;
    std::string creator;
    std::string coverUrl;
    unsigned trackCount = 0;
};

struct SearchArtist {
    uint64_t id = 0;
    std::string name;
    std::string pictureUrl;
};

struct SearchTrack {
    std::string source;      // "deezer", "itunes", or "youtube"
    std::string id;          // provider track id, "album:<id>", or YouTube video id
    std::string title;
    std::string artist;
    std::string album;
    std::string artworkUrl;  // https:// artwork URL when provided
    unsigned durationSec = 0;
    uint64_t albumId = 0;    // provider album id ("deezer" album id or "itunes" collectionId)
    unsigned trackCount = 0; // track count when isAlbum is true
    bool isAlbum = false;    // true for album results (opens full album tracklist)
    uint32_t rank = 0;       // provider popularity rank when available (e.g. Deezer rank)
    uint16_t year = 0;       // release year when available (e.g. iTunes releaseDate)
    unsigned trackNo = 0, trackTotal = 0, discNo = 0, discTotal = 0;  // album/playlist numbering

    // Converts into a WebTrack that RunWebFetch / MatchSpotifyTrack can resolve and tag.
    WebTrack ToWebTrack() const;
    // Compact ~200-250 px thumbnail URL for lightweight browsing grids, falling back to artworkUrl.
    std::string ThumbnailUrl() const;
};

struct SearchReply {
    bool ok = false;
    bool fromCache = false;
    SearchIntent intent = SearchIntent::Direct;
    std::string modeLabel;
    std::vector<SearchTrack> tracks;
    std::string error;
};

// True when `query` is a real search string (at least two non-space characters, and not one of
// Library > Find missing information's "missing:*" terms).
bool SearchableQuery(std::wstring_view query);
std::string NormalizeSearchQuery(std::wstring_view query);
AnalyzedQuery AnalyzeSearchQuery(std::string_view query);

// Pure parsers over provider replies (offline-tested).
std::vector<SearchTrack> ParseDeezerSearchTracks(std::string_view json);
std::vector<SearchTrack> ParseDeezerSearchAlbums(std::string_view json);
std::vector<SearchPlaylist> ParseDeezerSearchPlaylists(std::string_view json);
std::vector<SearchArtist> ParseDeezerSearchArtists(std::string_view json);
std::vector<SearchTrack> ParseItunesSearchTracks(std::string_view json);
std::vector<SearchTrack> ParseItunesSearchAlbums(std::string_view json);
std::vector<SearchTrack> FromYouTubeCandidates(const std::vector<yt::Candidate>& candidates);
bool ParseDeezerAlbum(std::string_view albumJson, std::string_view tracksJson, const SearchTrack& fallback,
                      WebFetchTrackList& out);
bool ParseItunesAlbum(std::string_view json, const SearchTrack& fallback, WebFetchTrackList& out);

// Drops duplicate (artist, title) entries using LooseTitle, keeping the richest metadata, and
// caps at `maxResults` when nonzero.
void DedupeSearchTracks(std::vector<SearchTrack>& tracks, size_t maxResults = 0);

// Drops songs already present in the library snapshot (`owned`).
void FilterUnownedTracks(std::vector<SearchTrack>& tracks, const import::OwnedIndex& owned);

// Clears the in-memory search result cache (on shutdown or TrimMemory).
void ClearSearchCache();

using SearchFetchFn = std::function<Reply(const std::string& url)>;
using SearchYtFn = std::function<bool(const std::string& query, const std::atomic<bool>& cancel,
                                      std::vector<yt::Candidate>& out, std::string& error)>;

// Blocking search for a worker thread: checks the in-memory LRU cache, else queries Deezer,
// falling back to iTunes and then YouTube when empty or unreachable. Filters out tracks already
// in `owned` and caps at `maxResults`.
SearchReply SearchTracks(const std::string& query, const import::OwnedIndex& owned, Cancel& cancel,
                         size_t maxResults = 15, const SearchFetchFn& fetch = {},
                         const SearchYtFn& ytSearch = {});

// Blocking album lookup for a worker thread: fetches the full tracklist for a search result's
// album (Deezer album id / iTunes collectionId first, falling back to album search by artist and
// album name) as a WebFetchTrackList (`playlist = false`) ready for ShowWebFetchLists / WebFetchLists.
bool FetchSearchAlbum(const SearchTrack& track, Cancel& cancel, WebFetchTrackList& out, std::string& error,
                      const SearchFetchFn& fetch = {});

// In-place artist page payload (Deezer artist metadata, top tracks, discography, and related artists,
// falling back to iTunes songs/albums when Deezer is unreachable).
struct ArtistProfile {
    uint64_t id = 0;
    std::string name;
    std::string pictureUrl;
    std::vector<SearchTrack> topTracks;
    std::vector<SearchTrack> albums;
    std::vector<SearchArtist> related;
};

// In-place curated online playlist payload (Deezer /playlist/{id}).
struct PlaylistDetail {
    uint64_t id = 0;
    std::string title;
    std::string creator;
    std::string coverUrl;
    std::vector<SearchTrack> tracks;
};

// Dynamic Home page shelves fetched on a worker thread for the Spotify-style browse canvas.
struct HomeShelf {
    std::string title;       // e.g. "Because you listen to Daft Punk"
    std::string seedArtist;  // non-empty for "Because you listen to ..." shelves
    std::vector<SearchTrack> items;
    std::vector<SearchArtist> artists;
};

struct HomeTaste {
    std::vector<std::string> topArtists;     // weighted favorite / most-played artists
    std::vector<std::string> recentArtists;  // recently played / currently playing artists
    std::vector<std::string> topGenres;      // top library genres
};

struct HomeFeed {
    bool ok = false;
    std::vector<SearchTrack> discoverWeekly;  // unowned tracks from related artists & radio, anti-junk scored
    std::vector<SearchTrack> dailyMix;        // familiar artists + close discoveries blended
    std::string dailyMixSubtitle;             // e.g. "Daft Punk, Justice, Kavinsky and more"
    std::vector<SearchTrack> newReleases;     // newest verified albums by favorite & high-affinity artists
    std::vector<HomeShelf> becauseShelves;    // dynamic "Because you listen to [Artist]" rows
    std::vector<SearchTrack> chartTracks;     // trending chart tracks
    std::vector<SearchTrack> chartAlbums;     // trending chart albums
    std::vector<SearchPlaylist> chartPlaylists;
    std::string error;
};

bool FetchArtistProfile(const std::string& artistName, uint64_t artistId, Cancel& cancel, ArtistProfile& out,
                        std::string& error, const SearchFetchFn& fetch = {});
bool FetchOnlinePlaylist(uint64_t playlistId, Cancel& cancel, PlaylistDetail& out, std::string& error,
                         const SearchFetchFn& fetch = {});
bool FetchHomeFeed(const HomeTaste& taste, const import::OwnedIndex& owned, Cancel& cancel,
                   HomeFeed& out, const SearchFetchFn& fetch = {});
bool FetchHomeFeed(const std::vector<std::string>& seedArtists, const import::OwnedIndex& owned, Cancel& cancel,
                   HomeFeed& out, const SearchFetchFn& fetch = {});

}  // namespace online
