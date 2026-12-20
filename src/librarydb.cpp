// Loads and saves library.cdb, the one file holding the whole library, its stats and playlists.
#include "sort.h"
// library.cdb: the library, its stats and all playlists in one compact binary file.
//
//   "CDLB" u32 version
//   varint count, then count strings (varint length + UTF-8); string 0 is the empty string
//   varint count, then count tracks (fields below, strings as string indices)
//   varint count, then count playlists (kind, name, rules, varint n + n track indices)
//   version 2 only: sections, each varint tag, varint byte length, payload; tag 0 ends the list
//     1 = the play log (playlog.cpp), 2 = cordinal points (points.cpp), 8 = album groups and
//     editions (album_editions.h), 9 = explicit group-cover choices, 10 = taste mood sketches,
//     11 = taste part bins (taste.cpp), 13 = the user's favorites and 12 = a CRC-32 (4 bytes,
//     little-endian) of every byte before its tag, written last. Unknown tags without
//     kSectionHasTrackRefs are preserved verbatim on save; unknown tags with kSectionHasTrackRefs
//     are dropped because this build cannot remap their saved track positions.
//
// Integers are LEB128 varints (signed ones zigzag-encoded) so typical libraries stay small.
// Saving writes a temp file and swaps it in with ReplaceFile, keeping the previous file as
// library.cdb.bak. A file that fails to parse, or whose checksum no longer matches (a disk that
// flipped a bit years after the save), is set aside instead of being overwritten. Dated copies in
// library-history beside it (KeepLibrarySnapshot) outlast a bad save that .bak alone would not.
#include "album_editions.h"
#include "library.h"
#include "library_archive.h"
#include "playlog.h"
#include "points.h"
#include "sections.h"
#include "taste.h"
#include "inflate.h"
#include "streamfile.h"
#include <climits>

#include <algorithm>
#include <array>
#include <atomic>
#include <limits>

namespace {

constexpr uint32_t kVersion = 2;
constexpr uint64_t kMaxSectionBytes = 1ull << 30;

// The payloads of the sections a file carries, copied out of the file.
struct Sections {
    std::string playLog, points, audioHash, views, loudness, albums, firstPlayed, albumEditions, albumArt, taste, tasteParts,
        favorites, work, credits, lyrics, followUps;
    bool hasChecksum = false;
    uint32_t checksum = 0;
    uint64_t checkedBytes = 0;  // the bytes the checksum covers: everything before its tag
    bool hasPlayLog = false, hasPoints = false, hasAudioHash = false, hasViews = false, hasLoudness = false,
         hasAlbums = false, hasFirstPlayed = false, hasAlbumEditions = false, hasAlbumArt = false, hasTaste = false,
         hasTasteParts = false, hasFavorites = false, hasWork = false, hasCredits = false, hasLyrics = false,
         hasFollowUps = false;
    std::vector<std::string> unknown;
};

std::vector<std::string> g_unknownSections;

// Optional version-2 section: old readers skip it, so the database format stays compatible.
std::string EncodeViews(const std::vector<Playlist>& playlists, const std::vector<uint32_t>& newId) {
    std::string out;
    ByteWriter w(out);
    w.U(playlists.size());
    for (const auto& pl : playlists) {
        auto value = [&](TrackId id) {
            return pl.Editable() || id == UINT32_MAX ? id : id < newId.size() ? newId[id] : UINT32_MAX;
        };
        w.Bytes(ToUtf8(pl.position.search.substr(0, 4096)));
        w.I(pl.sortColumn);
        w.U(pl.sortAscending);
        w.U(value(pl.position.focus));
        w.U(value(pl.position.top));
        w.U(value(pl.position.expanded));
        w.U((uint32_t)std::clamp(pl.position.canvasScroll, 0, INT_MAX / 2));
        w.U(pl.position.selected.size());
        for (TrackId id : pl.position.selected) w.U(value(id));
    }
    return out;
}

bool DecodeViews(std::string_view data, uint64_t playlistCount, uint64_t trackCount,
                 std::vector<Playlist>* playlists, const std::vector<TrackId>* ids) {
    ByteReader r(data);
    if (r.U(playlistCount) != playlistCount) return false;
    for (size_t i = 0; i < playlistCount && r.ok; ++i) {
        auto search = r.Bytes(16384);
        if (!search.empty() && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, search.data(), (int)search.size(), nullptr, 0)) return false;
        int64_t column = r.I();
        bool ascending = r.U(1) != 0;
        auto value = [&] {
            uint32_t id = r.Unsigned<uint32_t>();
            if (playlists && !(*playlists)[i].Editable() && id != UINT32_MAX) {
                if (id >= trackCount) { r.ok = false; return UINT32_MAX; }
                if (ids) id = (*ids)[id];
            }
            return id;
        };
        PlaylistPosition pos;
        pos.focus = value();
        pos.top = value();
        pos.expanded = value();
        pos.canvasScroll = (int)r.U(INT_MAX / 2);
        uint64_t count = r.U(data.size());
        if (playlists) pos.selected.reserve((size_t)count);
        for (uint64_t j = 0; j < count && r.ok; ++j) {
            uint32_t id = value();
            if (playlists) pos.selected.push_back(id);
        }
        if (playlists) {
            auto& pl = (*playlists)[i];
            pos.search = FromUtf8(search);
            pl.position = std::move(pos);
            pl.sortColumn = column >= -2 && column <= 24 ? (int)column : -1;
            pl.sortAscending = ascending;
            if (pl.Editable()) SanitizePlaylistPosition(pl);
        }
    }
    return r.ok && r.Done();
}

// The audio hash section: varint count, then per track the saved index (as the gap from the
// previous one) and the hash. Only tracks with a known hash (FLAC) are listed.
std::string EncodeAudioHashes(const Library& library, const std::vector<uint32_t>& newId) {
    std::string out;
    ByteWriter w(out);
    std::vector<std::pair<uint32_t, uint64_t>> items;
    for (TrackId id = 0; id < (TrackId)library.Count(); ++id)
        if (newId[id] != UINT32_MAX && library[id].audioHash) items.push_back({newId[id], library[id].audioHash});
    w.U(items.size());
    uint32_t previous = 0;
    for (auto& [index, hash] : items) {  // saved indices ascend with the library's ids
        w.U(index - previous);
        w.U(hash);
        previous = index;
    }
    return out;
}

// Applies the hashes when a library is supplied (after validation), else only checks the section.
bool DecodeAudioHashes(std::string_view data, uint64_t trackCount, const std::vector<TrackId>* savedToId, Library* library) {
    ByteReader r(data);
    uint64_t count = r.U(trackCount);
    uint64_t index = 0;
    for (uint64_t i = 0; i < count && r.ok; ++i) {
        index += r.U(trackCount);
        uint64_t hash = r.U();
        if (!r.ok || index >= trackCount) return false;
        if (library) (*library)[savedToId ? (*savedToId)[(size_t)index] : (TrackId)index].audioHash = hash;
    }
    return r.ok && r.Done();
}

// The favorites section: varint count, then the saved index of each favorite, as the gap from
// the previous one. The bit lives beside Track, so only favorites are listed.
std::string EncodeFavorites(const Library& library, const std::vector<uint32_t>& newId) {
    std::string out;
    ByteWriter w(out);
    std::vector<uint32_t> items;
    for (TrackId id = 0; id < (TrackId)library.Count(); ++id)
        if (newId[id] != UINT32_MAX && library.Favorite(id)) items.push_back(newId[id]);
    w.U(items.size());
    uint32_t previous = 0;
    for (uint32_t index : items) {  // saved indices ascend with the library's ids
        w.U(index - previous);
        previous = index;
    }
    return out;
}

