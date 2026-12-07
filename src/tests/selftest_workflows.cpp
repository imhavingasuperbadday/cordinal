// Seeded properties and feature workflows use independent reference results, not implementation
// details. Failure messages include the seed and case so a rare permutation can be reproduced.
#include "selftest_common.h"
#include "discart.h"
#include "playlist_shuffle.h"
#include "sort.h"
#include <memory>
#include <numeric>

namespace {
struct Random {
    uint32_t value = TestSeed();
    uint32_t Next(uint32_t bound) { value = value * 1664525u + 1013904223u; return bound ? value % bound : 0; }
};
struct LibraryScope {
    Library original = std::move(g_lib);
    LibraryScope() { g_lib = Library(); }
    ~LibraryScope() { g_lib = std::move(original); }
};
}

void TestSortingProperties() {
    testlog::Batch batch;
    struct Owned { unsigned key, serial; std::unique_ptr<std::string> text; };
    Random random;
    testlog::Cases owning, records, albumKeys;
    for (unsigned trial = 0; trial < 120; ++trial) {
        const size_t size = trial < 3 ? trial : random.Next(180);
        std::vector<Owned> actual;
        std::vector<std::pair<unsigned, unsigned>> expected;
        for (unsigned i = 0; i < size; ++i) {
            unsigned key = random.Next(11);
            actual.push_back({key, i, std::make_unique<std::string>(300, (char)('a' + i % 26))});
            expected.emplace_back(key, i);
        }
        bool descending = (trial & 1) != 0;
        std::stable_sort(expected.begin(), expected.end(), [&](auto a, auto b) {
            return descending ? a.first > b.first : a.first < b.first;
        });
        SortObjects(actual.begin(), actual.end(), [&](const Owned& a, const Owned& b) {
            return descending ? a.key > b.key : a.key < b.key;
        });
        bool equal = actual.size() == expected.size();
        for (size_t i = 0; i < size; ++i)
            equal &= actual[i].key == expected[i].first && actual[i].serial == expected[i].second && actual[i].text &&
                *actual[i].text == std::string(300, (char)('a' + actual[i].serial % 26));
        const std::wstring name = L"case " + std::to_wstring(trial) + L" size " + std::to_wstring(size);
        owning.Add(equal, name + (descending ? L" descending" : L""));
        std::vector<unsigned> numbers(size), reference;
        for (auto& number : numbers) number = random.Next(9) ? random.Next(31) : UINT32_MAX;  // the largest key too
        reference = numbers;
        std::sort(reference.begin(), reference.end());
        SortRecords(numbers.begin(), numbers.end());
        records.Add(numbers == reference, name);
        AlbumId a{random.Next(3), random.Next(5), trial % 5 ? random.Next(UINT32_MAX) : UINT32_MAX};
        AlbumId b{random.Next(3), random.Next(5), random.Next(UINT32_MAX)};
        if (trial % 7 == 0) b = a;
        const auto fieldsA = std::tie(a.artist, a.album, a.date), fieldsB = std::tie(b.artist, b.album, b.date);
        albumKeys.Add((a <=> b) == (fieldsA <=> fieldsB) && (a < b) == (fieldsA < fieldsB) &&
                      (a == b) == (fieldsA == fieldsB), name);
    }
    batch.Next(L"seeded sorting primitives match their references");
    Check(owning.Passed(), L"owning stable sort matches the reference and retains payloads in 120 seeded cases: seed=%u%ls",
        TestSeed(), owning.failed.c_str());
    Check(records.Passed(), L"record sort preserves all values in 120 seeded cases: seed=%u%ls", TestSeed(), records.failed.c_str());
    Check(albumKeys.Passed(), L"album keys preserve tuple ordering and equality in 120 seeded cases: seed=%u%ls",
          TestSeed(), albumKeys.failed.c_str());
    batch.Next(L"nested comparators keep their context and partial sorts leave neighbours alone");
    std::vector<std::wstring> words{L"sentinel-first", L"c", L"a", L"b", L"sentinel-last"};
    bool nested = false;
    SortObjects(words.begin() + 1, words.end() - 1, [&](const auto& a, const auto& b) {
        if (!nested) {
            std::vector<int> inner{3, 1, 2};
            SortRecords(inner.begin(), inner.end());
            nested = inner == std::vector<int>{1, 2, 3};
        }
        return a < b;
    });
    Check(nested && words == std::vector<std::wstring>{L"sentinel-first", L"a", L"b", L"c", L"sentinel-last"},
        L"nested comparators keep their context and partial sorts leave surrounding objects untouched");

    batch.Next(L"string ranks preserve natural Unicode order, empty-last values, repeats and large tags");
    LibraryScope scope;
    std::vector<StringPool::Handle> handles{0};
    for (unsigned i = 0; i < 400; ++i) {
        const std::wstring prefix = i % 3 == 0 ? L"雪 " : i % 3 == 1 ? L"Björk " : L"Album ";
        handles.push_back(g_lib.InternW(prefix + std::to_wstring(i)));
        if (i % 5 == 0) handles.push_back(handles.back());
    }
    handles.push_back(g_lib.Intern(std::string(18000, 'x')));
    app::StringRanks ranks(handles);
    bool natural = ranks(0) < UINT32_MAX && ranks(g_lib.Intern("absent")) == UINT32_MAX;
    for (auto a : handles) for (auto b : handles) {
        const auto sa = g_lib.Str(a), sb = g_lib.Str(b);
        int comparison = sa.empty() != sb.empty() ? (sa.empty() ? 1 : -1) : StrCmpLogicalW(sa.c_str(), sb.c_str());
        natural &= comparison < 0 ? ranks(a) < ranks(b) : comparison > 0 ? ranks(a) > ranks(b) : true;
    }
    Check(natural, L"string ranks preserve natural Unicode order, empty-last values, repeated handles and large tags");

    for (unsigned i = 0; i < 8; ++i) {
        auto id = g_lib.Add(L"C:\\Album shuffle\\" + std::to_wstring(i >= 5 ? i / 2 : 0) + L"\\" + std::to_wstring(i) + L".flac");
        auto& t = g_lib[id];
        t.artist = g_lib.Intern(i == 2 ? "Guest" : "Artist");
        t.albumArtist = g_lib.Intern(i == 4 ? "Other artist" : "Various artists");
        t.album = g_lib.Intern("Shared title");
        t.date = g_lib.Intern(i == 3 ? "2025" : "2026");
        t.disc = i == 0 ? 2 : 1;
        t.trackNo = i == 2 || i == 6 ? 2 : 1;
        if (i >= 5) t.album = t.albumArtist = t.artist = t.date = 0;
    }
    batch.Next(L"album shuffle keeps compilations, dates, artists, discs, folders and duplicate slots intact");
    const std::vector<TrackId> items{0, 4, 2, 3, 1, 2, 5, 7, 6};
    const std::vector<std::vector<uint32_t>> albums{{4, 2, 5, 0}, {3}, {1}, {6}, {7, 8}};
    testlog::Cases albumShuffle;
    std::mt19937 rng(TestSeed());
    std::vector<uint32_t> initial;
    bool varied = false;
    for (unsigned trial = 0; trial < 40; ++trial) {
        int current = (int)(trial % 10) - 1;
        std::vector<uint32_t> order;
        ShuffleAlbums(order, items, rng, current);
        bool valid = order.size() == items.size();
        std::vector<bool> seen(albums.size());
        for (size_t at = 0; valid && at < order.size();) {
            size_t album = 0;
            while (album < albums.size() && albums[album].front() != order[at]) ++album;
            valid = album < albums.size() && !seen[album];
            if (!valid) break;
            const auto& expected = albums[album];
            valid = at + expected.size() <= order.size() && std::equal(expected.begin(), expected.end(), order.begin() + at);
            if (at == 0 && current >= 0)
                valid &= std::find(expected.begin(), expected.end(), (uint32_t)current) != expected.end();
            seen[album] = true;
            at += expected.size();
        }
        albumShuffle.Add(valid, L"seeded pass " + std::to_wstring(trial));
        if (current < 0) {
            if (initial.empty()) initial = order;
            else varied |= initial != order;
        }
    }
    std::vector<uint32_t> empty{99};
    ShuffleAlbums(empty, {}, rng, -1);
    albumShuffle.Add(varied && empty.empty(), L"varied album orders and empty playlist");
    Check(albumShuffle.Passed(), L"album shuffle keeps compilations, dates, artists, discs, folders and duplicate slots intact%ls",
          albumShuffle.failed.c_str());

    // Track shuffle keeps classical WORK movements together in movement order.
    g_lib = Library{};
    std::vector<TrackId> workItems;
    for (int i = 0; i < 6; ++i) {
        TrackId id = g_lib.Add(L"C:\\Classical\\track" + std::to_wstring(i) + L".flac");
        TagData td;
        td.codec = Codec::FLAC;
        td.album = "Beethoven Symphonies";
        td.albumArtist = "Berliner Philharmoniker";
        if (i < 3) {
            td.work = "Symphony No. 5";
            td.movement = "Mvt " + std::to_string(3 - i);
            td.movementNo = (uint32_t)(3 - i);  // intentionally reverse order in playlist
            td.movementTotal = 3;
            td.track = (uint32_t)(3 - i);
        } else {
            td.title = "Standalone " + std::to_string(i);
            td.artist = "Daft Punk feat. Pharrell Williams";
            td.credits.push_back({"Producer", "Pharrell Williams"});
        }
        g_lib.ApplyTags(id, td);
        workItems.push_back(id);
    }
    bool workKeptTogether = true;
    for (int trial = 0; trial < 20; ++trial) {
        std::vector<uint32_t> order;
        ShuffleTracks(order, workItems, rng, -1);
        if (order.size() != workItems.size()) { workKeptTogether = false; break; }
        auto pos2 = std::find(order.begin(), order.end(), 2u);  // Mvt 1
        auto pos1 = std::find(order.begin(), order.end(), 1u);  // Mvt 2
        auto pos0 = std::find(order.begin(), order.end(), 0u);  // Mvt 3
        if (pos2 == order.end() || pos1 != pos2 + 1 || pos0 != pos1 + 1) {
            workKeptTogether = false;
            break;
        }
    }
    // Starting mid-work (at Mvt 1 = index 2) puts Mvt 2 (1) and Mvt 3 (0) immediately next.
    std::vector<uint32_t> midOrder;
    ShuffleTracks(midOrder, workItems, rng, 2);
    workKeptTogether &= midOrder.size() == 5 && midOrder[0] == 1 && midOrder[1] == 0;
    Check(workKeptTogether, L"track shuffle keeps classical work movements together in movement order");

    // person: query matches album artist, featured artist, and producer credits without altering AlbumArtist.
    Check(MatchesTrack(g_lib, workItems[3], FilterWords(L"person:\"Pharrell Williams\"")) &&
              MatchesTrack(g_lib, workItems[3], FilterWords(L"person:\"Daft Punk\"")) &&
              !MatchesTrack(g_lib, workItems[0], FilterWords(L"person:\"Pharrell Williams\"")) &&
              g_lib.View(g_lib[workItems[3]].albumArtist) == "Berliner Philharmoniker",
          L"person: search matches featured artists and producer credits without altering AlbumArtist");
}

