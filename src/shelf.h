// Portable 3D Bookshelf, Crate, Disc Tray, and library-management model shared by Windows and Linux.
// Custom shelves map to the standard Track::grouping tag (so shelves stay portable across players
// and filterable via `shelf:<name>` / `grouping:<name>` in the default Library view) while a small
// atomic shelves.ini file in the data folder keeps custom shelf order and empty shelves ready.
#pragma once
#include "album_maker.h"
#include "library.h"
#include "tagwriter.h"
#include "theme_palette.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace shelf {

enum class GroupBy : uint8_t { Custom = 0, Artist, Genre, Decade, Format, Count };
enum class VisualStyle : uint8_t { Cases3D = 0, Spines3D = 1, Showcase3D = 2 };
enum class CrateBucket : uint8_t { Loose = 0, NoYearGenre, Mixes, Unnumbered, Inbox, All, Count };

inline constexpr const wchar_t* kGroupByLabels[] = {L"Shelves", L"Artist", L"Genre", L"Decade", L"Format"};
inline constexpr const wchar_t* kCrateLabels[] = {L"Loose", L"No Year", L"Mixes", L"Unnum", L"Inbox", L"All"};

struct ShelfStore {
    std::vector<std::wstring> customShelves;  // user-created shelf names, in display order
    GroupBy groupBy = GroupBy::Custom;
    VisualStyle style = VisualStyle::Cases3D;
    bool showCrate = true;
    bool showTray = false;
    bool playerCoverDisc = true;  // render the main player cover slot as a spinning printed picture-disc
    int trayCapacityMin = 80;  // 0 = uncapped digital, 74 = 74m CD, 80 = 80m CD
};

struct ShelfDisc {
    std::wstring key;         // stable grouping key (folded album + artist/folder)
    std::wstring title;       // album title (or "(Loose tracks)" / folder name)
    std::wstring artist;      // album artist or artist
    std::wstring year;        // 4-digit year if present
    std::wstring genre;       // genre if present
    std::wstring shelfName;   // Track::grouping (custom shelf), empty if unshelved
    std::vector<TrackId> tracks;
    TrackId coverTrack = kInvalidTrack;
    uint32_t discCount = 1;
    uint32_t editionCount = 1;
    double totalSeconds = 0.0;
    uint32_t accentColor = 0;  // fallback/dominant spine color (0xRRGGBB)
    bool missingArtist = false;
    bool missingYear = false;
    bool missingGenre = false;
    bool unnumbered = false;
    bool hasMix = false;
    bool lossless = false;
    bool isCord = false;
    int healthScore = 100;     // 0..100 metadata completeness
    std::wstring healthNote;   // short human-readable summary of issues or format
};

struct ShelfRow {
    std::wstring name;       // displayed shelf header (e.g. "Game OSTs", "2020s", "Unshelved")
    std::wstring targetTag;  // value written when a disc is dropped here ("" clears grouping)
    bool isUnshelved = false;
    bool isCustom = false;
    std::vector<ShelfDisc> discs;
};

struct BookcaseStats {
    size_t totalDiscs = 0;
    size_t totalTracks = 0;
    size_t shelvedDiscs = 0;
    size_t looseTracks = 0;
    size_t mixTracks = 0;
    size_t missingMetaTracks = 0;
    size_t unnumberedTracks = 0;
    size_t inboxTracks = 0;
};

struct Bookcase {
    std::vector<ShelfRow> rows;
    BookcaseStats stats;
};

struct DiscTray {
    AlbumDraft draft;
    std::wstring shelfName;    // written to Track::grouping on Put on Shelf (empty leaves alone)
    int capacityMin = 80;      // 0 = digital, 74 or 80 = CD capacity meter
    double totalSeconds = 0.0;
    float fillRatio = 0.0f;    // 0..1+ relative to capacityMin (or 1.0 when non-empty in digital mode)
    bool dirty = false;
};

// Persistence (shelves.ini in dataDir; atomic sibling temp + replace).
ShelfStore LoadStore(const std::wstring& dataDir);
bool SaveStore(const std::wstring& dataDir, const ShelfStore& store);

// Collects all known custom shelf names (persisted store order first, then any Track::grouping
// values discovered in the library).
std::vector<std::wstring> AllCustomShelves(const Library& lib, const ShelfStore& store);