// Applies the favorites when a library is supplied (after validation), else only checks the section.
bool DecodeFavorites(std::string_view data, uint64_t trackCount, const std::vector<TrackId>* savedToId, Library* library) {
    ByteReader r(data);
    uint64_t count = r.U(trackCount);
    uint64_t index = 0;
    for (uint64_t i = 0; i < count && r.ok; ++i) {
        index += r.U(trackCount);
        if (!r.ok || index >= trackCount) return false;
        if (library) library->SetFavorite(savedToId ? (*savedToId)[(size_t)index] : (TrackId)index, true);
    }
    return r.ok && r.Done();
}

// The always-play-after section: varint count, then each pair as the gap from the previous source's
// saved index and the target's saved index. Pairs with either track dropped aren't saved.
std::string EncodeFollowUps(const Library& library, const std::vector<uint32_t>& newId) {
    std::string out;
    ByteWriter w(out);
    // The map is sorted by id and saved indices ascend with ids, so the pairs are written in order.
    auto saved = [&](const auto& f) {
        return f.id < newId.size() && f.value < newId.size() && newId[f.id] != UINT32_MAX && newId[f.value] != UINT32_MAX;
    };
    w.U((uint64_t)std::count_if(library.FollowUps().begin(), library.FollowUps().end(), saved));
    uint32_t previous = 0;
    for (const auto& f : library.FollowUps())
        if (saved(f)) {
            w.U(newId[f.id] - previous);
            w.U(newId[f.value]);
            previous = newId[f.id];
        }
    return out;
}

bool DecodeFollowUps(std::string_view data, uint64_t trackCount, const std::vector<TrackId>* savedToId, Library* library) {
    ByteReader r(data);
    uint64_t count = r.U(trackCount);
    uint64_t index = 0;
    for (uint64_t i = 0; i < count && r.ok; ++i) {
        index += r.U(trackCount);
        uint64_t to = r.U(trackCount);
        if (!r.ok || index >= trackCount || to >= trackCount) return false;
        if (library) {
            auto id = [&](uint64_t saved) { return savedToId ? (*savedToId)[(size_t)saved] : (TrackId)saved; };
            library->SetFollowUp(id(index), id(to));
        }
    }
    return r.ok && r.Done();
}

std::string EncodeLyrics(const Library& library, const std::vector<uint32_t>& newId) {
    std::string out;
    ByteWriter w(out);
    std::vector<std::pair<uint32_t, StringPool::Handle>> items;
    for (const auto& entry : library.LyricsMap()) {
        if (entry.id < newId.size() && newId[entry.id] != UINT32_MAX && entry.value)
            items.push_back({newId[entry.id], entry.value});
    }
    SortObjects(items.begin(), items.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    w.U(items.size());
    uint32_t previous = 0;
    for (const auto& [index, h] : items) {
        w.U(index - previous);
        w.Bytes(library.View(h));
        previous = index;
    }
    return out;
}

bool DecodeLyrics(std::string_view data, uint64_t trackCount, const std::vector<TrackId>* savedToId, Library* library) {
    ByteReader r(data);
    uint64_t count = r.U(trackCount);
    uint64_t index = 0;
    for (uint64_t i = 0; i < count && r.ok; ++i) {
        index += r.U(trackCount);
        auto text = r.Bytes(131072);
        if (!r.ok || index >= trackCount) return false;
        if (!text.empty() && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), (int)text.size(), nullptr, 0))
            return false;
        if (library) {
            TrackId id = savedToId ? (*savedToId)[(size_t)index] : (TrackId)index;
            library->SetLyrics(id, text);
        }
    }
    return r.ok && r.Done();
}

std::string EncodeWork(const Library& library, const std::vector<uint32_t>& newId) {
    std::string out;
    ByteWriter w(out);
    std::vector<std::pair<uint32_t, WorkInfo>> items;
    for (const auto& entry : library.Works()) {
        if (entry.id < newId.size() && newId[entry.id] != UINT32_MAX) items.push_back({newId[entry.id], entry.value});
    }
    SortObjects(items.begin(), items.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    w.U(items.size());
    uint32_t previous = 0;
    for (const auto& [index, info] : items) {
        w.U(index - previous);
        w.Bytes(library.View(info.work));
        w.Bytes(library.View(info.movement));
        w.U(info.movementNo);
        w.U(info.movementTotal);
        previous = index;
    }
    return out;
}

bool DecodeWork(std::string_view data, uint64_t trackCount, const std::vector<TrackId>* savedToId, Library* library) {
    ByteReader r(data);
    uint64_t count = r.U(trackCount);
    uint64_t index = 0;
    for (uint64_t i = 0; i < count && r.ok; ++i) {
        index += r.U(trackCount);
        auto work = r.Bytes(65536);
        auto movement = r.Bytes(65536);
        uint16_t no = (uint16_t)r.U(65535);
        uint16_t total = (uint16_t)r.U(65535);
        if (!r.ok || index >= trackCount) return false;
        if (!work.empty() && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, work.data(), (int)work.size(), nullptr, 0))
            return false;
        if (!movement.empty() && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, movement.data(), (int)movement.size(), nullptr, 0))
            return false;
        if (library) {
            TrackId id = savedToId ? (*savedToId)[(size_t)index] : (TrackId)index;
            library->SetWork(id, {library->Intern(work), library->Intern(movement), no, total});
        }
    }
    return r.ok && r.Done();
}

std::string EncodeCredits(const Library& library, const std::vector<uint32_t>& newId) {
    std::string out;
    ByteWriter w(out);
    std::vector<std::pair<uint32_t, TrackId>> items;
    for (const auto& entry : library.CreditSpans()) {
        if (entry.id < newId.size() && newId[entry.id] != UINT32_MAX && entry.value.second > 0)
            items.push_back({newId[entry.id], entry.id});
    }
    SortObjects(items.begin(), items.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    w.U(items.size());
    uint32_t previous = 0;
    for (const auto& [index, oldId] : items) {
        w.U(index - previous);
        size_t n = library.CreditsCount(oldId);
        const CreditHandle* cs = library.CreditsBegin(oldId);
        w.U(n);
        for (size_t j = 0; j < n; ++j) {
            w.Bytes(library.View(cs[j].role));
            w.Bytes(library.View(cs[j].name));
        }
        previous = index;
    }
    return out;
}

bool DecodeCredits(std::string_view data, uint64_t trackCount, const std::vector<TrackId>* savedToId, Library* library) {
    ByteReader r(data);
    uint64_t count = r.U(trackCount);
    uint64_t index = 0;
    for (uint64_t i = 0; i < count && r.ok; ++i) {
        index += r.U(trackCount);
        uint64_t n = r.U(4096);
        if (!r.ok || index >= trackCount) return false;
        std::vector<TagCredit> list;
        if (library) list.reserve((size_t)n);
        for (uint64_t j = 0; j < n && r.ok; ++j) {
            auto role = r.Bytes(4096);
            auto name = r.Bytes(65536);
            if (!r.ok) return false;
            if (!role.empty() && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, role.data(), (int)role.size(), nullptr, 0))
                return false;
            if (!name.empty() && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name.data(), (int)name.size(), nullptr, 0))
                return false;
            if (library) list.push_back({std::string(role), std::string(name)});
        }
        if (library) library->SetCredits(savedToId ? (*savedToId)[(size_t)index] : (TrackId)index, list);
    }
    return r.ok && r.Done();
}

// The loudness section: varint count, then per track the saved index (as the gap from the
// previous one) and Track::rgHigh. Only measured tracks are listed.
std::string EncodeLoudness(const Library& library, const std::vector<uint32_t>& newId) {
    std::string out;
    ByteWriter w(out);
    std::vector<std::pair<uint32_t, uint8_t>> items;
    for (TrackId id = 0; id < (TrackId)library.Count(); ++id)
        if (newId[id] != UINT32_MAX && library[id].rgHigh) items.push_back({newId[id], library[id].rgHigh});
    w.U(items.size());
    uint32_t previous = 0;
    for (auto& [index, high] : items) {
        w.U(index - previous);
        w.U(high);
        previous = index;
    }
    return out;
}