void TestSearchProperties() {
    testlog::Batch batch(L"cached search matches independent lookup and notices edits");
    Random random;
    Library library;
    const char* vocabulary[] = {"Quiet", "LOUD", "Björk", "雪", "Two Words", "Live 2026", "", "café"};
    for (unsigned i = 0; i < 160; ++i) {
        TrackId id = library.Add(L"C:\\Seeded search\\" + std::to_wstring(i) + L".flac");
        TagData tags;
        tags.title = vocabulary[random.Next(8)]; tags.artist = vocabulary[random.Next(8)];
        tags.album = vocabulary[random.Next(8)]; tags.comment = vocabulary[random.Next(8)];
        tags.genre = vocabulary[random.Next(8)]; tags.codec = Codec::FLAC;
        library.ApplyTags(id, tags);
    }
    const wchar_t* queries[] = {L"", L"quiet", L"LOUD", L"BJÖRK", L"雪", L"\"Two Words\"", L"2026", L"café",
        L"flac", L"seeded", L"quiet loud", L"absent-value", L"\"Live 2026\" 雪", L"quiet\u2003LOUD"};
    testlog::Cases cases;
    for (unsigned trial = 0; trial < 60; ++trial) {
        const wchar_t* query = queries[random.Next((uint32_t)std::size(queries))];
        auto words = FilterWords(query);
        TrackMatcher matcher(library, words);
        bool same = true;
        for (unsigned i = 0; i < 240; ++i) {
            TrackId id = random.Next((uint32_t)library.Count());
            same &= matcher.Matches(id) == ReferenceSearch(library, id, words);
        }
        cases.Add(same, L"case " + std::to_wstring(trial) + L" '" + query + L"'");
    }
    Check(cases.Passed(), L"cached search equals independent field lookup after reordered/repeated tracks in 60 seeded "
        L"cases: seed=%u%ls", TestSeed(), cases.failed.c_str());
    const std::vector<std::wstring> replacement{L"replaced"};
    TrackMatcher matcher(library, replacement);
    bool absent = !matcher.Matches(0);
    TagData tags; tags.title = "Replaced";
    library.ApplyTags(0, tags);
    Check(absent && matcher.Matches(0), L"cached search notices metadata edited on an already visited track");
}

