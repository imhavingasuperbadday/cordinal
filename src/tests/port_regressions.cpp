// Regression coverage for improvements recovered from the Waveforge-updated working tree.
// Called from selftest.cpp: TestPortedStorage guards storage/playlist robustness, TestPortedUi
// guards tab, playback and background-job behaviour. Every check runs in a testlog group and writes
// only scratch files, under a hidden window, so no user state is touched.
#include "app.h"
#include "metadata_fetch.h"
#include "playlog.h"
#include "selftest_common.h"
#include "testlog.h"

#include <limits>
#include <stdexcept>

namespace {

// Writes raw bytes to a scratch file (CREATE_ALWAYS), for building fixtures in place.
bool WriteBytes(const std::wstring& path, const std::string& bytes) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    bool ok = WriteFile(file, bytes.data(), (DWORD)bytes.size(), &written, nullptr) && written == bytes.size();
    CloseHandle(file);
    return ok;
}

// Pumps the message queue until `done` returns true or 10 s elapse, so worker threads that post
// messages can make progress while the test waits.
bool PumpUntil(const std::function<bool()>& done) {
    ULONGLONG start = GetTickCount64();
    do {
        MSG message;
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (done()) return true;
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 10, QS_ALLINPUT);
    } while (GetTickCount64() - start < 10000);
    return false;
}

}