// Applies the values when a library is supplied (after validation), else only checks the section.
bool DecodeLoudness(std::string_view data, uint64_t trackCount, const std::vector<TrackId>* savedToId, Library* library) {
    ByteReader r(data);
    uint64_t count = r.U(trackCount);
    uint64_t index = 0;
    for (uint64_t i = 0; i < count && r.ok; ++i) {
        index += r.U(trackCount);
        uint64_t high = r.U(255);
        if (!r.ok || index >= trackCount) return false;
        if (library) (*library)[savedToId ? (*savedToId)[(size_t)index] : (TrackId)index].rgHigh = (uint8_t)high;
    }
    return r.ok && r.Done();
}

// First-play dates are optional so older players can still read the same database.
std::string EncodeFirstPlayed(const Library& library, const std::vector<uint32_t>& newId) {
    std::string out;
    ByteWriter w(out);
    for (TrackId id = 0; id < library.Count(); ++id) if (newId[id] != UINT32_MAX && library[id].firstPlayed) {
        w.U(newId[id]);
        w.U(library[id].firstPlayed);
    }
    return out;
}

bool DecodeFirstPlayed(std::string_view data, uint64_t trackCount, const std::vector<TrackId>* ids, Library* library) {
    ByteReader r(data);
    uint64_t previous = 0;
    bool any = false;
    while (!r.Done() && r.ok) {
        uint64_t id = r.U(), time = r.U(UINT32_MAX);
        if (!r.ok || id >= trackCount || (any && id <= previous) || !time) return false;
        if (library) (*library)[ids ? (*ids)[(size_t)id] : (TrackId)id].firstPlayed = (uint32_t)time;
        previous = id;
        any = true;
    }
    return r.ok;
}

// The album section: varint count, then per measured album its gain, peak, levelling (tenths of
// a dB), member count and the members as saved-index gaps. An album record is what lets a
// measured album keep its gain on the next start instead of being worked out again.
std::string EncodeAlbumMeasurements(const Library& library, const std::map<AlbumId, AlbumMeasurement>& measurements,
                                    const std::vector<uint32_t>& newId) {
    std::string out;
    ByteWriter w(out);
    struct Item {
        const AlbumMeasurement* album;
        std::vector<uint32_t> members;
    };
    std::vector<Item> items;
    for (const auto& [key, album] : measurements) {
        // Only a measurement that still describes its live tracks is written: a record left
        // behind by a previous library (or a cleared one) would claim the wrong album.
        Item item{&album, {}};
        bool kept = !album.members.empty();
        if (kept && (album.members.front() >= library.Count() || AlbumKeyOf(library[album.members.front()]) != key))
            kept = false;
        for (TrackId id : album.members) {
            if (id >= library.Count() || !(library[id].flags & Track::kRgAlbumMeasured) || library[id].rgAlbumGain != album.gain ||
                library[id].rgAlbumPeak != album.peak) kept = false;
            if (id < newId.size() && newId[id] != UINT32_MAX) item.members.push_back(newId[id]);
            else kept = false;
        }
        if (kept) items.push_back(std::move(item));
    }
    w.U(items.size());
    for (auto& item : items) {
        const AlbumMeasurement& a = *item.album;
        SortRecords(item.members.begin(), item.members.end());
        w.I(a.gain);
        w.U(a.peak);
        w.U(a.dynamics);
        w.U(item.members.size());
        uint32_t previous = 0;
        for (uint32_t index : item.members) {
            w.U(index - previous);
            previous = index;
        }
    }
    return out;
}

// Applies the records when a library is supplied (after validation), else only checks the section. Members are
// saved track indices; the album key comes from the first member's live tags, so a record whose
// tracks have since been re-tagged simply stops matching and is worked out again.
bool DecodeAlbumMeasurements(std::string_view data, uint64_t trackCount, const std::vector<TrackId>* savedToId,
                             Library* library, std::map<AlbumId, AlbumMeasurement>* measurements = nullptr) {
    ByteReader r(data);
    uint64_t count = r.U(trackCount);
    std::vector<std::pair<AlbumId, AlbumMeasurement>> albums;
    for (uint64_t i = 0; i < count && r.ok; ++i) {
        int64_t gain = r.I();
        uint64_t peak = r.U(65535), dynamics = r.U(255), members = r.U(trackCount);
        if (!r.ok || gain < INT16_MIN || gain > INT16_MAX || !members) return false;
        AlbumMeasurement album{(int16_t)gain, (uint16_t)peak, (uint8_t)dynamics, {}};
        uint64_t index = 0;
        for (uint64_t k = 0; k < members && r.ok; ++k) {
            index += r.U(trackCount);
            if (!r.ok || index >= trackCount) return false;
            if (library) {
                TrackId id = savedToId ? (*savedToId)[(size_t)index] : (TrackId)index;
                if (id == kInvalidTrack) return false;  // a record whose member was dropped
                album.members.push_back(id);
            }
        }
        if (library) albums.emplace_back(AlbumKeyOf((*library)[album.members.front()]), std::move(album));
    }
    if (!r.ok || !r.Done()) return false;
    if (library)
        for (auto& [key, album] : albums) (*measurements)[key] = std::move(album);
    return true;
}

bool TransientLock(DWORD code) { return code == ERROR_SHARING_VIOLATION || code == ERROR_ACCESS_DENIED; }

template <class Op>
bool RetryTransient(Op&& op, bool allowRetry = true) {
    for (int attempt = 0; attempt < 3; ++attempt) {
        if (op()) return true;
        if (!allowRetry || attempt == 2 || !TransientLock(GetLastError())) return false;
        Sleep(25);
    }
    return false;
}