void TestPlaylistFiles(const std::wstring& scratch) {
    testlog::Batch batch;
    LibraryScope restore;
    TrackId a = g_lib.Add(scratch + L"\\雪 and spaces.flac"), b = g_lib.Add(scratch + L"\\second.mp3");
    TagData tags; tags.title = "Title\n#not another entry"; tags.artist = "Björk\r\nArtist"; tags.duration = 2;
    g_lib.ApplyTags(a, tags);
    Playlist playlist{L"Mixed", {a, b, a}};
    const auto file = scratch + L"\\export.m3u8";
    batch.Next(L"M3U export and import preserve order, duplicates and Unicode");
    Check(ExportM3U(file, playlist), L"Unicode playlist with duplicate occurrences exports successfully");
    std::vector<std::wstring> paths{L"existing"};
    Check(ImportM3U(file, paths) && paths == std::vector<std::wstring>{L"existing", g_lib.Path(a), g_lib.Path(b), g_lib.Path(a)},
        L"M3U round trip preserves order, duplicates and Unicode; metadata cannot insert entries");
    batch.Next(L"failed playlist replacement preserves bytes, cleans temp and recovers after unlock");
    const std::string original = ReadTestBytes(file);
    playlist.items.push_back(kInvalidTrack);
    Check(!ExportM3U(file, playlist) && ReadTestBytes(file) == original,
        L"export with an invalid track leaves the prior playlist byte-identical");
    playlist.items.pop_back();
    HANDLE locked = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    Check(locked != INVALID_HANDLE_VALUE && !ExportM3U(file, playlist) && ReadTestBytes(file) == original,
        L"a locked playlist refuses replacement and retains every original byte");
    if (locked != INVALID_HANDLE_VALUE) CloseHandle(locked);
    WIN32_FIND_DATAW found{};
    HANDLE temporary = FindFirstFileW((file + L".tmp.*").c_str(), &found);
    Check(temporary == INVALID_HANDLE_VALUE, L"failed playlist replacement cleans its temporary output");
    if (temporary != INVALID_HANDLE_VALUE) FindClose(temporary);
    Check(ExportM3U(file, playlist), L"playlist export succeeds after the lock is released");
    batch.Next(L"captured, relative and malformed playlist imports keep faithful results");
    std::vector<M3UExportEntry> snapshot;
    Playlist changed = playlist;
    const auto captured = scratch + L"\\captured.m3u8";
    bool saved = CaptureM3U(changed, snapshot);
    changed.items.clear();
    paths.clear();
    Check(saved && ExportM3U(captured, snapshot) && ImportM3U(captured, paths) &&
          paths == std::vector<std::wstring>{g_lib.Path(a), g_lib.Path(b), g_lib.Path(a)},
          L"a captured playlist export keeps its original order and duplicates when the playlist changes");

    const auto relative = scratch + L"\\relative.m3u8";
    const std::string localUrl = "file:///" + ToUtf8(g_lib.Path(a));
    Ready(WriteTestBytes(relative, "#EXTM3U\r\n \"second.mp3\" \r\nhttps://example.invalid/song.mp3\n" + localUrl + "\n"),
        L"relative path and file URL fixture is written");
    paths.clear();
    Check(ImportM3U(relative, paths) && paths == std::vector<std::wstring>{g_lib.Path(b), g_lib.Path(a)},
        L"playlist-relative paths and file URLs resolve locally while network entries are ignored");
    paths = {L"sentinel"};
    Check(WriteTestBytes(relative, "second.mp3\n" + std::string("bad\0name.flac", 13)) &&
        !ImportM3U(relative, paths) && paths == std::vector<std::wstring>{L"sentinel"},
        L"invalid input after a valid entry never appends partial import results");

    batch.Next(L"PLS playlists export and import in entry order");
    const auto pls = scratch + L"\\mixed.pls";
    paths.clear();
    Check(ExportM3U(pls, playlist) && ImportM3U(pls, paths) &&
          paths == std::vector<std::wstring>{g_lib.Path(a), g_lib.Path(b), g_lib.Path(a)},
          L"a PLS round trip keeps order, duplicates and Unicode");
    const std::string text = ReadTestBytes(pls);
    Check(text.starts_with("[playlist]\n") && text.find("Length1=2\n") != std::string::npos &&
          text.find("NumberOfEntries=3\nVersion=2\n") != std::string::npos,
          L"PLS output has the section header, lengths, entry count and version");
    Check(text.find("Length2=-1\n") != std::string::npos && ReadTestBytes(file).find("#EXTINF:-1,") != std::string::npos,
          L"a track of unknown length is written as -1, not as an empty track");
    Ready(WriteTestBytes(pls, "[playlist]\r\nFile2=" + localUrl + "\r\nTitle2=ignored\r\nfile1 = second.mp3\r\n"
                         "File3=https://example.invalid/stream\r\nNumberOfEntries=3\r\n"), L"out-of-order PLS fixture is written");
    paths.clear();
    Check(ImportM3U(pls, paths) && paths == std::vector<std::wstring>{g_lib.Path(b), g_lib.Path(a)},
          L"PLS entries play in number order, keys ignore case and streams are skipped");
}