// Storage and playlist protections: string-pool bounds/aliases, metadata clamping, CORDINAL3 and
// legacy playlist import, M3U encoding, saved per-tab view state, and title-format nesting.
void TestPortedStorage(const std::wstring& directory) {
    testlog::Group group(L"recovered storage and playlist protections");
    testlog::Batch batch;
    Library previous = std::move(g_lib);
    g_lib = Library();
#ifndef CORDINAL_NO_LITEEXTRAS
    {
        TrackId id=g_lib.Add(L"C:\\Search\\Música\\Track.flac");
        TagData tags;
        tags.title="Quiet Track"; tags.artist="Björk"; tags.album="Live 2026";
        tags.genre="Rock"; tags.comment="東京"; tags.codec=Codec::FLAC;
        g_lib.ApplyTags(id,tags);
        testlog::Cases years;
        for (auto [date, positive] : {std::pair{"9999999999999999999", true},
                                     std::pair{"-9999999999999999999", false},
                                     std::pair{"2026-10-25", true}}) {
            tags.date = date;
            g_lib.ApplyTags(id, tags);
            Rule rule{RuleField::Year, positive ? RuleOp::AtLeast : RuleOp::AtMost, positive ? "2026" : "0"};
            years.Add(RuleMatches(rule, id), FromUtf8(date));
        }
        batch.Next(L"numeric year prefixes retain their sign and ordering when tags exceed 64 bits");
        Check(years.Passed(), L"numeric year prefixes retain their sign and ordering when tags exceed 64 bits%ls",
              years.failed.c_str());
        tags.date.clear();
        g_lib.ApplyTags(id, tags);
        g_lib=Library();
    }
#endif
    StringPool pool;
    std::string longText(20000, 'a');
    auto first = pool.Intern(longText);
    auto borrowed = pool.Get(first);
    for (int i = 0; i < 100; ++i) pool.Intern(longText + std::to_string(i));
    batch.Next(L"the string pool keeps large views valid, rejects invalid handles, deduplicates interning and "
               L"bounds sizes");
    Check(borrowed == longText && pool.Get(first) == longText, L"large pooled string views survive later insertions");
    Check(pool.Get(UINT32_MAX).empty() && pool.Get(0x7FFFFFFF).empty(), L"invalid pool handles are rejected");
    StringPool compactPool;
    for (int i = 0; i < 47; ++i) compactPool.Intern(std::to_string(i));
    size_t bytes = compactPool.Bytes();
    compactPool.Intern("0");
    Check(compactPool.Bytes() == bytes, L"duplicate interning does not grow the string hash table");
    bool bounded = false;
    try { pool.Intern(std::string((1u << 20) + 1, 'x')); }
    catch (const std::length_error&) { bounded = true; }
    Check(bounded, L"library string sizes are bounded");
    std::wstring path = directory + L"\\Case-Test.flac";
    batch.Next(L"case and extended-path aliases share one track, and failed or invalid lookups allocate nothing");
    TrackId id = g_lib.Add(path);
    Check(g_lib.Add(directory + L"\\case-test.FLAC") == id && g_lib.Find(L"\\\\?\\" + path) == id,
          L"case and extended-path aliases share one track");
    size_t strings = g_lib.StringCount();
    Check(g_lib.Find(directory + L"\\absent.flac") == kInvalidTrack && g_lib.StringCount() == strings,
          L"unsuccessful path lookups allocate no strings");
    Check(g_lib.Add(L"") == kInvalidTrack && g_lib.Add(L"bad\npath.flac") == kInvalidTrack &&
          g_lib.Path(UINT32_MAX).empty(), L"invalid paths and track lookups fail safely");
    batch.Next(L"metadata text, duration and gain conversions are bounded and never replace measured ReplayGain");
    TagData tags;
    tags.title = std::string(70000, 't');
    tags.duration = NAN;
    tags.rgTrackGain = 1e30f;
    g_lib.ApplyTags(id, tags);
    Check(g_lib.View(g_lib[id].title).size() == 65536 && !g_lib[id].durationMs && g_lib[id].rgTrackGain == 32000,
          L"metadata text, duration and gain conversions are bounded");
    g_lib[id].flags |= Track::kRgScanned;
    g_lib[id].rgTrackGain = -650;
    tags.rgTrackGain = 3;
    g_lib.ApplyTags(id, tags);
    Check(g_lib[id].rgTrackGain == -650, L"late metadata cannot replace measured ReplayGain");
    batch.Next(L"search phrases, playlist names and name uniqueness follow their sanitizing and bounding rules");
    Check(FilterWords(L"\"Test artist\"\u2003album") == std::vector<std::wstring>{L"Test artist", L"album"},
          L"search supports phrases and Unicode whitespace");
    Check(CleanPlaylistName(L"  A\nB  ") == L"A B" && CleanPlaylistName(std::wstring(200, L'a')).size() == 128,
          L"playlist names are trimmed, sanitized and bounded");
    std::vector<Playlist> lists{{L"Mix", {id}}};
    Check(::UniquePlaylistName(lists, L"mix") == L"mix (2)", L"playlist names are unique without regard to case");
    std::wstring cache = directory + L"\\recovered-v3.wfl";
    std::string escapedPath;
    for (char c : ToUtf8(path)) { if (c == '\\') escapedPath += '\\'; escapedPath += c; }
    std::string fields = "\tArtist\tImported\tAlbum\tArtist\t2026\tGenre\t1\t3\t7\t900\t48000\t2\t90000\t-650\t20000\t-700\t20000\n";
    std::string record = "T\t" + ToUtf8(path) + fields;
    batch.Next(L"playlist caches import their cached tracks, duplicate occurrences and saved views, or leave "
               L"state alone");
    Check(WriteBytes(cache, "CORDINAL3\nT\t" + escapedPath + fields + "P\tRecovered\nI\t0\nI\t0\nV\tImported\t6\t0\t1\t1\nS\t1\n") &&
          LoadPlaylists(cache, lists) && lists.size() == 1 && lists[0].items.size() == 2 &&
          g_lib.Path(lists[0].items[0]) == path &&
          lists[0].position.selected == std::vector<TrackId>{1} && lists[0].position.search == L"Imported" &&
          lists[0].sortColumn == 6, L"CORDINAL3 imports cached tracks, duplicate occurrences and saved views");
    size_t count = g_lib.Count();
    Check(WriteBytes(cache, "CORDINAL3\nP\tBroken\nI\t99\n") && !LoadPlaylists(cache, lists) &&
          lists[0].name == L"Recovered" && g_lib.Count() == count, L"bad cache references leave live state untouched");
    batch.Next(L"legacy and UTF-16 playlist imports stay readable and atomic, and reject malformed text");
    bool legacy = true;
    for (const char* header : {"CORDINAL1", "CORDINAL2", "WAVEFORGE1", "WAVEFORGE2"})
        legacy &= WriteBytes(cache, std::string(header) + "\nP\tLegacy\n" + record) && LoadPlaylists(cache, lists) &&
                  lists[0].items.size() == 1;
    Check(legacy, L"legacy CORDINAL1/2 and WAVEFORGE1/2 playlists remain readable");
    std::wstring m3u = directory + L"\\unicode.m3u8";
    bool spansWindows = true, atomicImports = true;
    for (bool bigEndian : {false, true}) {
        std::wstring text = L"#" + std::wstring(40000, L'x') + L"\n\"" + path + L"\"\n";
        std::string encoded = bigEndian ? "\xFE\xFF" : "\xFF\xFE";
        for (wchar_t c : text) {
            encoded += (char)(bigEndian ? c >> 8 : c & 255);
            encoded += (char)(bigEndian ? c & 255 : c >> 8);
        }
        std::vector<std::wstring> paths;
        spansWindows &= WriteBytes(m3u, encoded) && ImportM3U(m3u, paths) && paths == std::vector<std::wstring>{path};
        encoded += '\0';
        paths = {L"sentinel"};
        atomicImports &= WriteBytes(m3u, encoded) && !ImportM3U(m3u, paths) && paths == std::vector<std::wstring>{L"sentinel"};
    }
    Check(spansWindows, L"UTF-16 LE and BE playlist lines span input windows");
    Check(atomicImports, L"truncated UTF-16 imports are atomic");
    std::vector<std::wstring> paths;
    Check(WriteBytes(m3u, "good.flac\n\xFF\n") && !ImportM3U(m3u, paths) && paths.empty(),
          L"M3U8 rejects malformed UTF-8 without partial results");
    lists = {{L"Saved view", {id, id}}};
    lists[0].sortColumn = 6;
    lists[0].sortAscending = false;
    lists[0].position.search = L"query";
    lists[0].position.selected = {1};
    lists[0].position.focus = lists[0].position.top = 1;
    std::wstring database = directory + L"\\recovered-views.cdb";
    std::vector<Playlist> restored;
    batch.Next(L"the native database preserves per-tab search, sort and duplicate selection");
    Check(SaveLibrary(database, lists) && LoadLibrary(database, restored) && restored.size() == 1 &&
          restored[0].sortColumn == 6 && !restored[0].sortAscending && restored[0].position.search == L"query" &&
          restored[0].position.selected == std::vector<TrackId>{1} && restored[0].position.focus == 1,
          L"native database preserves per-tab search, sort and duplicate selection");
    batch.Next(L"title-format nesting remains bounded");
    Check(FormatTitle(std::wstring(1000, L'[') + L"%title%", [](const auto&, auto&) { return false; }).size() <= 65536,
          L"title-format nesting remains bounded");
    TrackId sortA = g_lib.Add(directory + L"\\sort-a.flac"), sortB = g_lib.Add(directory + L"\\sort-b.flac"),
            sortC = g_lib.Add(directory + L"\\sort-c.flac");
    g_lib[sortA].durationMs = 3000;
    g_lib[sortB].durationMs = g_lib[sortC].durationMs = 1000;
    std::vector<TrackId> numericItems{sortA, sortB, sortC};
    std::vector<uint32_t> numericMapping;
    app::SortItems(numericItems, 6, true, &numericMapping);
    bool numericAscending = numericItems == std::vector<TrackId>{sortB, sortC, sortA} &&
                            numericMapping == std::vector<uint32_t>{2, 0, 1};
    app::SortItems(numericItems, 6, false, nullptr);
    batch.Next(L"numeric sorting preserves stable ties and maps every original occurrence in both directions");
    Check(numericAscending && numericItems == std::vector<TrackId>{sortA, sortB, sortC},
          L"numeric sorting preserves stable ties and maps every original occurrence in both directions");
    {
        // Descending album sort must keep tracks inside each album ascending by disc/track,
        // treat disc 0 as disc 1, put unnumbered tracks last, separate same-named albums by artist,
        // and format multi-disc track numbers as disc.track without duplicate "01" rows.
        auto makeTrack = [&](const wchar_t* name, const char* artist, const char* albumArtist, const char* album,
                             const char* date, uint8_t disc, uint16_t trackNo) {
            TrackId id = g_lib.Add(directory + L"\\" + name);
            Track& t = g_lib[id];
            if (artist) t.artist = g_lib.Intern(artist);
            if (albumArtist) t.albumArtist = g_lib.Intern(albumArtist);
            if (album) t.album = g_lib.Intern(album);
            if (date) t.date = g_lib.Intern(date);
            t.disc = disc;
            t.trackNo = trackNo;
            return id;
        };
        TrackId a1 = makeTrack(L"ord-a1.mp3", "Daft Punk", "Daft Punk", "ALIVE 2007", "", 0, 1);
        TrackId a2 = makeTrack(L"ord-a2.mp3", "Daft Punk", "Daft Punk", "ALIVE 2007", "2007", 1, 2);
        TrackId a12 = makeTrack(L"ord-a12.mp3", "Daft Punk", "Daft Punk", "ALIVE 2007", "2007-11-19", 1, 12);
        TrackId aUn = makeTrack(L"ord-aun.mp3", "Daft Punk", "Daft Punk", "ALIVE 2007", "", 1, 0);
        TrackId aD2 = makeTrack(L"ord-ad2.mp3", "Daft Punk", "Daft Punk", "ALIVE 2007", "", 2, 1);
        TrackId b1 = makeTrack(L"ord-b1.mp3", "Blue Oyster Cult", "Blue Oyster Cult", "Agents Of Fortune", "1976", 1, 1);
        TrackId b2 = makeTrack(L"ord-b2.mp3", "Blue Oyster Cult", "Blue Oyster Cult", "Agents Of Fortune", "1976", 1, 2);
        std::vector<TrackId> descAlbums{aD2, a12, aUn, b2, a2, a1, b1};
        app::SortItems(descAlbums, 4, false, nullptr);
        batch.Next(L"descending album sort keeps each album's tracks in ascending disc/track order");
        Check(descAlbums == std::vector<TrackId>{a1, a2, a12, aUn, aD2, b1, b2},
              L"descending album sort keeps each album's tracks in ascending disc/track order");
        std::vector<TrackId> libOrder{aD2, a12, aUn, b2, a2, a1, b1};
        app::SortLibraryOrder(libOrder);
        batch.Next(L"library order keeps mixed-date/mixed-disc albums contiguous and ordered");
        Check(libOrder == std::vector<TrackId>{b1, b2, a1, a2, a12, aUn, aD2},
              L"library order keeps mixed-date/mixed-disc albums contiguous and ordered");
        batch.Next(L"multi-disc track numbers disambiguate duplicate 01 rows");
        Check(FormatAlbumTrackNo(g_lib[a1], false) == L"01" &&
              FormatAlbumTrackNo(g_lib[a1], true) == L"1.01" &&
              FormatAlbumTrackNo(g_lib[aD2], true) == L"2.01",
              L"multi-disc track numbers disambiguate duplicate 01 rows");
    }
    DeleteFileW(cache.c_str());
    DeleteFileW(m3u.c_str());
    DeleteFileW(database.c_str());
    DeleteFileW((database + L".bak").c_str());
    g_lib = std::move(previous);
}