class Writer {
public:
    Writer(const std::wstring& file, std::wstring& error) : file_(file), error_(error) {
        static std::atomic<unsigned> serial{0};
        temp_ = file + L".tmp." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(++serial);
        ok_ = RetryTransient([&] {
            handle_ = CreateFileW(temp_.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
            return handle_ != INVALID_HANDLE_VALUE;
        });
        if (!ok_) Fail(L"Couldn't create the temporary library file");
    }
    ~Writer() {
        if (handle_ != INVALID_HANDLE_VALUE) {
            CloseHandle(handle_);
            DeleteFileW(temp_.c_str());
        }
    }
    void U(uint64_t v) {
        do {
            uint8_t b = v & 0x7F;
            v >>= 7;
            buf_[used_++] = (char)(b | (v ? 0x80 : 0));
            if (used_ == buf_.size()) Flush();
        } while (v);
    }
    // Signed values are zigzag-encoded so small negatives stay one byte.
    void I(int64_t v) { U(((uint64_t)v << 1) ^ (uint64_t)-(v < 0)); }
    void Bytes(std::string_view s) {
        U(s.size());
        Raw(s);
    }
    void Raw(std::string_view s) {
        while (ok_ && !s.empty()) {
            size_t n = std::min(s.size(), buf_.size() - used_);
            memcpy(buf_.data() + used_, s.data(), n);
            used_ += n;
            s.remove_prefix(n);
            if (used_ == buf_.size()) Flush();
        }
    }
    // Ends the section list with a CRC-32 of every byte written so far, then the end tag.
    void Seal() {
        Flush();
        const uint32_t crc = crc_;
        const char bytes[4] = {(char)(crc & 0xFF), (char)(crc >> 8 & 0xFF), (char)(crc >> 16 & 0xFF), (char)(crc >> 24)};
        U(kSectionChecksum);
        Bytes(std::string_view(bytes, 4));
        U(kSectionEnd);
    }
    bool Commit() {
        Flush();
        if (!ok_) return false;
        if (!FlushFileBuffers(handle_)) { Fail(L"Couldn't flush the library file"); return false; }
        CloseHandle(handle_);
        handle_ = INVALID_HANDLE_VALUE;
        // A failed replacement must not bypass backup creation.
        const DWORD destAttrs = GetFileAttributesW(file_.c_str());
        DWORD moveError = 0;
        if (destAttrs != INVALID_FILE_ATTRIBUTES) {
            ok_ = RetryTransient([&] {
                if (ReplaceFileW(file_.c_str(), temp_.c_str(), (file_ + L".bak").c_str(),
                                 REPLACEFILE_IGNORE_MERGE_ERRORS, nullptr, nullptr) != FALSE)
                    return true;
                moveError = GetLastError();
                return false;
            }, (destAttrs & FILE_ATTRIBUTE_READONLY) == 0);
            // ERROR_UNABLE_TO_MOVE_REPLACEMENT_2: the old file already became the .bak but the new one
            // couldn't take its name. Deleting it below would leave no library.cdb and lose this save.
            if (!ok_ && GetFileAttributesW(file_.c_str()) == INVALID_FILE_ATTRIBUTES &&
                GetFileAttributesW(temp_.c_str()) != INVALID_FILE_ATTRIBUTES)
                ok_ = RetryTransient([&] {
                    if (MoveFileExW(temp_.c_str(), file_.c_str(), MOVEFILE_WRITE_THROUGH) != FALSE) return true;
                    moveError = GetLastError();
                    return false;
                });
        } else {
            ok_ = RetryTransient([&] {
                if (MoveFileExW(temp_.c_str(), file_.c_str(), MOVEFILE_WRITE_THROUGH) != FALSE) return true;
                moveError = GetLastError();
                return false;
            });
        }
        if (!ok_) {
            Fail(L"Couldn't replace the library file and its backup", moveError);
            // Keep the temporary when the destination is missing: deleting it would leave no
            // library.cdb and lose this save.
            if (GetFileAttributesW(file_.c_str()) != INVALID_FILE_ATTRIBUTES) DeleteFileW(temp_.c_str());
        }
        return ok_;
    }

private:
    void Fail(const wchar_t* action, DWORD code = 0) {
        if (!code) code = GetLastError();
        wchar_t message[512]{};
        FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code, 0,
                       message, (DWORD)std::size(message), nullptr);
        error_ = std::wstring(action) + L" (" + std::to_wstring(code) + L"): " + message;
        while (!error_.empty() && (error_.back() == L'\r' || error_.back() == L'\n')) error_.pop_back();
        ok_ = false;
    }
    void Flush() {
        DWORD written = 0;
        if (ok_ && used_) {
            crc_ = Crc32((const unsigned char*)buf_.data(), used_, crc_);
            if (!WriteFile(handle_, buf_.data(), (DWORD)used_, &written, nullptr)) Fail(L"Couldn't write the library file");
            else if (written != used_) {
                error_ = L"Couldn't write the complete library file.";
                ok_ = false;
            }
        }
        used_ = 0;
    }
    std::wstring file_, temp_;
    std::wstring& error_;
    HANDLE handle_ = INVALID_HANDLE_VALUE;
    std::array<char, 64 * 1024> buf_;
    size_t used_ = 0;
    uint32_t crc_ = 0;
    bool ok_ = false;
};

// Buffered reader over a FileSource with a 64 KiB window; any overrun or malformed varint latches
// ok=false and parks the cursor at EOF, so callers only need to check ok at the end.
class Reader {
public:
    explicit Reader(FileSource& file) : file_(file) {}
    bool ok = true;
    size_t Remaining() const { return (size_t)(file_.Size() - p_); }
    uint64_t U(uint64_t max = UINT64_MAX) {
        uint64_t v = 0;
        for (int shift = 0; shift < 64; shift += 7) {
            std::string_view byte = Raw(1);
            if (!ok) return 0;
            uint8_t c = (uint8_t)byte[0];
            if (shift == 63 && c > 1) return Fail();
            v |= (uint64_t)(c & 0x7F) << shift;
            if (!(c & 0x80)) return v <= max ? v : Fail();
        }
        return Fail();
    }
    template <typename T> T Unsigned() { return (T)U(std::numeric_limits<T>::max()); }
    int64_t I() {
        uint64_t v = U();
        return (int64_t)(v >> 1) ^ -(int64_t)(v & 1);
    }
    int16_t Gain() {
        int64_t v = I();
        if (v < INT16_MIN || v > INT16_MAX) Fail();
        return ok ? (int16_t)v : 0;
    }
    std::string_view Bytes() {
        uint64_t n = U();
        if (!ok || n > Remaining()) return Fail(), std::string_view();
        return Raw((size_t)n);
    }
    void SkipBytes() {
        uint64_t n = U();
        if (!ok || n > Remaining()) Fail();
        else p_ += (size_t)n;
    }
    size_t Position() const { return p_; }
    std::string_view Raw(size_t n) {
        if (!ok || n > Remaining()) return Fail(), std::string_view();
        if (!n) return {};
        if (p_ < cacheStart_ || p_ >= cacheStart_ + cached_) {
            cacheStart_ = p_;
            cached_ = std::min(Remaining(), cache_.size());
            if (!file_.Read(p_, cached_, cache_.data())) return Fail(), std::string_view();
        }
        std::string_view s;
        if (n <= cacheStart_ + cached_ - p_) {
            s = {cache_.data() + (p_ - cacheStart_), n};
        } else {
            if (!file_.Read(p_, n, scratch_)) return Fail(), std::string_view();
            s = scratch_;
        }
        p_ += n;
        return s;
    }

private:
    uint64_t Fail() {
        ok = false;
        p_ = (size_t)file_.Size();
        return 0;
    }
    FileSource& file_;
    std::array<char, 64 * 1024> cache_;
    std::string scratch_;  // only strings crossing the read window; consumed immediately
    size_t cacheStart_ = 0, cached_ = 0;
    size_t p_ = 0;
};

void CompactSortedHandles(std::vector<StringPool::Handle>& strings, size_t& sorted) {
    if (strings.size() <= sorted) return;
    SortRecords(strings.begin() + (ptrdiff_t)sorted, strings.end());
    strings.erase(std::unique(strings.begin() + (ptrdiff_t)sorted, strings.end()), strings.end());
    std::inplace_merge(strings.begin(), strings.begin() + (ptrdiff_t)sorted, strings.end());
    strings.erase(std::unique(strings.begin(), strings.end()), strings.end());
    sorted = strings.size();
}