// Playlist undo restores whole states, follows duplicate occurrences and bounds its history.
void TestPlaylistUndo() {
    testlog::Batch batch;
    batch.Next(L"undo and redo restore exact playlist states");
    Playlist pl{L"Undo", {1, 2, 3, 2}};
    Check(!RecordPlaylistEdit(pl, pl.items, L"select"), L"a change that leaves the items alone is not recorded");
    std::vector<TrackId> before = pl.items;
    pl.items = {2, 3};
    Check(RecordPlaylistEdit(pl, before, L"remove"), L"a removal is recorded");
    std::vector<uint32_t> mapping;
    Check(UndoPlaylistEdit(pl, mapping) && pl.items == std::vector<TrackId>{1, 2, 3, 2} &&
          mapping == std::vector<uint32_t>{1, 2}, L"undo restores the removed items and maps survivors by occurrence");
    Check(RedoPlaylistEdit(pl, mapping) && pl.items == std::vector<TrackId>{2, 3} &&
          mapping == std::vector<uint32_t>{UINT32_MAX, 0, 1, UINT32_MAX},
          L"redo repeats the removal, and the removed occurrences map nowhere");
    Check(!RedoPlaylistEdit(pl, mapping) && pl.history.undo.size() == 1 && pl.history.undo.back().what == L"remove",
          L"there is nothing further to redo and the undo names the change");
    Check(UndoPlaylistEdit(pl, mapping) && pl.history.redo.size() == 1, L"undo again offers a redo");
    before = pl.items;
    pl.items.push_back(9);
    RecordPlaylistEdit(pl, before, L"add");
    Check(pl.history.redo.empty(), L"a new change drops the redo");
    batch.Next(L"duplicate occurrences and history limits");
    Check(OccurrenceMapping({5, 6, 5}, {5, 5, 6}) == std::vector<uint32_t>{0, 2, 1},
          L"repeated tracks keep their order among themselves");
    {
        // Against the straightforward rule: the n-th occurrence pairs with the n-th occurrence.
        std::mt19937 rng(11);
        bool same = OccurrenceMapping({}, {}).empty() && OccurrenceMapping({4}, {}) == std::vector<uint32_t>{UINT32_MAX};
        for (int round = 0; round < 40 && same; ++round) {
            std::vector<TrackId> from(rng() % 300), to;
            for (auto& id : from) id = rng() % 40 == 0 ? kInvalidTrack - 1 : rng() % 60;
            to = from;
            std::shuffle(to.begin(), to.end(), rng);
            to.resize(to.size() - rng() % (to.size() + 1) / 2);
            for (int extra = rng() % 20; extra > 0; --extra) to.push_back(rng() % 80);
            std::vector<uint32_t> expected(from.size(), UINT32_MAX);
            std::vector<bool> used(to.size());
            for (size_t i = 0; i < from.size(); ++i)
                for (size_t j = 0; j < to.size(); ++j)
                    if (!used[j] && to[j] == from[i]) {
                        expected[i] = (uint32_t)j;
                        used[j] = true;
                        break;
                    }
            same &= OccurrenceMapping(from, to) == expected;
        }
        Check(same, L"occurrence mapping matches pairing each occurrence in turn, for shuffled, cut and extended lists");
    }
    Playlist many{L"Many", {0}};
    for (TrackId i = 1; i <= kPlaylistUndoLevels + 5; ++i) {
        before = many.items;
        many.items.push_back(i);
        RecordPlaylistEdit(many, before, L"add");
    }
    Check(many.history.undo.size() == kPlaylistUndoLevels && many.history.undo.front().items.size() == 6,
          L"the oldest states go once the history holds its maximum number of steps");
}