// Tabs, playback and background jobs: search debouncing, shuffle over duplicate occurrences,
// removing the playing track, tab reopen/duplicate/reorder, import destination tracking, scan
// scoping, and library compaction preserving every reference.
void TestPortedUi(const std::wstring& directory) {
    using namespace app;
    testlog::Group group(L"recovered tabs, playback and background jobs");
    testlog::Batch batch;
    g.groupAlbums = false;
    g.shuffle = false;
    g.repeat = Repeat::Off;
    g.statTrack = kNone;
    g.closing = g.tagQuit = g.importQuit = g.artQuit = false;
    g.tokens.clear();
    NewPlaylist(L"Recovered workflow");
    uint64_t identity = Active().identity;
    Active().items = {0, 0, 1};
    RebuildView();
    {
        // Reordering a block must remap tokens for every surviving occurrence, not just the moved
        // rows. A stale slot hides the playing marker and makes Next start from the wrong track.
        const std::wstring oldFilter = g.filter;
        const auto oldItems = Active().items;
        std::vector<TrackId> dragItems{0, 1, 2, g_lib.Add(directory + L"\\drag-remap.flac")};
        g.filter.clear();
        Active().items = dragItems;
        RebuildView();
        unsigned long long first = NewToken(dragItems[0], g.active, 0);
        unsigned long long last = NewToken(dragItems[3], g.active, 3);
        MoveTrackBlock({2}, 0);
        batch.Next(L"moving a track block remaps every surviving playback occurrence, gathers sparse drops and follows "
                   L"filtered group headers to the underlying playlist position");
        Check(Active().items == std::vector<TrackId>{dragItems[2], dragItems[0], dragItems[1], dragItems[3]} &&
                  TokenIndex(first, g.active) == 1 && TokenIndex(last, g.active) == 3,
              L"moving a track block remaps every surviving playback occurrence to its final slot");
        g.tokens.clear();
        {
            // A queued song keeps the slot playback continues from. The list has to show the song
            // itself: matching that slot marked a different track and could not scroll to this one.
            const bool grouped = g.groupAlbums;
            g.groupAlbums = false;
            TrackId before = g_lib.Add(directory + L"\\queued-before.flac");
            TrackId song = g_lib.Add(directory + L"\\queued-song.flac");
            TrackId after = g_lib.Add(directory + L"\\queued-after.flac");
            TagData tags;
            tags.title = "Ol' Pickaxe";
            g_lib.ApplyTags(song, tags);
            Active().items = {before, song, after};
            RebuildView();
            unsigned long long queued = NewToken(song, g.active);
            g.tokens[queued].anchor = before;
            g.tokens[queued].anchorIndex = 0;
            g.tokens[queued].queued = true;
            const TrackId savedPlaying = g.playing;
            const auto savedToken = g.playingToken;
            const int savedPl = g.playingPl;
            g.playing = song;
            g.playingToken = queued;
            g.playingPl = g.active;
            batch.Next(L"a queued track is found on its own row");
            Check(TokenIndex(queued, g.active) == 0 && PlayingIndex(queued, g.active) == 1,
                  L"a queued track keeps the continuation slot and is listed on its own row");
            RevealPlayingTrack();
            int selected = ListView_GetNextItem(g.list, -1, LVNI_SELECTED);
            int pos = selected >= 0 ? ViewPosOfRow(selected) : -1;
            Check(pos == 1 && Active().items[g.view[(size_t)pos]] == song,
                  L"showing the playing track selects the queued song");
            g.playing = savedPlaying;
            g.playingToken = savedToken;
            g.playingPl = savedPl;
            g.tokens.clear();
            g.groupAlbums = grouped;
        }
        {
            // Now Playing lists only the playing song's album, its tracks wherever they sit in the
            // list. A search, a song without an album or the preference turned off shows all of it.
            const bool albumOnly = g.npAlbumOnly;
            const PlaylistKind kind = Active().kind;
            const TrackId savedPlaying = g.playing;
            const auto savedToken = g.playingToken;
            const int savedPl = g.playingPl;
            std::vector<TrackId> np;
            for (int i = 0; i < 6; ++i) {
                TrackId id = g_lib.Add(directory + L"\\np-album-" + std::to_wstring(i) + L".flac");
                TagData tags;
                tags.title = "Now playing album " + std::to_string(i);
                if (i != 4) tags.album = i == 2 || i == 5 ? "Elsewhere" : "Pickaxe Songs";
                tags.albumArtist = "Rook";
                g_lib.ApplyTags(id, tags);
                np.push_back(id);
            }
            Active().kind = PlaylistKind::NowPlaying;
            Active().items = np;
            g.filter.clear();
            g.npAlbumOnly = true;
            g.playingToken = 0;
            g.playingPl = g.active;
            g.playing = np[1];
            FollowNowPlayingAlbum();
            batch.Next(L"Now Playing lists the playing album");
            Check(g.view == std::vector<uint32_t>{0, 1, 3} && NowPlayingAlbumTrack() == np[1],
                  L"Now Playing lists only the playing song's album");
            g.playing = np[2];
            FollowNowPlayingAlbum();
            Check(g.view == std::vector<uint32_t>{2, 5}, L"Now Playing follows playback into another album");
            g.filter = L"\"Now playing album\"";
            RebuildView();
            Check(g.view.size() == np.size() && NowPlayingAlbumTrack() == kNone,
                  L"a search in Now Playing looks through the whole list");
            g.filter.clear();
            g.playing = np[4];
            FollowNowPlayingAlbum();
            Check(g.view.size() == np.size(), L"a song without an album shows the whole Now Playing list");
            g.playing = np[0];
            g.npAlbumOnly = false;
            FollowNowPlayingAlbum();
            Check(g.view.size() == np.size(), L"with the preference off, Now Playing shows the whole list");
            g.playing = kNone;
            g.npAlbumOnly = true;
            FollowNowPlayingAlbum();
            Check(g.view.size() == np.size(), L"stopped, Now Playing shows the whole list");
            g.playing = savedPlaying;
            g.playingToken = savedToken;
            g.playingPl = savedPl;
            g.npAlbumOnly = albumOnly;
            Active().kind = kind;
#ifndef CORDINAL_NO_LIBEXTRAS
            // Edit > Make album opens with the tracks listed in album order, and Cancel writes nothing.
            ShowAlbumMaker({np[3], np[0], np[3]});
            HWND maker = FindWindowW(L"CordinalAlbumMaker", nullptr);
            HWND list = maker ? GetDlgItem(maker, 300) : nullptr;
            wchar_t title[64] = {};
            if (maker) GetDlgItemTextW(maker, 100, title, (int)std::size(title));
            bool listed = list && SendMessageW(list, LB_GETCOUNT, 0, 0) == 2 && std::wstring(title) == L"Pickaxe Songs" &&
                          AlbumMakerOpen();
            if (maker) SendMessageW(maker, WM_COMMAND, IDCANCEL, 0);
            Check(listed && !AlbumMakerOpen() && !TagWriteBusy(),
                  L"Make album lists the tracks once each, starts from their album, and Cancel writes nothing");
#endif
#ifndef CORDINAL_NO_ONLINE
            // Tag album from MusicBrainz, fed canned replies: a release matching by titles alone is
            // listed but not chosen for you; choosing it lists the changes; Cancel writes nothing.
            std::vector<std::string> asked;
            SetAlbumTaggerFetch([&asked](const std::string& url) {
                asked.push_back(url);
                online::Reply reply;
                reply.status = 200;
                if (url.find("/release?query=") != url.npos)
                    reply.body = R"({"releases":[{"id":"55555555-5555-4555-8555-555555555555","score":100,
                        "title":"Pickaxe Songs","track-count":3}]})";
                else
                    reply.body = R"({"id":"55555555-5555-4555-8555-555555555555","title":"Pickaxe Songs","date":"1999",
                        "artist-credit":[{"name":"Rook"}],"release-group":{"id":"66666666-6666-4666-8666-666666666666"},
                        "media":[{"position":1,"tracks":[{"position":1,"title":"Now playing album 0"},
                        {"position":2,"title":"Now playing album 1"},{"position":3,"title":"Now playing album 3"}]}]})";
                return reply;
            });
            ShowAlbumTagger({np[1]});
            HWND tagger = FindWindowW(L"CordinalAlbumTagger", nullptr);
            HWND releases = tagger ? GetDlgItem(tagger, 100) : nullptr, changes = tagger ? GetDlgItem(tagger, 101) : nullptr;
            HWND apply = tagger ? GetDlgItem(tagger, IDOK) : nullptr;
            Pump(5000, [&] { return releases && SendMessageW(releases, LB_GETCOUNT, 0, 0) > 0; });
            const bool undecided = releases && SendMessageW(releases, LB_GETCOUNT, 0, 0) == 1 &&
                                   SendMessageW(releases, LB_GETCURSEL, 0, 0) == LB_ERR && !IsWindowEnabled(apply);
            if (releases) {
                SendMessageW(releases, LB_SETCURSEL, 0, 0);
                SendMessageW(tagger, WM_COMMAND, MAKEWPARAM(100, LBN_SELCHANGE), (LPARAM)releases);
            }
            const bool shown = changes && SendMessageW(changes, LB_GETCOUNT, 0, 0) > 0 && IsWindowEnabled(apply);
            if (tagger) SendMessageW(tagger, WM_COMMAND, IDCANCEL, 0);
            SetAlbumTaggerFetch({});
            Check(undecided && shown && !FindWindowW(L"CordinalAlbumTagger", nullptr) && !TagWriteBusy() &&
                      asked.size() == 2 && asked[0].find("Pickaxe") != std::string::npos &&
                      asked[1].find("/release/55555555-5555-4555-8555-555555555555?") != std::string::npos,
                  L"Tag album from MusicBrainz leaves an unclear match unchosen, shows a chosen release's changes, "
                  L"and Cancel writes nothing");