// Reads the section list after the playlists. Each payload is copied out before the next read.
bool ReadSections(Reader& r, Sections& out) {
    for (;;) {
        const size_t at = r.Position();
        uint64_t tag = r.U();
        if (!r.ok) return false;
        if (tag == kSectionEnd) return true;
        if (out.hasChecksum) return false;  // the checksum seals the file: nothing may follow it
        uint64_t length = r.U(r.Remaining());
        if (!r.ok || length > kMaxSectionBytes) return false;
        std::string_view body = r.Raw((size_t)length);
        if (!r.ok) return false;
        if (tag == kSectionChecksum) {
            if (body.size() != 4) return false;
            out.hasChecksum = true;
            out.checksum = (uint32_t)(uint8_t)body[0] | (uint32_t)(uint8_t)body[1] << 8 |
                           (uint32_t)(uint8_t)body[2] << 16 | (uint32_t)(uint8_t)body[3] << 24;
            out.checkedBytes = at;
            continue;
        }
        // A repeated tag is malformed; the first copy wins.
        if ((tag == kSectionPlayLog && out.hasPlayLog) || (tag == kSectionPoints && out.hasPoints) ||
            (tag == kSectionAudioHash && out.hasAudioHash) || (tag == kSectionPlaylistViews && out.hasViews) ||
            (tag == kSectionLoudness && out.hasLoudness) || (tag == kSectionAlbumMeasurement && out.hasAlbums) ||
            (tag == kSectionFirstPlayed && out.hasFirstPlayed) ||
            (tag == kSectionAlbumEditions && out.hasAlbumEditions) ||
            (tag == kSectionAlbumArt && out.hasAlbumArt) || (tag == kSectionTaste && out.hasTaste) ||
            (tag == kSectionTasteParts && out.hasTasteParts) || (tag == kSectionFavorites && out.hasFavorites) ||
            (tag == kSectionWork && out.hasWork) || (tag == kSectionCredits && out.hasCredits) ||
            (tag == kSectionLyrics && out.hasLyrics) || (tag == kSectionFollowUps && out.hasFollowUps)) return false;
        if (tag == kSectionPlaylistViews) {
            out.views.assign(body);
            out.hasViews = true;
        } else if (tag == kSectionPlayLog && !out.hasPlayLog) {
            out.playLog.assign(body);
            out.hasPlayLog = true;
        } else if (tag == kSectionPoints && !out.hasPoints) {
            out.points.assign(body);
            out.hasPoints = true;
        } else if (tag == kSectionAudioHash && !out.hasAudioHash) {
            out.audioHash.assign(body);
            out.hasAudioHash = true;
        } else if (tag == kSectionLoudness) {
            out.loudness.assign(body);
            out.hasLoudness = true;
        } else if (tag == kSectionFirstPlayed) {
            out.firstPlayed.assign(body);
            out.hasFirstPlayed = true;
        } else if (tag == kSectionAlbumMeasurement) {
            out.albums.assign(body);
            out.hasAlbums = true;
        } else if (tag == kSectionAlbumEditions) {
            out.albumEditions.assign(body);
            out.hasAlbumEditions = true;
        } else if (tag == kSectionAlbumArt) {
            out.albumArt.assign(body);
            out.hasAlbumArt = true;
        } else if (tag == kSectionTaste) {
            out.taste.assign(body);
            out.hasTaste = true;
        } else if (tag == kSectionTasteParts) {
            out.tasteParts.assign(body);
            out.hasTasteParts = true;
        } else if (tag == kSectionFavorites) {
            out.favorites.assign(body);
            out.hasFavorites = true;
        } else if (tag == kSectionWork) {
            out.work.assign(body);
            out.hasWork = true;
        } else if (tag == kSectionCredits) {
            out.credits.assign(body);
            out.hasCredits = true;
        } else if (tag == kSectionLyrics) {
            out.lyrics.assign(body);
            out.hasLyrics = true;
        } else if (tag == kSectionFollowUps) {
            out.followUps.assign(body);
            out.hasFollowUps = true;
        } else {
            for (const auto& u : out.unknown) {
                uint64_t existingTag = 0;
                std::string_view ignored;
                if (UnpackUnknownSection(u, existingTag, ignored) && existingTag == tag) return false;
            }
            if ((tag & kSectionHasTrackRefs) == 0) out.unknown.push_back(PackUnknownSection(tag, body));
        }
    }
}

// Walks the whole file without building anything, returning the counts. Every section is checked
// here, so LoadLibrary can decode afterwards knowing it cannot fail on bad input.
bool ValidateLibrary(FileSource& input, uint64_t& stringCount, uint64_t& trackCount, uint64_t& playlistCount,
                     uint32_t& version) {
    Reader r(input);
    std::string_view head = r.Raw(8);
    if (r.ok) memcpy(&version, head.data() + 4, 4);
    if (!r.ok || head.substr(0, 4) != "CDLB" || (version != 1 && version != kVersion)) return false;
    stringCount = r.U(r.Remaining());
    if (!r.ok) return false;
    std::vector<uint32_t> pathLengths;
    try {
        pathLengths.assign((size_t)stringCount + 1, UINT32_MAX);
    } catch (const std::bad_alloc&) {
        return false;
    }
    pathLengths[0] = 0;
    for (uint64_t i = 0; i < stringCount && r.ok; ++i) {
        auto text = r.Bytes();
        if (text.size() > (1u << 20) || (!text.empty() &&
            !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), (int)text.size(), nullptr, 0))) return false;
        if (std::none_of(text.begin(), text.end(), [](unsigned char c) { return c < 32; })) {
            int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), (int)text.size(), nullptr, 0);
            if (length <= 32767) pathLengths[(size_t)i + 1] = (uint32_t)length;
        }
    }
    trackCount = r.U(r.Remaining() / 34);
    for (uint64_t i = 0; i < trackCount && r.ok; ++i) {
        size_t dir = (size_t)r.U(stringCount), file = (size_t)r.U(stringCount);
        if (!r.ok || !file || !pathLengths[file] || pathLengths[dir] == UINT32_MAX || pathLengths[file] == UINT32_MAX ||
            (uint64_t)pathLengths[dir] + pathLengths[file] + 1 > 32767) return false;
        for (int field = 0; field < 10; ++field) r.U(stringCount);
        r.U();
        r.U();
        for (int u = 0; u < 6; ++u) r.Unsigned<uint32_t>();
        for (int u = 0; u < 4; ++u) r.Unsigned<uint16_t>();
        for (int u = 0; u < 3; ++u) r.Unsigned<uint8_t>();
        r.U((uint64_t)kLastCodec);
        r.U(100);
        for (int u = 0; u < 3; ++u) r.Unsigned<uint16_t>();
        r.Gain();
        r.Gain();
    }
    playlistCount = r.U(r.Remaining() / 4);
    for (uint64_t i = 0; i < playlistCount && r.ok; ++i) {
        r.U((uint64_t)PlaylistKind::Auto);
        r.SkipBytes();
        r.SkipBytes();
        uint64_t items = r.U(r.Remaining());
        for (uint64_t k = 0; k < items && r.ok; ++k) {
            if (!trackCount) r.ok = false;
            else r.U(trackCount - 1);
        }
    }
    if (version >= 2) {
        Sections sections;
        if (!ReadSections(r, sections)) return false;
        // Files saved before the checksum existed have none and are read as before.
        if (sections.hasChecksum) {
            uint32_t crc = 0;
            std::string chunk;
            for (uint64_t at = 0; at < sections.checkedBytes;) {
                const size_t n = (size_t)std::min<uint64_t>(sections.checkedBytes - at, 1u << 20);
                if (!input.Read(at, n, chunk) || chunk.size() != n) return false;
                crc = Crc32((const unsigned char*)chunk.data(), n, crc);
                at += n;
            }
            if (crc != sections.checksum) return false;
        }
        std::vector<PlayEvent> log;
        PointsState points;
        if (sections.hasPlayLog && !DecodePlayLog(sections.playLog, trackCount, nullptr, log)) return false;
        if (sections.hasPoints && !DecodePoints(sections.points, trackCount, nullptr, points)) return false;
        if (sections.hasAudioHash && !DecodeAudioHashes(sections.audioHash, trackCount, nullptr, nullptr)) return false;
        if (sections.hasLoudness && !DecodeLoudness(sections.loudness, trackCount, nullptr, nullptr)) return false;
        if (sections.hasAlbums && !DecodeAlbumMeasurements(sections.albums, trackCount, nullptr, nullptr)) return false;
        if (sections.hasFirstPlayed && !DecodeFirstPlayed(sections.firstPlayed, trackCount, nullptr, nullptr)) return false;
        if (sections.hasAlbumEditions &&
            !DecodeAlbumDatabase(sections.albumEditions, trackCount, nullptr, nullptr, nullptr)) return false;
        if (sections.hasAlbumArt && !DecodeAlbumArt(sections.albumArt, trackCount, nullptr, nullptr)) return false;
        if (sections.hasTaste && !DecodeTaste(sections.taste, trackCount, nullptr, nullptr)) return false;
        if (sections.hasTasteParts && !DecodeTasteParts(sections.tasteParts, trackCount, nullptr, nullptr)) return false;
        if (sections.hasFavorites && !DecodeFavorites(sections.favorites, trackCount, nullptr, nullptr)) return false;
        if (sections.hasWork && !DecodeWork(sections.work, trackCount, nullptr, nullptr)) return false;
        if (sections.hasCredits && !DecodeCredits(sections.credits, trackCount, nullptr, nullptr)) return false;
        if (sections.hasLyrics && !DecodeLyrics(sections.lyrics, trackCount, nullptr, nullptr)) return false;
        if (sections.hasFollowUps && !DecodeFollowUps(sections.followUps, trackCount, nullptr, nullptr)) return false;
        if (sections.hasViews && !DecodeViews(sections.views, playlistCount, trackCount, nullptr, nullptr)) return false;
    }
    return r.ok && r.Remaining() == 0;
}

}  // namespace