// Disc art is found beside the music, in its Artwork folder, or for a per-disc folder above it.
void TestDiscArt(const std::wstring& scratch) {
    testlog::Batch batch;
    batch.Next(L"disc art beside the music, by disc number and in the album above");
    const std::wstring album = scratch + L"\\discs", disc2 = album + L"\\CD2";
    for (const auto& dir : {album, album + L"\\Artwork", disc2}) CreateDirectoryW(dir.c_str(), nullptr);
    const std::wstring one = album + L"\\01.flac", two = disc2 + L"\\01.flac";
    Check(FindDiscArt(one, 1, 1).empty(), L"an album without disc art has none");
    Ready(WriteTestBytes(album + L"\\Artwork\\CD.PNG", "png") && WriteTestBytes(album + L"\\Artwork\\cd2.png", "png") &&
          WriteTestBytes(album + L"\\vinyl.png", "png"), L"disc art fixtures are written");
    Check(FindDiscArt(one, 1, 1) == album + L"\\vinyl.png", L"the album's own folder comes before its Artwork folder");
    Check(FindDiscArt(two, 2, 2) == album + L"\\Artwork\\cd2.png",
          L"a per-disc folder finds its numbered disc in the album's Artwork folder");
    Check(FindDiscArt(two, 1, 2) == album + L"\\Artwork\\CD.PNG", L"names match without case and keep their spelling");
    Check(DiscCoverSide(100) == 82 && DiscCoverSide(30) == 0, L"small covers show no disc");
}