// Adds or removes a custom shelf name from `store` (case-insensitive dedupe). Returns true if changed.
bool AddCustomShelf(ShelfStore& store, std::wstring_view name);
bool RemoveCustomShelf(ShelfStore& store, std::wstring_view name);
bool RenameCustomShelf(ShelfStore& store, std::wstring_view oldName, std::wstring_view newName);

// Builds the 3D bookcase rows and health stats from `lib`, filtered by `query` (optional).
Bookcase BuildBookcase(const Library& lib, const ShelfStore& store, std::wstring_view query = {},
                       const std::vector<TrackId>& inboxIds = {});

// Builds the Crate track list for a given bucket + optional filter query.
std::vector<TrackId> BuildCrate(const Library& lib, CrateBucket bucket, std::wstring_view query = {},
                                const std::vector<TrackId>& inboxIds = {});

// Counts per CrateBucket for live badge numbers.
struct CrateCounts {
    size_t counts[(size_t)CrateBucket::Count]{};
};
CrateCounts CountCrateBuckets(const Library& lib, const std::vector<TrackId>& inboxIds = {});

// Disc Tray helpers.
void SyncDiscTrayMetrics(const Library& lib, DiscTray& tray);
size_t AddTracksToTray(const Library& lib, DiscTray& tray, const std::vector<TrackId>& ids);
void LoadDiscIntoTray(const Library& lib, DiscTray& tray, const ShelfDisc& disc);
void ClearDiscTray(DiscTray& tray);

// Builds atomic TagEdits to commit the Disc Tray ("Put on Shelf"): standard AlbumEdits plus
// optional grouping (shelfName) so the new disc immediately lands on its target shelf.
std::vector<std::pair<TrackId, TagEdit>> BuildDiscTrayEdits(const Library& lib, const DiscTray& tray);

// --- Library Superpowers (pure C++, atomic TagEdit builders) ---

// Strips common download/video junk from a single title ("(Official Audio)", "[HD]", "(3)", etc.).
std::wstring CleanTitleJunk(std::wstring_view raw);

// Builds atomic TagEdits cleaning titles for all tracks whose title or stem improves.
std::vector<std::pair<TrackId, TagEdit>> PlanCleanTitles(const Library& lib, const std::vector<TrackId>& ids);

// Smart one-click split: tries "%artist% - %title%", "%track%. %artist% - %title%", "%track% - %title%"
// on title or filename stem without clobbering existing tags unless empty.
std::vector<std::pair<TrackId, TagEdit>> PlanSmartSplit(const Library& lib, const std::vector<TrackId>& ids);

// Finds all tracks in `crateIds` that share `seedId`'s folder or a meaningful common title prefix
// (e.g. all "Deltarune" or "BOSSA NOVA" tracks) so one click gathers a loose set into the Disc Tray.
std::vector<TrackId> FindSimilarCrateTracks(const Library& lib, TrackId seedId, const std::vector<TrackId>& crateIds);

// Builds atomic TagEdits assigning `ids` to a custom shelf (Track::grouping; empty clears it).
std::vector<std::pair<TrackId, TagEdit>> BuildAssignShelfEdits(const Library& lib, const std::vector<TrackId>& ids,
                                                               std::wstring_view shelfName);

// Builds atomic TagEdits when dragging a disc onto a shelf row under the current GroupBy mode.
// Custom -> grouping, Artist -> albumArtist (+ artist if empty), Genre -> genre, Decade -> year.
std::vector<std::pair<TrackId, TagEdit>> BuildDropOnShelfEdits(const Library& lib, const std::vector<TrackId>& ids,
                                                               GroupBy groupBy, std::wstring_view targetTag);

// Builds atomic TagEdits merging `incomingIds` (from Crate or another case) into `targetDisc`:
// inherits album, albumArtist, year, genre, grouping, and appends sequential track numbers.
std::vector<std::pair<TrackId, TagEdit>> BuildMergeIntoDiscEdits(const Library& lib,
                                                                 const std::vector<TrackId>& incomingIds,
                                                                 const ShelfDisc& targetDisc);

// Deterministic palette-safe spine accent color (0xRRGGBB) for an album name when no cover is loaded yet.
uint32_t FallbackSpineColor(std::wstring_view name, bool dark);

}  // namespace shelf