static bool WriteDatabase(const std::wstring& file, const Library& library,
                          const std::vector<Playlist>& playlists, const std::vector<PlayEvent>& log,
                          const PointsState* points, const std::map<AlbumId, AlbumMeasurement>& measurements,
                          const std::vector<AlbumGroup>& albumGroups,
                          const TrackMusicBrainzTable& musicBrainz, const TasteState& taste,
                          const std::vector<std::string>& unknownSections,
                          std::wstring* error) {
    std::wstring ignored;
    std::wstring& failure = error ? *error : ignored;
    failure.clear();
    // Keep library tracks (also missing ones: their stats survive an unplugged drive) and
    // anything a stored playlist refers to. View playlists are recomputed on load.
    // newId: old id -> saved index, or UINT32_MAX for a track that is dropped.
    std::vector<uint32_t> newId(library.Count(), UINT32_MAX);
    for (TrackId id = 0; id < (TrackId)library.Count(); ++id)
        if ((library[id].flags & (Track::kInLibrary | Track::kInbox | Track::kMissing | Track::kExcluded | Track::kCollected)) || library[id].rating ||
            library.Favorite(id) || library.FollowUp(id) != UINT32_MAX ||
            library[id].playCount || library[id].skipCount || library[id].firstPlayed || library[id].lastPlayed) newId[id] = 0;
    for (const auto& e : log) if (e.id < newId.size()) newId[e.id] = 0;
    for (const auto& f : library.FollowUps()) if (f.value < newId.size()) newId[f.value] = 0;
    if (points) for (const auto& e : points->recent) if (e.id < newId.size()) newId[e.id] = 0;
    for (const auto& pl : playlists)
        if (pl.Editable())
            for (TrackId id : pl.items) {
                if (id >= newId.size()) {
                    failure = L"A playlist contains an invalid track reference.";
                    return false;
                }
                newId[id] = 0;
            }
    // Album organization is user data too: every member of an edition keeps its library record,
    // even when it is temporarily missing, so a rescan cannot dissolve a manually grouped album.
    for (const auto& group : albumGroups) {
        for (const auto& edition : group.editions)
            for (TrackId id : edition.tracks) if (id < newId.size()) newId[id] = 0;
        for (const auto& match : group.matches) {
            if (match.a < newId.size()) newId[match.a] = 0;
            if (match.b < newId.size()) newId[match.b] = 0;
        }
        for (const auto& preferred : group.preferredTracks)
            if (preferred.track < newId.size()) newId[preferred.track] = 0;
    }

    // A sorted handle dictionary replaces heap nodes per string; binary search needs no
    // second index. Incremental compaction keeps `strings` bounded by unique handles + 8K.
    std::vector<StringPool::Handle> strings;
    size_t sorted = 0;
    uint32_t count = 0;
    for (TrackId id = 0; id < (TrackId)library.Count(); ++id) {
        if (newId[id] == UINT32_MAX) continue;
        newId[id] = count++;
        const Track& t = library[id];
        for (auto h : {t.dir, t.file, t.title, t.artist, t.album, t.albumArtist, t.genre, t.date, t.composer, t.comment,
                       t.grouping, t.label})
            if (h) strings.push_back(h);
        if (strings.size() - sorted >= 8192) CompactSortedHandles(strings, sorted);
    }
    CompactSortedHandles(strings, sorted);
    strings.shrink_to_fit();
    auto str = [&](StringPool::Handle h) -> uint32_t {
        return h ? (uint32_t)(std::lower_bound(strings.begin(), strings.end(), h) - strings.begin()) + 1 : 0;
    };
    Writer w(file, failure);
    w.Raw("CDLB");
    w.Raw(std::string_view(reinterpret_cast<const char*>(&kVersion), 4));
    w.U(strings.size());
    for (auto h : strings) w.Bytes(library.View(h));
    w.U(count);
    for (TrackId id = 0; id < (TrackId)library.Count(); ++id) {
        if (newId[id] == UINT32_MAX) continue;
        const Track& t = library[id];
        for (auto h : {t.dir, t.file, t.title, t.artist, t.album, t.albumArtist, t.genre, t.date, t.composer, t.comment,
                       t.grouping, t.label})
            w.U(str(h));
        for (uint64_t v : {t.fileSize, t.fileTime, (uint64_t)t.durationMs, (uint64_t)t.sampleRate, (uint64_t)t.added,
                           (uint64_t)t.lastPlayed, (uint64_t)t.playCount, (uint64_t)t.skipCount, (uint64_t)t.bitrate,
                           (uint64_t)t.trackNo, (uint64_t)t.trackTotal, (uint64_t)t.bpm, (uint64_t)t.disc,
                           (uint64_t)t.discTotal, (uint64_t)t.channels, (uint64_t)t.codec, (uint64_t)t.rating,
                           (uint64_t)(t.flags & ~Track::kFailed), (uint64_t)t.rgTrackPeak, (uint64_t)t.rgAlbumPeak})
            w.U(v);
        w.I(t.rgTrackGain);
        w.I(t.rgAlbumGain);
    }
    std::vector<StringPool::Handle>().swap(strings);
    w.U(playlists.size());
    for (const auto& pl : playlists) {
        w.U((uint64_t)pl.kind);
        w.Bytes(ToUtf8(pl.name));
        w.Bytes(pl.rules);
        if (!pl.Editable() && pl.sortColumn != -2) {
            w.U(0);
            continue;
        }
        std::vector<TrackId> kept;
        kept.reserve(pl.items.size());
        for (TrackId id : pl.items)
            if (id < newId.size() && newId[id] != UINT32_MAX) kept.push_back(id);
        w.U(kept.size());
        for (TrackId id : kept) w.U(newId[id]);
    }
    // Version 2 sections. The points section is written only once points have been granted, so
    // a file saved before that still gets its back pay on the next start.
    w.U(kSectionPlayLog);
    w.Bytes(EncodePlayLog(log, newId));
    if (points != nullptr) {
        w.U(kSectionPoints);
        w.Bytes(EncodePoints(*points, newId));
    }
    w.U(kSectionAudioHash);
    w.Bytes(EncodeAudioHashes(library, newId));
    w.U(kSectionLoudness);
    w.Bytes(EncodeLoudness(library, newId));
    w.U(kSectionAlbumMeasurement);
    w.Bytes(EncodeAlbumMeasurements(library, measurements, newId));
    w.U(kSectionPlaylistViews);
    w.Bytes(EncodeViews(playlists, newId));
    w.U(kSectionFirstPlayed);
    w.Bytes(EncodeFirstPlayed(library, newId));
    w.U(kSectionAlbumEditions);
    w.Bytes(EncodeAlbumDatabase(albumGroups, musicBrainz, newId));
    w.U(kSectionAlbumArt);
    w.Bytes(EncodeAlbumArt(albumGroups, newId));
    w.U(kSectionTaste);
    w.Bytes(EncodeTaste(taste, newId));
    w.U(kSectionTasteParts);
    w.Bytes(EncodeTasteParts(taste, newId));
    w.U(kSectionFavorites);
    w.Bytes(EncodeFavorites(library, newId));
    w.U(kSectionWork);
    w.Bytes(EncodeWork(library, newId));
    w.U(kSectionCredits);
    w.Bytes(EncodeCredits(library, newId));
    if (!library.LyricsMap().empty()) {
        w.U(kSectionLyrics);
        w.Bytes(EncodeLyrics(library, newId));
    }
    if (!library.FollowUps().empty()) {
        w.U(kSectionFollowUps);
        w.Bytes(EncodeFollowUps(library, newId));
    }
    for (const auto& u : unknownSections) {
        uint64_t tag = 0;
        std::string_view payload;
        if (UnpackUnknownSection(u, tag, payload) && tag != kSectionEnd && tag != kSectionChecksum &&
            (tag & kSectionHasTrackRefs) == 0) {
            w.U(tag);
            w.Bytes(payload);
        }
    }
    w.Seal();
    std::vector<uint32_t>().swap(newId);
    return w.Commit();
}