// An imported folder that no library folder covers is remembered once, so Library > Watch imported
// folders can offer to keep it up to date; one inside a library folder is already watched.
void TestImportedFolders(const std::wstring& scratch) {
    const auto folders = app::g.libraryFolders, imported = app::g.importedFolders;
    app::g.libraryFolders = {scratch + L"\\watched"};
    app::g.importedFolders.clear();
    const bool covered = !app::NoteUnwatchedFolders({scratch + L"\\watched\\Album", scratch + L"\\watched"});
    const bool noted = app::NoteUnwatchedFolders({scratch + L"\\new\\", scratch + L"\\NEW"});
    Check(covered && noted && app::g.importedFolders == std::vector<std::wstring>{scratch + L"\\new"},
          L"imported folders outside the library folders are offered for watching, once each");
    app::g.libraryFolders = folders;
    app::g.importedFolders = imported;
}

void TestLibraryWorkflow(const std::wstring& scratch) {
    testlog::Batch batch;
    LibraryScope restore;
    {
        // Library > Remove recent additions: the 24-hour window lists by date added, and removing a
        // track leaves its file and the other tracks alone. Its own library, so later counts hold.
        LibraryScope isolated;
        TrackId fresh = g_lib.Add(scratch + L"\\recent-new.flac"), old = g_lib.Add(scratch + L"\\recent-old.flac");
        g_lib[fresh].flags |= Track::kInLibrary; g_lib[fresh].added = UnixNow();
        g_lib[old].flags |= Track::kInLibrary; g_lib[old].added = UnixNow() - 3 * 86400;
        auto recent = TracksAddedSince(UnixNow() - 86400);
        bool listed = std::find(recent.begin(), recent.end(), fresh) != recent.end() &&
                      std::find(recent.begin(), recent.end(), old) == recent.end();
        ExcludeTracks({fresh});
        bool removed = (g_lib[fresh].flags & Track::kExcluded) && !(g_lib[fresh].flags & Track::kInLibrary) &&
                       (g_lib[old].flags & Track::kInLibrary);
        testlog::Check(listed && removed, L"LIBRARY recent additions list only the last 24 hours, and removal keeps other tracks");
        ExcludeTracks({old});
    }
    const std::wstring db = scratch + L"\\workflow.cdb", exported = scratch + L"\\favorites.m3u8";
    // An unreferenced track forces the save to compact IDs. Comparisons below use paths.
    g_lib.Add(scratch + L"\\not-retained.flac");
    std::vector<std::wstring> expected;
    std::vector<TrackId> ids;
    for (unsigned i = 0; i < 12; ++i) {
        TrackId id = g_lib.Add(scratch + L"\\曲 " + std::to_wstring(i) + L".flac");
        TagData tags; tags.title = "Song " + std::to_string(i); tags.artist = "Workflow Artist";
        tags.album = "Workflow Album"; tags.codec = Codec::FLAC; tags.duration = 90 + i;
        g_lib.ApplyTags(id, tags);
        g_lib[id].flags |= Track::kInLibrary; g_lib[id].rating = i % 2 ? 100 : 40; g_lib[id].playCount = i;
        ids.push_back(id);
        if (i % 2) expected.push_back(g_lib.Path(id));
    }
    AutoPlaylist favorites; favorites.root.rules.push_back({RuleField::Rating, RuleOp::AtLeast, "4", {}});
    std::vector<TrackId> before;
    EvaluateAutoPlaylist(favorites, before, TestSeed());
    std::vector<Playlist> playlists{{L"Library", {}, PlaylistKind::Library}, {L"Duplicates", {ids[5], ids[1], ids[5]}},
        {L"Favorites", {}, PlaylistKind::Auto}};
    playlists[2].rules = SerializeAutoPlaylist(favorites);
    playlists[1].position.selected = {2}; playlists[1].position.focus = 2;
    batch.Next(L"library saves rated tracks, duplicate occurrences and automatic rules together");
#ifdef CORDINAL_NO_LITEEXTRAS
    Check(SaveLibrary(db, playlists), L"rated library and static duplicate occurrences save together");
#else
    Check(before.size() == expected.size() && SaveLibrary(db, playlists),
        L"rated library, static duplicate occurrences and automatic rules save together");
#endif
    g_lib = Library(); playlists.clear();
    if (!LoadLibrary(db, playlists) || playlists.size() != 3) {
        Check(false, L"saved workflow reopens all three playlists"); return;
    }
    batch.Next(L"track-ID compaction preserves automatic results, occurrences and selection");
#ifndef CORDINAL_NO_LITEEXTRAS
    AutoPlaylist loaded;
    bool parsed = ParseAutoPlaylist(playlists[2].rules, loaded);
    std::vector<TrackId> after;
    EvaluateAutoPlaylist(loaded, after, TestSeed());
    std::vector<std::wstring> actual;
    for (TrackId id : after) actual.push_back(g_lib.Path(id));
    Check(parsed && actual == expected && g_lib.Count() == 12,
        L"saved automatic rules still select the same paths after track-ID compaction");
#else
    Check(g_lib.Count() == 12, L"track-ID compaction preserves all 12 tracks");
#endif
    Check(playlists[1].items.size() == 3 && playlists[1].items[0] == playlists[1].items[2] &&
        g_lib.Path(playlists[1].items[1]) == scratch + L"\\曲 1.flac" &&
        playlists[1].position.selected == std::vector<TrackId>{2} && playlists[1].position.focus == 2,
        L"duplicate occurrence selection survives compaction and reopening");
    batch.Next(L"rating edits rebuild automatic results and export only the current matches");
    TrackId edited = g_lib.Find(expected.front());
    g_lib[edited].rating = 0; g_lib[edited].playCount += 9; g_lib.Touch();
#ifndef CORDINAL_NO_LITEEXTRAS
    EvaluateAutoPlaylist(loaded, after, TestSeed());
    Playlist exportList{L"Favorites", after};
    std::vector<std::wstring> imported;
    Check(after.size() + 1 == expected.size() && ExportM3U(exported, exportList) && ImportM3U(exported, imported) &&
        imported.size() == after.size() && std::find(imported.begin(), imported.end(), expected.front()) == imported.end(),
        L"rating edits rebuild automatic results and export only the current matching tracks");
#else
    (void)exported;
#endif
    batch.Next(L"rating and listening edits survive a second close and reopen");
    Check(SaveLibrary(db, playlists), L"edited workflow saves a second time");
    g_lib = Library(); playlists.clear();
    bool reopened = LoadLibrary(db, playlists);
    edited = g_lib.Find(expected.front());
    Check(reopened && g_lib.Contains(edited) && g_lib[edited].rating == 0 && g_lib[edited].playCount == 10,
        L"rating and listening edits survive a second close and reopen");
}