#endif
        }
        {
            // The auto-playlists share one tab at the first one's place. It names the one last
            // opened, and the tab and playlist indices map both ways around it.
            const bool groupAuto = g.groupAutoTabs;
            const uint64_t workflow = Active().identity;
            const size_t base = g.playlists.size();
            for (const wchar_t* name : {L"Auto tab one", L"Auto tab two"})
                InsertPlaylist((int)g.playlists.size(), Playlist{name, {}, PlaylistKind::Auto});
            NewPlaylist(L"After the autos");
            const int one = (int)base, two = (int)base + 1, after = (int)base + 2;
            g.groupAutoTabs = true;
            ActivatePlaylist(two);
            const int shared = TabOfPlaylistIndex(two);
            wchar_t text[128] = {};
            TCITEMW item{};
            item.mask = TCIF_TEXT;
            item.pszText = text;
            item.cchTextMax = (int)std::size(text);
            TabCtrl_GetItem(g.tabs, shared, &item);
            batch.Next(L"auto-playlists share one tab");
            int autos = 0;
            for (const auto& pl : g.playlists) autos += pl.kind == PlaylistKind::Auto;
            Check(TabCtrl_GetItemCount(g.tabs) == (int)g.playlists.size() - autos + 1 && IsAutoTab(shared) &&
                      TabOfPlaylistIndex(one) == shared && PlaylistOfTab(shared) == two &&
                      PlaylistOfTab(TabOfPlaylistIndex(after)) == after && TabCtrl_GetCurSel(g.tabs) == shared &&
                      std::wstring(text).find(L"Auto tab two") != std::wstring::npos,
                  L"the auto-playlists share one tab that shows the one last opened");
            int firstAuto = 0;  // the profile may hold auto-playlists of its own before these
            while (g.playlists[firstAuto].kind != PlaylistKind::Auto) ++firstAuto;
            ActivatePlaylist(after);
            // Step left one tab at a time until the shared tab is the next one over, then past it.
            bool stepped = true;
            for (int guard = 0; stepped && guard < 64 && !IsAutoTab(TabOfPlaylistIndex(g.active) - 1); ++guard) {
                int tab = TabOfPlaylistIndex(g.active);
                MoveActiveTab(-1);
                stepped = TabOfPlaylistIndex(g.active) == tab - 1;
            }
            const int beside = TabOfPlaylistIndex(g.active);
            MoveActiveTab(-1);
            Check(stepped && g.active == firstAuto && g.playlists[firstAuto].name == L"After the autos" &&
                      TabOfPlaylistIndex(g.active) == beside - 1 && IsAutoTab(beside),
                  L"moving a tab left steps one tab at a time, and past every auto-playlist of the shared tab");
            g.groupAutoTabs = false;
            RefreshTabs();
            Check(TabCtrl_GetItemCount(g.tabs) == (int)g.playlists.size() && !IsAutoTab(TabOfPlaylistIndex(two)),
                  L"with the preference off, each auto-playlist has its own tab");
            for (int i = (int)g.playlists.size(); i-- > 0;)
                if (g.playlists[i].name == L"After the autos" || g.playlists[i].name.starts_with(L"Auto tab ")) {
                    RemovePlaylist(i);
                    g.closedPlaylists.pop_back();  // not something for Reopen closed
                }
            g.groupAutoTabs = groupAuto;
            RefreshTabs();
            for (int i = 0; i < (int)g.playlists.size(); ++i)
                if (g.playlists[i].identity == workflow) ActivatePlaylist(i);
        }
        Active().items = dragItems;
        RebuildView();
        MoveTrackBlock({0, 2}, 1);
        Check(Active().items == std::vector<TrackId>{dragItems[0], dragItems[2], dragItems[1], dragItems[3]},
              L"a sparse drag gathers selected occurrences before an unselected row inside their span");
        Active().items = dragItems;
        RebuildView();
        MoveTrackBlock({1, 2}, 2);
        Check(Active().items == dragItems, L"dropping a contiguous block inside itself leaves its order intact");
        const auto oldTheme = g.themeMode;
        const auto oldSize = g.size;
        const auto oldSort = g.sortColumn;
        std::vector<TrackId> grouped;
        for (int i = 0; i < 4; ++i) {
            TrackId id = g_lib.Add(directory + L"\\header-drag-" + std::to_wstring(i) + L".flac");
            TagData tags;
            tags.title = i ? "Header drag visible" : "Hidden";
            tags.album = i == 3 ? "Second" : "First";
            g_lib.ApplyTags(id, tags);
            grouped.push_back(id);
        }
        Active().items = grouped;
        g.filter = L"Header drag visible";
        g.groupAlbums = true;
        g.themeMode = ThemeMode::Foobar;
        g.size = ViewSize::Normal;
        Active().sortColumn = g.sortColumn = -1;
        RebuildView();
        RECT from{}, to{};
        bool ready = g.view == std::vector<uint32_t>{1, 2, 3} && !g.groups.empty() &&
                     ListView_GetSubItemRect(g.list, RowOfViewPos(2), SubitemOf(2), LVIR_BOUNDS, &from) &&
                     ListView_GetItemRect(g.list, (int)g.groups[0].firstRow, &to, LVIR_BOUNDS);
        if (ready) {
            ClearSelection();
            ListView_SetItemState(g.list, RowOfViewPos(2), LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
            NMLISTVIEW drag{};
            drag.hdr = {g.list, (UINT_PTR)GetDlgCtrlID(g.list), LVN_BEGINDRAG};
            drag.iItem = RowOfViewPos(2);
            drag.ptAction = {from.left + S(4), (from.top + from.bottom) / 2};
            SendMessageW(g.hwnd, WM_NOTIFY, drag.hdr.idFrom, (LPARAM)&drag);
            SendMessageW(g.list, WM_LBUTTONUP, 0, MAKELPARAM(drag.ptAction.x, (to.top + to.bottom) / 2));
        }
        Check(ready && Active().items == std::vector<TrackId>{grouped[0], grouped[3], grouped[1], grouped[2]},
              L"a filtered group-header drop uses the underlying playlist position");
        g.themeMode = oldTheme;
        g.size = oldSize;
        g.groupAlbums = false;
        Active().sortColumn = g.sortColumn = oldSort;
        Active().items = oldItems;
        g.filter = oldFilter;
        g.tokens.clear();
        RebuildView();
    }
    {
        // Smart views still choose their members from their rules after a manual drag.
        int original = g.active;
        std::vector<TrackId> tracks;
        for (int i = 0; i < 4; ++i) {
            TrackId id = g_lib.Add(directory + L"\\view-drag-" + std::to_wstring(i) + L".flac");
            TagData tags;
            tags.title = "View drag sample";
            g_lib.ApplyTags(id, tags);
            g_lib[id].flags |= Track::kInLibrary;
            g_lib[id].rating = i < 3 ? (uint8_t)(90 - 10 * i) : 0;
            tracks.push_back(id);
        }
        g_lib.Touch();
        AutoPlaylist rules;
        rules.root.rules.push_back({RuleField::Title, RuleOp::Contains, "View drag sample", ""});
        rules.root.rules.push_back({RuleField::Rating, RuleOp::AtLeast, "1", ""});
        rules.limit = 3;
        rules.pick = PickBy::HighestRated;
        rules.ordered = true;
        int automatic = (int)g.playlists.size();
        InsertPlaylist(automatic, Playlist{L"View drag auto", {}, PlaylistKind::Auto, SerializeAutoPlaylist(rules)});
        ActivatePlaylist(automatic);
        auto dragThirdToFirst = [&] {
            if (g.view.size() < 3) return false;
            int source = RowOfViewPos(2), target = RowOfViewPos(0);
            RECT from{}, to{};
            bool ready = ListView_GetSubItemRect(g.list, source, SubitemOf(2), LVIR_BOUNDS, &from) &&
                         ListView_GetItemRect(g.list, target, &to, LVIR_BOUNDS);
            if (!ready) return false;
            ClearSelection();
            ListView_SetItemState(g.list, source, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
            NMLISTVIEW drag{};
            drag.hdr = {g.list, (UINT_PTR)GetDlgCtrlID(g.list), LVN_BEGINDRAG};
            drag.iItem = source;
            drag.ptAction = {from.left + S(4), (from.top + from.bottom) / 2};
            SendMessageW(g.hwnd, WM_NOTIFY, drag.hdr.idFrom, (LPARAM)&drag);
            SendMessageW(g.list, WM_LBUTTONUP, 0, MAKELPARAM(drag.ptAction.x, to.top + 1));
            return true;
        };
        bool autoReady = Active().items == std::vector<TrackId>{tracks[0], tracks[1], tracks[2]};
        bool autoDragged = dragThirdToFirst();
        batch.Next(L"smart playlists and the Inbox accept track drags, keep their rules and order, and save a "
                   L"restored column");
        Check(autoReady && autoDragged && Active().sortColumn == -2 &&
                  Active().items == std::vector<TrackId>{tracks[2], tracks[0], tracks[1]},
              L"a smart playlist accepts a track drag and switches to manual order");
        g_lib[tracks[3]].rating = 95;
        g_lib.Touch();
        RebuildView();
        Check(Active().items == std::vector<TrackId>{tracks[0], tracks[1], tracks[3]},
              L"a manually ordered smart playlist keeps its rules and limit when membership changes");
        g.dirty = false;
        SortByColumn(SubitemOf(2));
        Check(Active().sortColumn == 2 && g.dirty,
              L"sorting a manually arranged smart playlist saves the restored column order");

        for (TrackId id : tracks) g_lib[id].flags |= Track::kInbox;
        g_lib.Touch();
        int inbox = (int)g.playlists.size();
        InsertPlaylist(inbox, Playlist{L"View drag inbox", {}, PlaylistKind::Inbox});
        ActivatePlaylist(inbox);
        auto before = Active().items;
        auto expected = before;
        if (expected.size() >= 3) std::rotate(expected.begin(), expected.begin() + 2, expected.begin() + 3);
        bool inboxDragged = dragThirdToFirst();
        g_lib.Touch();
        RebuildView();
        Check(inboxDragged && Active().sortColumn == -2 && Active().items == expected,
              L"the Inbox accepts track drags and retains their order on rebuild");
        ActivatePlaylist(original);
        ErasePlaylist(inbox);
        ErasePlaylist(automatic);
        for (TrackId id : tracks) g_lib[id].flags &= ~(Track::kInLibrary | Track::kInbox);
        g_lib.Touch();
        RebuildView();
    }
    {
        auto original = g_lib[0];
        LoadArtFor(0);
        auto generation = g.artGeneration;
        auto update = [&] {
            auto* results = new std::vector<TagResult>(1);
            auto& r = results->front();
            r.id = 0;
            r.path = g_lib.Path(0);
            r.success = r.haveStats = true;
            r.tags.title = "Track 0";
            r.tags.artist = "Test artist";
            r.tags.album = "Test album";
            r.fileTime = 123;
            r.fileSize = 456;
            AcceptTagBatch(results);
        };
        g_lib[0].fileTime = 1;
        update();
        bool refreshed = g.artGeneration == generation + 1 && g_lib[0].fileTime == 123;
        update();
        batch.Next(L"same-track metadata readback refreshes changed artwork once and keeps an unchanged cache stamp");
        Check(refreshed && g.artGeneration == generation + 1,
              L"same-track metadata readback refreshes changed artwork once and retains an unchanged cache stamp");
        g_lib[0] = original;
    }
    batch.Next(L"query edits are debounced, and an immediate action flushes a pending search");
    SetWindowTextW(g.search, L"Track");
    Check(g.searchPending, L"query edits are debounced");
    FlushSearch();
    Check(!g.searchPending && g.view.size() == 3, L"immediate actions can flush a pending search");
    auto token = NewToken(0, g.active, 1);
    batch.Next(L"a damaged track is named while its audio plays out, and playback advances and steps back by "
               L"occurrence");
    g.playing = 0;
    g.playingToken = token;
    g.playingPl = g.active;
    OnEngineEvent(EngineEvent::Damaged, token);
    Check(g_lib[0].Failed() && g.message.find(L"Track 0: Playback failed") != std::wstring::npos &&
              g.playing == 0 && g.playingToken == token,
          L"a damaged track is marked failed and named in the notice while its queued audio plays out");
    g_lib[0].flags &= ~Track::kFailed;
    int source = -1;
    Check(ComputeNext(token, false, source) == 2, L"playback advances beyond the second duplicate occurrence");
    Active().items = {0, 1, 0};
    auto duplicate = NewToken(0, g.active, 2);
    g.playingToken = duplicate;
    Previous();
    Check(g.tokens[g.decodingToken].index == 1, L"Previous steps back from the playing duplicate occurrence");
    Active().items = {0, 0, 1};
    g.playingToken = token;
    g.shuffle = true;
    g.shufflePl = -1;
    testlog::Cases shuffle;
    int shuffled = ComputeNext(token, false, source);
    auto next = NewToken(Active().items[shuffled], g.active, (uint32_t)shuffled);
    int last = ComputeNext(next, false, source);
    shuffle.Add(shuffled != 1 && last != 1 && last != shuffled && shuffled >= 0 && last >= 0,
                L"duplicate occurrences");
    {
        auto log = PlayLog();
        SetPlayLog({});
        for (unsigned i = 0; i < 20; ++i) LogPlay(1, 1000 + i * 100, 3, false, true);
        g.skipAwareShuffle = true;
        g.rng.seed(12345);
        int favored = 0;
        bool complete = true;
        for (int i = 0; i < 300; ++i) {
            g.shuffleQueue.clear();
            g.shuffleStarted = false;
            int pick = ComputeNext(token, false, source);
            favored += pick == 0;
            auto following = NewToken(Active().items[pick], g.active, (uint32_t)pick);
            int remaining = ComputeNext(following, false, source);
            complete &= remaining >= 0 && remaining != pick && remaining != 1;
        }
        shuffle.Add(favored > 250 && complete, L"skip-aware weighting without omissions");
        g.skipAwareShuffle = false;
        g.radio = true;
        for (auto& [key, info] : g.tokens) info.radioNext = UINT32_MAX;
        g.repeat = Repeat::Off;
        int pick = ComputeNext(token, false, source);
        testlog::Cases radio;
        radio.Add(pick == 2 && ComputeNext(token, false, source) == pick && ComputeNext(token, true, source) == pick,
                  L"cached gapless/manual next avoids current duplicates");
        auto following = NewToken(1, g.active, 2);
        int nextRadio = ComputeNext(following, false, source);
        radio.Add(nextRadio >= 0 && nextRadio < 2, L"continues with repeat off");
        radio.Add(ComputeNext(token, false, source) == pick, L"earlier lookahead stays stable");
        g.repeat = Repeat::One;
        radio.Add(ComputeNext(following, false, source) == 2 && ComputeNext(following, true, source) != 2,
                  L"repeat track and manual Next");
        batch.Next(L"radio advances continuously with stable choices and respects repeat track");
        Check(radio.Passed(), L"radio advances continuously with stable choices and respects repeat track%ls", radio.failed.c_str());
        g.radio = false;
        g.repeat = Repeat::Off;
        SetPlayLog(std::move(log));
    }
    {
        const auto items = Active().items;
        const Track saved[] = {g_lib[0], g_lib[1], g_lib[2]};
        auto decoding = g.decodingToken;
        g.decodingToken = 0;
        for (TrackId id : {0u, 1u, 2u}) {
            g_lib[id].albumArtist = g_lib.Intern("Album shuffle artist");
            g_lib[id].album = g_lib.Intern(id == 2 ? "Other album" : "First album");
            g_lib[id].date = 0;
            g_lib[id].disc = 1;
            g_lib[id].trackNo = id == 0 ? 2 : 1;
        }
        Active().items = {0, 2, 1, 0};
        SetShuffle(kShuffleOff);
        OnCommand(IDM_SHUFFLE_ALBUMS, 0, nullptr);
        HMENU menu = BuildMenu();
        UpdateMainMenu(menu);
        shuffle.Add(g.shuffle == kShuffleAlbums && (GetMenuState(menu, IDM_SHUFFLE_ALBUMS, MF_BYCOMMAND) & MF_CHECKED) &&
                    !(GetMenuState(menu, IDM_SHUFFLE, MF_BYCOMMAND) & MF_CHECKED), L"album menu and checkmarks");
        DestroyMenu(menu);
        g.skipAwareShuffle = true;  // track weights must never split an album
        auto from = NewToken(1, g.active, 2);
        for (int expected : {0, 3, 1, -1}) {
            int pick = ComputeNext(from, false, source);
            shuffle.Add(pick == expected && ComputeNext(from, false, source) == pick && source == g.active,
                        L"album continuation, duplicate occurrences, stable lookahead and stop");
            if (pick < 0) break;
            from = NewToken(Active().items[pick], g.active, (uint32_t)pick);
        }
        g.repeat = Repeat::All;
        std::vector<int> pass;
        for (int i = 0; i < 4; ++i) {
            int pick = ComputeNext(from, false, source);
            shuffle.Add(pick >= 0 && pick < 4 && ComputeNext(from, false, source) == pick, L"repeat album lookahead");
            if (pick < 0 || pick >= 4) break;
            pass.push_back(pick);
            from = NewToken(Active().items[pick], g.active, (uint32_t)pick);
        }
        auto sorted = pass;
        std::sort(sorted.begin(), sorted.end());
        shuffle.Add(sorted == std::vector<int>{0, 1, 2, 3} &&
                    (pass == std::vector<int>{2, 0, 3, 1} || pass == std::vector<int>{1, 2, 0, 3}),
                    L"repeat begins a complete pass of intact albums");
        from = NewToken(1, g.active, 2);  // a manual jump back to the first album's first track
        shuffle.Add(ComputeNext(from, false, source) == 0, L"manual jump continues the chosen album");
        SetShuffle(kShuffleAlbums);
        g.repeat = Repeat::One;
        shuffle.Add(ComputeNext(from, false, source) == 2 && ComputeNext(from, true, source) == 0,
                    L"album repeat track and manual Next");
        g.repeat = Repeat::Off;
        auto queued = g.queue;
        g.queue = {2};
        auto interruption = NewToken(2, g.active);
        g.tokens[interruption].anchor = 1;
        g.tokens[interruption].anchorIndex = 2;
        g.tokens[interruption].queued = true;
        shuffle.Add(ComputeNext(interruption, false, source) == 0 && ComputeNext(from, false, source) == 0,
                    L"explicit queue resumes at the same album position");
        g.queue = std::move(queued);
        OnCommand(IDC_SHUFFLE, 0, nullptr);
        shuffle.Add(g.shuffle == kShuffleOff, L"cycle albums to off");
        OnCommand(IDC_SHUFFLE, 0, nullptr);
        shuffle.Add(g.shuffle == kShuffleTracks, L"cycle off to tracks");
        OnCommand(IDC_SHUFFLE, 0, nullptr);
        shuffle.Add(g.shuffle == kShuffleAlbums, L"cycle tracks to albums");
        SetShuffle(kShuffleOff);
        g.skipAwareShuffle = false;
        g.repeat = Repeat::Off;
        Active().items = items;
        for (TrackId id : {0u, 1u, 2u}) g_lib[id] = saved[id];
        g.decodingToken = decoding;
    }
    batch.Next(L"track, weighted and album shuffle preserve occurrences, order and playback controls");
    Check(shuffle.Passed(), L"track, weighted and album shuffle preserve occurrences, order and playback controls%ls",
          shuffle.failed.c_str());
    g.shuffle = false;
    batch.Next(L"always play after plays a track's follow-up first, once, and the playlist resumes after it");
    {
        testlog::Cases follow;
        const auto items = Active().items;
        const auto queued = g.queue;
        const size_t picks = g.queuePicks;
        const bool taste = g.taste, radio = g.radio;
        const TrackId playing = g.playing;
        const unsigned long long playingToken = g.playingToken;
        g.taste = g.radio = false;
        g.repeat = Repeat::Off;
        g.queue.clear();
        g.queuePicks = 0;
        Active().items = {0, 1, 2};
        RebuildView();
        for (TrackId id : {0u, 1u, 2u}) g_lib.SetFollowUp(id, kNone);
        auto from = NewToken(0, g.active, 0);
        g.playing = 0;
        g.playingToken = from;
        follow.Add(FollowUpAfter(from, false) == kNone, L"no pair, nothing extra");
        g_lib.SetFollowUp(0, 2);
        g.queue = {1};
        auto upcoming = UpcomingTracks();
        follow.Add(FollowUpAfter(from, false) == 2 && !upcoming.empty() && upcoming.front() == 2, L"before the queue");
        g.queue.clear();
        g.followUps = false;
        follow.Add(FollowUpAfter(from, false) == kNone, L"preference off keeps the pair but ignores it");
        g.followUps = true;
        g.repeat = Repeat::One;
        follow.Add(FollowUpAfter(from, false) == kNone && FollowUpAfter(from, true) == 2, L"repeat track still repeats");
        g.repeat = Repeat::Off;
        auto chained = FollowUpToken(from, 2);
        int fromPl = -1;
        follow.Add(TokenIndex(chained, g.active) == 0 && ComputeNext(chained, false, fromPl) == 1,
                   L"the playlist resumes after the track the follow-up came from");
        g_lib.SetFollowUp(2, 0);
        follow.Add(FollowUpAfter(chained, false) == kNone, L"a chain stops before it returns to its start");
        g_lib.SetFollowUp(0, 1);
        auto adjacent = FollowUpToken(from, 1);
        follow.Add(g.tokens[adjacent].index == 1 && g.tokens[adjacent].chainStart == kNone,
                   L"a follow-up the playlist plays next anyway is just its next track");
        // The row menu: one track selected while another plays pairs it after the playing one.
        ClearSelection();
        ListView_SetItemState(g.list, 2, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        HMENU menu = BuildListContextMenu();
        wchar_t label[128]{};
        GetMenuStringW(menu, IDM_FOLLOW_UP, label, 128, MF_BYCOMMAND);
        DestroyMenu(menu);
        follow.Add(wcsncmp(label, L"Al&ways play after ", 19) == 0, L"row menu offers the pairing");
        OnCommand(IDM_FOLLOW_UP, 0, nullptr);
        follow.Add(g_lib.FollowUp(0) == 2, L"the command pairs the selection after the playing track");
        OnCommand(IDM_FOLLOW_UP, 0, nullptr);
        follow.Add(g_lib.FollowUp(0) == kNone, L"choosing it again unpairs them");
        g.followUps = false;
        menu = BuildListContextMenu();
        follow.Add(GetMenuState(menu, IDM_FOLLOW_UP, MF_BYCOMMAND) == (UINT)-1, L"no menu item while off");
        DestroyMenu(menu);
        g.followUps = true;
        ClearSelection();
        for (TrackId id : {0u, 1u, 2u}) g_lib.SetFollowUp(id, kNone);
        Active().items = items;
        RebuildView();
        g.queue = queued;
        g.queuePicks = picks;
        g.taste = taste;
        g.radio = radio;
        g.playing = playing;
        g.playingToken = playingToken;
        Check(follow.Passed(), L"always play after plays a track's follow-up first, once, and resumes the playlist%ls",
              follow.failed.c_str());
    }
    batch.Next(L"Remove dead items drops every occurrence of a track whose file is gone and keeps the rest");
    {
        const auto items = Active().items;
        const std::wstring here = directory + L"\\dead-here.flac", gone = directory + L"\\dead-gone.flac";
        HANDLE file = CreateFileW(here.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
        DeleteFileW(gone.c_str());
        const TrackId kept = g_lib.Add(here), dead = g_lib.Add(gone);
        Active().items = {kept, dead, kept, dead};
        RebuildView();
        RemoveDeadItems();
        Check(Active().items == std::vector<TrackId>{kept, kept},
              L"Remove dead items drops every occurrence of a track whose file is gone and keeps the rest");
        DeleteFileW(here.c_str());
        Active().items = items;
        RebuildView();
    }
    batch.Next(L"removing, closing and reopening playback sources follows the surviving tab");
    ListView_SetItemState(g.list, 1, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    RemoveTracks(false);
    Check(TokenIndex(token, g.active) == -1 && ComputeNext(token, false, source) == 1,
          L"removing the playing occurrence advances to its surviving successor");
    int removed = g.active;
    RemovePlaylist(removed);
    Check(g.playingPl == -1 && ComputeNext(token, false, source) == -1, L"closed playback sources never advance into another tab");
    ReopenPlaylist();
    Check(Active().identity == identity && g.playingPl == g.active, L"reopening reconnects the original playback source");
    batch.Next(L"duplicated tabs have independent contents and identity, and a computed view translates its "
               L"selection");
    Stop();
    DuplicatePlaylist();
    Check(Active().identity != identity && Active().items.size() == 2, L"duplicates have independent contents and identity");
    Active().items.clear();
    Check(g.playlists[g.active - 1].items.size() == 2, L"editing a duplicate leaves its source untouched");
    int viewIndex = (int)g.playlists.size();
    Playlist sourceView{L"View with non-positional IDs", {2, 0}, PlaylistKind::Auto};
    sourceView.builtRevision = g_lib.Revision();
    InsertPlaylist(viewIndex, std::move(sourceView));
    ActivatePlaylist(viewIndex);
    ClearSelection();
    ListView_SetItemState(g.list, 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    const auto viewSelection = SelectedTracks();
    DuplicatePlaylist();
    Check(viewSelection == std::vector<TrackId>{2} && Active().kind == PlaylistKind::Static &&
              SelectedTracks() == viewSelection && Active().position.selected == std::vector<TrackId>{0},
          L"duplicating a computed view translates track selection to static occurrence indices");
    batch.Next(L"moving a tab commits its pending name, and the Library stays the first tab");
    BeginRename(g.active);
    SetWindowTextW(g.rename, L"Moved edit");
    ReorderPlaylist(g.active, 1);
    Check(!g.rename && Active().name == L"Moved edit" && g.active == 1, L"moving a tab commits its pending name");
    int library = g.active;
    ReorderPlaylist(0, 1);
    Check(g.active == library && g.playlists[0].kind == PlaylistKind::Library, L"the Library remains the first tab");
    batch.Next(L"imports keep their destination, finish on the worker, stay retryable and cancellable, and "
               L"bound tab history");
    std::wstring fixture = directory + L"\\import-target.flac";
    if (!Ready(WriteBytes(fixture, "fLaC"), L"the isolated import fixture is created")) return;
    NewPlaylist(L"Import destination");
    identity = Active().identity;
    AddPaths({fixture}, false);
    NewPlaylist(L"Other destination");
    uint64_t other = Active().identity;
    ReorderPlaylist(g.active - 1, 1);
    if (!g.tagWorker.joinable()) g.tagWorker = std::thread(TagWorker, g.hwnd);
    auto idle = [] {
        std::lock_guard<std::mutex> lock(g.importMx);
        return !g.importRunning && g.importQueue.empty() && !g.importOutstanding && g.tagPending.empty();
    };
    Check(PumpUntil(idle), L"background imports and metadata delivery finish");
    auto target = std::find_if(g.playlists.begin(), g.playlists.end(), [&](const Playlist& pl) { return pl.identity == identity; });
    Check(target != g.playlists.end() && target->items.size() == 1 && Active().identity == other && Active().items.empty(),
          L"imports retain their destination through tab activation and reorder");
    TrackId imported = g_lib.Find(fixture);
    Check(g_lib.Contains(imported) && !g_lib[imported].Loaded() && (g_lib[imported].flags & Track::kTagFailed),
          L"metadata failures stay unloaded and retryable");
    NewPlaylist(L"Closing destination");
    AddPaths({fixture}, false);
    RemovePlaylist(g.active);
    Check(PumpUntil(idle), L"closing a destination cancels queued imports without blocking");
    for (int i = 0; i < 12; ++i) { NewPlaylist(L"Bounded history"); RemovePlaylist(g.active); }
    Check(g.closedPlaylists.size() <= 8, L"recently closed tab history is bounded");
    batch.Next(L"restarting folder scans releases incomplete scopes and stale payloads");
    auto* scope = new ScanResult();
    scope->scope = directory;
    scope->rootOk = false;
    scope->complete = false;
    OnScanResult(scope, false);
    bool incomplete = ScanInProgress();
    auto roots = std::move(g.libraryFolders);
    g.libraryFolders.clear();
    StartScanner();
    g.libraryFolders = std::move(roots);
    Check(incomplete && !ScanInProgress(), L"restarting folder scans releases incomplete scopes and stale payloads");
    g_lib.Add(directory + L"\\gap-before-retained.flac");
    std::wstring retainedPath = directory + L"\\retained-history.flac";
    TrackId originalId = g_lib.Add(retainedPath);
    g_lib[originalId].rating = 90;
    g_lib[originalId].playCount = 7;
    g.queue.push_back(originalId);
    g.history.push_back(originalId);
    g.resumeTrack = originalId;
    auto retainedToken = NewToken(originalId, g.active);
    g.tokens[retainedToken].anchor = originalId;
    LogPlay(originalId, UnixNow(), 90, true, false);
    PointsState points;
    points.total = 1234;
    points.recent.push_back({UnixNow(), PointsKind::Play, originalId, 1234});
    SetPointsState(std::move(points));
    size_t retained = g_lib.Count();
    RememberCachedCell(UINT64_MAX, L"stale");
    for (int i = 0; i < 200; ++i) g_lib.Add(directory + L"\\orphan-" + std::to_wstring(i) + L".flac");
    CompactLibrary();
    batch.Next(L"idle compaction removes orphan records and rewires stats, queue, tokens, history and points "
               L"while IDs change");
    std::wstring staleCell;
    Check(!g.compactPending && g_lib.Count() <= retained && g_lib.Find(directory + L"\\orphan-0.flac") == kNone &&
              !LookupCachedCell(UINT64_MAX, staleCell),
          L"idle cleanup removes orphan records and invalidates pooled display caches (pending=%d count=%zu retained=%zu tags=%zu import=%d)",
          g.compactPending, g_lib.Count(), retained, g.tagPending.size(), (int)g.importRunning.load());
    TrackId remapped = g_lib.Find(retainedPath);
    Check(remapped != kNone && remapped != originalId && g_lib[remapped].rating == 90 && g_lib[remapped].playCount == 7 &&
          g.queue.back() == remapped && g.history.back() == remapped && g.resumeTrack == remapped &&
          g.tokens[retainedToken].id == remapped && g.tokens[retainedToken].anchor == remapped &&
          PlayLog().back().id == remapped && PointsRecent().back().id == remapped && PointsTotal() == 1234,
          L"compaction preserves stats, queue, tokens, resume, listening history and point references while IDs change");
    g.tokens.clear();
    g.queue.clear();
    g.history.clear();
    g.resumeTrack = kNone;
    SetPlayLog({});
    ResetPoints();
    batch.Next(L"shutdown wakes blocked producers and drains owned import and artwork results");
    StopBackgroundJobs();
    Check(!g.importWorker.joinable() && !g.artWorker.joinable() && !g.importOutstanding,
          L"shutdown wakes blocked producers and drains owned import/artwork results");
    { std::lock_guard<std::mutex> lock(g.tagMx); g.tagQuit = true; }
    g.tagCv.notify_all();
    if (g.tagWorker.joinable()) g.tagWorker.join();
    g.tagPending.clear();
    g.closing = false;
    DeleteFileW(fixture.c_str());
}