bool ReadLibraryArchive(const std::wstring& file, LibraryArchive& out) {
    FileSource input(file);
    if (!input.Valid() || input.Size() >= (1ull << 31)) return false;
    auto reject = [] { return false; };
    uint64_t stringCount = 0, trackCount = 0, playlistCount = 0;
    uint32_t version = 0;
    if (!ValidateLibrary(input, stringCount, trackCount, playlistCount, version)) {
        // Never let the next save overwrite a library we couldn't read.
        return reject();
    }
    // Decode into a replacement. An invalid path or failed read leaves the live state intact.
    Library pending;
    std::vector<Playlist> loaded;
    Reader r(input);
    r.Raw(8);
    uint64_t n = r.U();
    std::vector<StringPool::Handle> strings;
    try {
        pending.Reserve((size_t)n, (size_t)trackCount);
        strings.assign((size_t)n + 1, 0);
    } catch (const std::bad_alloc&) {
        return reject();
    }
    for (uint64_t i = 0; i < n; ++i) strings[(size_t)i + 1] = pending.Intern(r.Bytes());
    auto str = [&]() -> StringPool::Handle { return strings[(size_t)r.U()]; };
    n = r.U();
    std::vector<TrackId> ids;
    for (uint64_t i = 0; i < n; ++i) {
        StringPool::Handle dir = str(), name = str();
        TrackId id;
        if (pending.View(name).find_first_of("\\/") == std::string_view::npos && (!dir || !pending.View(name).empty())) {
            id = pending.Add(dir, name);
        } else {
            std::string path(pending.View(dir));
            if (!path.empty()) path += (char)kPathSep;
            path.append(pending.View(name));
            id = pending.Add(FromUtf8(path));
        }
        if (id == UINT32_MAX) return reject();
        Track& t = pending[id];
        for (auto* h : {&t.title, &t.artist, &t.album, &t.albumArtist, &t.genre, &t.date, &t.composer, &t.comment,
                        &t.grouping, &t.label})
            *h = str();
        t.fileSize = r.U();
        t.fileTime = r.U();
        t.durationMs = r.Unsigned<uint32_t>();
        t.sampleRate = r.Unsigned<uint32_t>();
        t.added = r.Unsigned<uint32_t>();
        t.lastPlayed = r.Unsigned<uint32_t>();
        t.playCount = r.Unsigned<uint32_t>();
        t.skipCount = r.Unsigned<uint32_t>();
        t.bitrate = r.Unsigned<uint16_t>();
        t.trackNo = r.Unsigned<uint16_t>();
        t.trackTotal = r.Unsigned<uint16_t>();
        t.bpm = r.Unsigned<uint16_t>();
        t.disc = r.Unsigned<uint8_t>();
        t.discTotal = r.Unsigned<uint8_t>();
        t.channels = r.Unsigned<uint8_t>();
        t.codec = (Codec)r.U();
        t.rating = (uint8_t)r.U();
        t.flags = r.Unsigned<uint16_t>();
        t.rgTrackPeak = r.Unsigned<uint16_t>();
        t.rgAlbumPeak = r.Unsigned<uint16_t>();
        t.rgTrackGain = r.Gain();
        t.rgAlbumGain = r.Gain();
        // ids stays empty while saved order matches library order; only a path change (a re-Add
        // that merged or reordered tracks) forces the explicit remap table.
        if (!ids.empty() || id != (TrackId)i) {
            if (ids.empty()) {
                ids.resize((size_t)n);
                for (size_t k = 0; k < (size_t)i; ++k) ids[k] = (TrackId)k;
            }
            ids[(size_t)i] = id;
        }
    }
    std::vector<StringPool::Handle>().swap(strings);
    n = r.U();
    loaded.reserve((size_t)n);
    for (uint64_t i = 0; i < n; ++i) {
        Playlist pl;
        pl.kind = (PlaylistKind)r.U();
        pl.name = FromUtf8(r.Bytes());
        pl.rules = std::string(r.Bytes());
        uint64_t items = r.U();
        pl.items.resize((size_t)items);
        for (uint64_t k = 0; k < items; ++k) {
            size_t index = (size_t)r.U();
            pl.items[(size_t)k] = ids.empty() ? (TrackId)index : ids[index];
        }
        loaded.push_back(std::move(pl));
    }
    // Sections were validated above, so decoding them now cannot fail.
    Sections sections;
    if (version >= 2) ReadSections(r, sections);
    if (!r.ok || r.Remaining()) return reject();
    const std::vector<TrackId>* savedToId = ids.empty() ? nullptr : &ids;
    if (sections.hasViews && !DecodeViews(sections.views, playlistCount, trackCount, &loaded, savedToId)) return reject();
    LibraryArchive data;
    data.library = std::move(pending);
    data.playlists = std::move(loaded);
    std::vector<PlayEvent> log;
    if (sections.hasPlayLog) DecodePlayLog(sections.playLog, trackCount, savedToId, log);
    data.log = std::move(log);
    if (sections.hasAudioHash) DecodeAudioHashes(sections.audioHash, trackCount, savedToId, &data.library);
    if (sections.hasLoudness) DecodeLoudness(sections.loudness, trackCount, savedToId, &data.library);
    if (sections.hasAlbums) DecodeAlbumMeasurements(sections.albums, trackCount, savedToId, &data.library, &data.albums);
    data.hasPoints = sections.hasPoints;
    if (data.hasPoints) DecodePoints(sections.points, trackCount, savedToId, data.points);
    if (sections.hasFirstPlayed) DecodeFirstPlayed(sections.firstPlayed, trackCount, savedToId, &data.library);
    data.hasAlbumEditions = sections.hasAlbumEditions;
    if (sections.hasAlbumEditions &&
        !DecodeAlbumDatabase(sections.albumEditions, trackCount, savedToId, &data.albumGroups, &data.trackMusicBrainz))
        return reject();
    if (sections.hasAlbumArt && !DecodeAlbumArt(sections.albumArt, trackCount, savedToId, &data.albumGroups))
        return reject();
    if (sections.hasTaste && !DecodeTaste(sections.taste, trackCount, savedToId, &data.taste)) return reject();
    if (sections.hasTasteParts && !DecodeTasteParts(sections.tasteParts, trackCount, savedToId, &data.taste.parts))
        return reject();
    if (sections.hasFavorites && !DecodeFavorites(sections.favorites, trackCount, savedToId, &data.library))
        return reject();
    if (sections.hasWork && !DecodeWork(sections.work, trackCount, savedToId, &data.library))
        return reject();
    if (sections.hasCredits && !DecodeCredits(sections.credits, trackCount, savedToId, &data.library))
        return reject();
    if (sections.hasLyrics && !DecodeLyrics(sections.lyrics, trackCount, savedToId, &data.library))
        return reject();
    if (sections.hasFollowUps && !DecodeFollowUps(sections.followUps, trackCount, savedToId, &data.library))
        return reject();
    for (const auto& e : data.log) if (e.flags & PlayEvent::kCounted) {
        auto& first = data.library[e.id].firstPlayed;
        if (!first || e.time < first) first = e.time;
    }
    data.unknownSections = std::move(sections.unknown);
    data.library.Touch();
    out = std::move(data);
    return true;
}

bool WriteLibraryArchive(const std::wstring& file, const LibraryArchive& data, std::wstring& error) {
    return WriteDatabase(file, data.library, data.playlists, data.log, data.hasPoints ? &data.points : nullptr,
                         data.albums, data.albumGroups, data.trackMusicBrainz, data.taste, data.unknownSections, &error);
}

LibraryArchive CaptureLibraryArchive(const std::vector<Playlist>& playlists) {
    LibraryArchive data;
    for (TrackId id = 0; id < g_lib.Count(); ++id) data.library.ImportTrack(g_lib, id);
    data.library.CopyExtrasFrom(g_lib);
    data.playlists = playlists;
    for (auto& pl : data.playlists) {
        if (pl.Editable()) SanitizePlaylistPosition(pl);
        else {
            auto valid = [&](TrackId id) { return data.library.Contains(id); };
            std::erase_if(pl.position.selected, [&](TrackId id) { return !valid(id); });
            for (auto* id : {&pl.position.focus, &pl.position.top, &pl.position.expanded})
                if (!valid(*id)) *id = kInvalidTrack;
        }
    }
    data.log = PlayLog();
    data.hasPoints = PointsInitialized();
    data.points = CurrentPointsState();
    // Album keys contain pool handles; the snapshot has its own string pool.
    for (const auto& [key, album] : g_albumMeasurements)
        if (!album.members.empty() && album.members.front() < data.library.Count())
            data.albums[AlbumKeyOf(data.library[album.members.front()])] = album;
    // Album groups refer to track ids, which ImportTrack preserves; raw UTF-8 fields need no remap.
    data.albumGroups = g_albumGroups;
    g_trackMusicBrainz.ForEach([&](TrackId id, TrackMusicBrainzTable::Ids ids) {
        if (data.library.Contains(id)) data.trackMusicBrainz.Set(id, ids.releaseGroup, ids.release);
    });
    data.taste = CurrentTaste();
    data.unknownSections = g_unknownSections;
    return data;
}

static void ApplyLibraryArchive(LibraryArchive&& data, std::vector<Playlist>& playlists) {
    g_lib = std::move(data.library);
    playlists = std::move(data.playlists);
    SetPlayLog(std::move(data.log));
    g_albumMeasurements = std::move(data.albums);
    g_albumGroups = std::move(data.albumGroups);
    g_trackMusicBrainz = std::move(data.trackMusicBrainz);
    g_unknownSections = std::move(data.unknownSections);
    AlbumGroupsChanged();
    if (!data.hasAlbumEditions) AutoGroupAlbums();  // migrate a library written before editions existed
    else ReconcileAlbumGroups();
    if (data.hasPoints) SetPointsState(std::move(data.points));
    else ResetPoints();
    SetTaste(std::move(data.taste));
}

bool SaveLibrary(const std::wstring& file, const std::vector<Playlist>& playlists, std::wstring* error) {
    return WriteDatabase(file, g_lib, playlists, PlayLog(), PointsInitialized() ? &CurrentPointsState() : nullptr,
                         g_albumMeasurements, g_albumGroups, g_trackMusicBrainz, CurrentTaste(), g_unknownSections, error);
}

bool LoadLibrary(const std::wstring& file, std::vector<Playlist>& playlists, std::wstring* preserved) {
    if (preserved) preserved->clear();
    LibraryArchive data;
    if (!ReadLibraryArchive(file, data)) {
        // Keep the existing live-profile recovery contract, but never mutate backup input.
        static std::atomic<unsigned> serial{0};
        std::wstring original = file + L".bad-" + std::to_wstring(UnixNow()) + L"-" +
            std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(++serial);
        // A locked file stays where it is; either way the caller can name the copy it kept.
        if (MoveFileExW(file.c_str(), original.c_str(), 0) && preserved) *preserved = std::move(original);
        return false;
    }
    ApplyLibraryArchive(std::move(data), playlists);
    return true;
}

// --- Dated copies -----------------------------------------------------------------------------------
// library.cdb.bak only reaches one save back, so a save that lost data (a bug, a library emptied by
// mistake) becomes the backup with the next save. Once a day the saved file is also copied to
// library-history\library-YYYY-MM-DD.cdb (UTC dates): the last kDailyCopies days, plus the first copy
// of each of the last kMonthlyCopies months, so a long-time user can always go back a few months.
namespace {

constexpr size_t kDailyCopies = 7, kMonthlyCopies = 3;

std::wstring HistoryDir(const std::wstring& file) {
    const size_t slash = file.find_last_of(L"\\/");
    return (slash == std::wstring::npos ? std::wstring() : file.substr(0, slash + 1)) + L"library-history";
}

// "library-2026-11-18.cdb" for a UnixNow() time (days from civil, H. Hinnant's algorithm).
std::wstring SnapshotName(uint32_t now) {
    const int64_t days = now / 86400 + 719468;
    const int64_t era = days / 146097, doe = days - era * 146097;
    const int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    const int64_t day = doy - (153 * mp + 2) / 5 + 1, month = mp < 10 ? mp + 3 : mp - 9;
    const int64_t year = yoe + era * 400 + (month <= 2);
    wchar_t name[32];
    swprintf(name, 32, L"library-%04d-%02d-%02d.cdb", (int)year, (int)month, (int)day);
    return name;
}

bool IsSnapshotName(std::wstring_view name) {
    if (name.size() != 22 || name.substr(0, 8) != L"library-" || name.substr(18) != L".cdb") return false;
    for (size_t i = 8; i < 18; ++i)
        if ((i == 12 || i == 15) ? name[i] != L'-' : (name[i] < L'0' || name[i] > L'9')) return false;
    return true;
}

}  // namespace

std::vector<std::wstring> LibrarySnapshots(const std::wstring& file) {
    const std::wstring dir = HistoryDir(file);
    std::vector<std::wstring> names;
    WIN32_FIND_DATAW found;
    HANDLE h = FindFirstFileW((dir + kPathSep + L"library-*.cdb").c_str(), &found);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!(found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && IsSnapshotName(found.cFileName))
                names.push_back(found.cFileName);
        } while (FindNextFileW(h, &found));
        FindClose(h);
    }
    SortObjects(names.begin(), names.end(), [](const std::wstring& a, const std::wstring& b) { return a > b; });  // newest first
    for (auto& name : names) name = dir + kPathSep + name;
    return names;
}

bool KeepLibrarySnapshot(const std::wstring& file, uint32_t now) {
    const std::wstring dir = HistoryDir(file);
    CreateDirectoryW(dir.c_str(), nullptr);
    const std::wstring target = dir + kPathSep + SnapshotName(now);
    if (GetFileAttributesW(target.c_str()) != INVALID_FILE_ATTRIBUTES) return true;  // today's copy exists
    // Copied beside it first, so a copy cut short never carries a dated name.
    const std::wstring temp = target + L".tmp";
    if (!CopyFileW(file.c_str(), temp.c_str(), FALSE) ||
        !MoveFileExW(temp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(temp.c_str());
        return false;
    }
    std::vector<std::wstring> all = LibrarySnapshots(file);  // newest first
    std::vector<bool> keep(all.size(), false);
    for (size_t i = 0; i < all.size() && i < kDailyCopies; ++i) keep[i] = true;
    // The first copy of a month is the last one listed with that month, the list being newest first.
    size_t months = 0;
    for (size_t i = 0; i < all.size() && months < kMonthlyCopies; ++i) {
        const std::wstring month = all[i].substr(all[i].size() - 14, 7);
        const bool firstOfMonth = i + 1 == all.size() || all[i + 1].substr(all[i + 1].size() - 14, 7) != month;
        if (firstOfMonth) {
            keep[i] = true;
            ++months;
        }
    }
    for (size_t i = 0; i < all.size(); ++i)
        if (!keep[i]) DeleteFileW(all[i].c_str());
    return true;
}

std::wstring LoadNewestSnapshot(const std::wstring& file, std::vector<Playlist>& playlists) {
    for (const std::wstring& copy : LibrarySnapshots(file)) {
        LibraryArchive data;
        if (ReadLibraryArchive(copy, data)) {
            ApplyLibraryArchive(std::move(data), playlists);
            return copy;
        }
    }
    return {};
}
