// Full migration round trips, malformed input, profile rollback and real foo_playcount XML shapes.
#include "selftest_common.h"
#include "backup.h"

namespace {
std::string Settings(const std::wstring& text) {
    std::string bytes = "\xFF\xFE";
    bytes.append((const char*)text.data(), text.size() * sizeof(wchar_t));
    return bytes;
}
std::string& File(std::vector<migration::File>& files, const wchar_t* name) {
    for (auto& file : files)
        if (file.path == name) return file.bytes;
    throw std::runtime_error("missing migration fixture");
}
} // namespace

void TestMigration(const std::wstring& scratch) {
    namespace fs = std::filesystem;
    testlog::Batch batch;
    fs::create_directories(scratch);
    LibraryArchive source;
    auto a = source.library.Add(L"D:\\Music\\Bj\x00F6rk\\One.flac");
    auto b = source.library.Add(L"D:\\Music\\Two.flac|2");
    auto c = source.library.Add(L"E:\\Other\\Missing.mp3");
    auto& t = source.library[a];
    t.title = source.library.Intern("A, \"quoted\"\r\ntitle");
    t.artist = source.library.Intern("Bj\xC3\xB6rk");
    t.album = source.library.Intern("Album");
    t.albumArtist = t.artist;
    t.comment = source.library.Intern("=SUM(1,2)");
    t.label = source.library.Intern("Label");
    t.flags = Track::kInLibrary | Track::kLoaded | Track::kRgAlbumMeasured;
    t.rating = 90;
    t.playCount = 42;
    t.skipCount = 3;
    t.added = 1700000000;
    t.firstPlayed = 1700000100;
    t.lastPlayed = 1700000200;
    t.audioHash = UINT64_MAX;
    t.rgTrackGain = -750;
    t.rgAlbumGain = -500;
    t.rgAlbumPeak = 25000;
    t.rgHigh = 20;
    source.library.SetFavorite(a, true);
    source.library.SetWork(a, {source.library.Intern("Work"), source.library.Intern("Movement"), 2, 4});
    source.library.SetCredits(a, {{"Producer", "Mira"}});
    source.library.SetLyrics(a, "la la");
    source.library.SetFollowUp(a, b);
    source.library[b].flags = Track::kInLibrary | Track::kLoaded;
    source.library[b].title = source.library.Intern("=2+2");
    source.library[c].flags = Track::kMissing | Track::kExcluded;
    source.library[c].playCount = 7;
    source.log = {{a, 1700000100, 200, PlayEvent::kCounted},
                  {a, 1700000200, 10, PlayEvent::kSkip},
                  {c, 1700000300, 100, PlayEvent::kCounted}};
    source.playlists = {{L"Library", {a, b}, PlaylistKind::Library},
                        {L"Duplicates / \x00E9", {b, a, b}, PlaylistKind::Static},
                        {L"Empty", {}, PlaylistKind::Static},
                        {L"Favourite", {a}, PlaylistKind::Auto, SerializeAutoPlaylist(AutoPlaylist{})}};
    source.playlists[1].position.search = L"a,b\nquote\"";
    source.playlists[1].position.selected = {0, 2};
    source.playlists[1].position.focus = 2;
    source.albums[AlbumKeyOf(t)] = {-500, 25000, 2, {a}};
    source.hasPoints = true;
    source.points.total = 123456;
    source.points.streakLength = 4;
    source.points.byDay = {{100, 50}, {101, 100}};
    source.points.recent = {{1700000000, PointsKind::Play, a, 123},
                            {1700000300, PointsKind::BackPay, kInvalidTrack, 333}};
    const auto files = migration::Export(source);
    LibraryArchive restored;
    std::wstring error;
    if (!Ready(migration::Import(files, restored, error), L"readable migration fixture imports")) {
        fwprintf(g_log, L"migration: %ls\n", error.c_str());
        return;
    }
    auto roundtrip = migration::Export(restored);
    bool same = files.size() == roundtrip.size();
    for (size_t i = 0; same && i < files.size(); ++i)
        same = files[i].path == roundtrip[i].path && files[i].bytes == roundtrip[i].bytes;
    batch.Next(L"CSV round trip preserves all track fields, playlists, views, history, points and loudness, "
               L"and malformed input leaves the destination unchanged");
    Check(same, L"CSV round trip preserves all track fields, duplicate/empty/auto playlists, views, history, "
                L"points and loudness");

    LibraryArchive reopened;

    testlog::Cases invalid;
    for (const auto& [name, value] : std::vector<std::pair<std::wstring, std::string>>{
             {L"backup.ini", "[backup]\r\nformat=99\r\n"},
             {L"library.csv", "path,play_count\n\"unterminated"},
             {L"library.csv", "path,path\na,b\n"},
             {L"playlist-items.csv", "playlist_id,track_id\n999,0\n"},
             {L"history.csv", "track_id,path,played_at_utc,listened_seconds,counted,skipped\n0,x,2024-02-"
                              "30T12:00:00Z,0,1,0\n"}}) {
        auto damaged = files;
        File(damaged, name.c_str()) = value;
        const auto before = migration::StatisticsCsv(restored.library);
        invalid.Add(!migration::Import(damaged, restored, error) &&
                        before == migration::StatisticsCsv(restored.library),
                    name);
    }
    Check(invalid.Passed(),
          L"malformed CSV, unsupported versions and bad references leave the destination unchanged: %ls",
          invalid.failed.c_str());
    batch.Next(L"folder remapping uses the longest complete prefix and rejects colliding maps");
    std::vector<migration::PathMap> maps{{L"D:\\Music", L"F:\\Audio"},
                                         {L"D:\\Music\\Bj\x00F6rk", L"G:\\Bj\x00F6rk"},
                                         {L"E:\\Other", L"H:\\Lost"}};
    Check(migration::RemapPath(L"d:/music/Bj\x00F6rk/One.flac", maps) == L"G:\\Bj\x00F6rk\\One.flac" &&
              migration::RemapPath(L"D:\\Music-old\\One.flac", maps) == L"D:\\Music-old\\One.flac" &&
              migration::RemapPath(L"D:\\Music\\Two.flac|2", maps) == L"F:\\Audio\\Two.flac|2",
          L"folder remapping uses the longest complete prefix, Unicode, mixed separators and subtrack "
          L"identity");

    if (!Ready(migration::RemapLibrary(restored, maps, error), L"migration locations remapped")) return;
    LibraryArchive collision;
    collision.library.Add(L"D:\\A\\same.flac");
    collision.library.Add(L"D:\\B\\same.flac");
    Check(!migration::RemapLibrary(collision, {{L"D:\\A", L"X:\\New"}, {L"D:\\B", L"X:\\New"}}, error) &&
              collision.library.Find(L"D:\\B\\same.flac") == 1,
          L"colliding path maps are rejected without changing either song");
    auto settings = Settings(L"[Library]\r\nFolders=D:\\Music|E:\\Other\r\n[Player]\r\nResumePath=D:"
                             L"\\Music\\Two.flac|2\r\nVolume=73\r\n");
    auto remappedIni = backup::RemapSettings(settings, maps);

    batch.Next(L"live folder relocation remaps tracks and watched folders in place without losing stats");
    {
        const std::wstring newDir = scratch + L"\\relocated-music";
        CreateDirectoryW(newDir.c_str(), nullptr);
        const std::wstring liveFile = newDir + L"\\one.flac";
        WriteTestBytes(liveFile, "fLaC");
        Library live;
        TrackId idA = live.Add(L"Z:\\OldMusic\\one.flac");
        TrackId idB = live.Add(L"Z:\\OldMusic\\sub\\two.flac|2");
        TrackId idC = live.Add(L"Z:\\Other\\stay.flac");
        live[idA].playCount = 17;
        live[idA].rating = 80;
        live[idA].flags = Track::kInLibrary | Track::kMissing;
        live[idB].playCount = 5;
        live[idB].flags = Track::kInLibrary | Track::kMissing;
        live[idC].flags = Track::kInLibrary;
        std::map<AlbumId, AlbumMeasurement> liveAlbums;
        liveAlbums[AlbumKeyOf(live[idA])] = {-450, 18000, 0, {idA}};
        std::vector<std::wstring> watched{L"Z:\\OldMusic", L"Z:\\Other"};
        auto cands = migration::RelocateCandidates(live, watched);
        auto preview = migration::PreviewRelocate(live, watched, L"Z:\\OldMusic", newDir);
        auto done = migration::RelocateFolder(live, liveAlbums, watched, L"Z:\\OldMusic", newDir);
        Check(!cands.empty() && cands[0] == L"Z:\\OldMusic" &&
                  preview.tracks == 2 && preview.folders == 1 && preview.restored == 1 && preview.conflicts == 0 &&
                  done.tracks == 2 && done.folders == 1 && done.restored == 1 && done.conflicts == 0 &&
                  live.Find(liveFile) == idA && live[idA].playCount == 17 && live[idA].rating == 80 &&
                  !(live[idA].flags & Track::kMissing) &&
                  live.Find(newDir + L"\\sub\\two.flac|2") == idB && (live[idB].flags & Track::kMissing) &&
                  live.Find(L"Z:\\Other\\stay.flac") == idC &&
                  watched.size() == 2 && watched[0] == newDir &&
                  liveAlbums.count(AlbumKeyOf(live[idA])) == 1,
              L"live folder relocation preserves TrackIds, play counts, ratings, album gain keys and clears kMissing "
              L"for found files");
    }

    batch.Next(L"statistics import is idempotent, keeps existing ratings and becomes FMPS tags");
    std::vector<migration::Statistics> stats;
    if (!Ready(migration::ReadStatisticsCsv(migration::StatisticsCsv(source.library), stats, error),
               L"statistics CSV read for import"))
        return;
    Library destination;
    auto dst = destination.Add(L"F:\\Audio\\Two.flac|2");
    destination[dst].playCount = 99;
    destination[dst].rating = 40;
    auto row = stats[0];
    row.path = L"D:\\Music\\Two.flac|2";
    row.count = 120;
    auto plan = migration::PlanStatistics(destination, {row}, maps);
    migration::ApplyStatistics(destination, plan);
    migration::ApplyStatistics(destination, plan);
    Check(destination[dst].playCount == 120 && destination[dst].rating == 40 &&
              destination[dst].firstPlayed == t.firstPlayed && plan.conflicts == 1,
          L"statistics import is idempotent and preserves existing ratings while importing first-play dates");
    Track rated, unrated;
    rated.rating = 90;
    rated.playCount = 7;
    const TagEdit tags = migration::StatisticsTags(rated);
    Check(tags.rating == "0.9" && tags.playCount == "7" && migration::StatisticsTags(unrated).Empty(),
          L"statistics become FMPS tags, and a track without them leaves the file's own alone");

    batch.Next(L"foo_playcount XML imports real dates and rejects invalid, truncated or external-entity XML");
    const auto xml = scratch + L"\\foobar.xml";
    const std::string body =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?><PlaybackStatistics Version=\"3.0\" Mapping=\"opaque\">"
        "<Entry ID=\"abc\" Count=\"42\" Rating=\"9\" RatingFriendly=\"4.5\" Added=\"133444736000000000\" "
        "FirstPlayed=\"133444737000000000\" LastPlayed=\"133444738000000000\">"
        "<Item Path=\"D:\\Music\\A &amp; B.flac\"/><Item Path=\"D:\\Music\\copy.flac\"/></Entry>"
        "<Entry ID=\"unlocated\" Count=\"2\"/></PlaybackStatistics>";
    Ready(WriteTestBytes(xml, body), L"foobar2000 XML fixture written");
    size_t unlocated = 0;
    bool xmlRead = migration::ReadFoobarStatistics(xml, stats, unlocated, error);
    Check(xmlRead && stats.size() == 2 && unlocated == 1 && stats[0].path == L"D:\\Music\\A & B.flac" &&
              stats[0].count == 42 && stats[0].rating == 90 && stats[0].first == 1700000100,
          L"foo_playcount XML imports real FILETIME dates, half-star ratings, entities and multiple Item "
          L"paths: read=%d rows=%zu unlocated=%zu error=%ls",
          xmlRead, stats.size(), unlocated, error.c_str());
    testlog::Cases xmlBad;
    for (const auto& text :
         {std::string(
              "<PlaybackStatistics><Entry Count=\"no\"><Item Path=\"x\"/></Entry></PlaybackStatistics>"),
          body.substr(0, body.size() - 4),
          std::string(
              "<!DOCTYPE PlaybackStatistics [<!ENTITY x SYSTEM \"file:///C:/secret\">]>"
              "<PlaybackStatistics><Entry Count=\"1\"><Item Path=\"&x;\"/></Entry></PlaybackStatistics>")}) {
        Ready(WriteTestBytes(xml, text), L"malformed XML fixture written");
        xmlBad.Add(!migration::ReadFoobarStatistics(xml, stats, unlocated, error),
                   FromUtf8(text.substr(0, 40)));
    }
    Check(xmlBad.Passed(),
          L"invalid and truncated XML and external entities never import partial statistics: %ls",
          xmlBad.failed.c_str());

    batch.Next(L"a staged restore switches the whole profile, recovers an interrupted swap and rejects "
               L"a corrupt backup");
    const auto profile = scratch + L"\\profile", folder = scratch + L"\\backup";
    fs::create_directories(profile + L"\\packs\\mine");
    Ready(WriteTestBytes(profile + L"\\packs\\mine\\pack.ini", "[pack]\nformat=1\nname=Mine\n") &&
              WriteTestBytes(profile + L"\\listenbrainz.token", "secret") &&
              WriteTestBytes(profile + L"\\output-profiles.ini", "sound profiles") &&
              WriteTestBytes(profile + L"\\settings.ini", settings),
          L"throwaway backup profile prepared");
    std::atomic<bool> cancel{false};
    if (!Ready(backup::Create(folder, profile, settings, source, cancel, error),
               L"complete backup created")) {
        fwprintf(g_log, L"backup: %ls\n", error.c_str());
        return;
    }
    std::string readIni;
    std::wstring stage, previous;
    Check(
        backup::Read(folder, reopened, readIni, error) && readIni == settings &&
            fs::exists(folder + L"\\profile\\packs\\mine\\pack.ini") &&
            ReadTestBytes(folder + L"\\profile\\output-profiles.ini") == "sound profiles" &&
            !fs::exists(folder + L"\\profile\\listenbrainz.token") &&
            migration::RemapLibrary(reopened, maps, error) &&
            backup::Stage(folder, profile, remappedIni, reopened, cancel, stage, error) &&
            ReadTestBytes(profile + L"\\settings.ini") == settings &&
            backup::Commit(profile, stage, previous, error) &&
            ReadTestBytes(profile + L"\\settings.ini") ==
                Settings(L"[Library]\r\nFolders=F:\\Audio|H:\\Lost\r\n[Player]\r\nResumePath=F:\\Audio\\Two."
                         L"flac|2\r\nVolume=73\r\n") &&
            ReadLibraryArchive(profile + L"\\library.cdb", reopened) &&
            ReadTestBytes(profile + L"\\output-profiles.ini") == "sound profiles" &&
            reopened.library[a].firstPlayed == t.firstPlayed && reopened.library.Favorite(a) &&
            reopened.library.FollowUp(a) == b && reopened.library.View(reopened.library.Lyrics(a)) == "la la" &&
            reopened.library.Work(a) && reopened.library.View(reopened.library.Work(a)->work) == "Work" &&
            reopened.library.CreditsCount(a) == 1 &&
            ReadTestBytes(previous + L"\\settings.ini") == settings &&
            ReadTestBytes(previous + L"\\listenbrainz.token") == "secret",
        L"staged restore switches the whole profile and retains every byte of the previous profile for undo");
    // Simulate a process loss after the old profile was renamed but before the new one was installed.
    const auto interrupted = scratch + L"\\interrupted", prior = interrupted + L".before-restore-test",
               staged = interrupted + L".restoring-test";
    fs::create_directories(prior);
    fs::create_directories(staged);
    Ready(WriteTestBytes(prior + L"\\keep", "original") &&
              WriteTestBytes(staged + L"\\new", "staged") &&
              WriteTestBytes(interrupted + L".restore-journal", ToUtf8(staged) + "\n" + ToUtf8(prior)),
          L"interrupted restore fixture prepared");
    Check(backup::Recover(interrupted, error) && ReadTestBytes(interrupted + L"\\keep") == "original" &&
              !fs::exists(interrupted + L".restore-journal") && !fs::exists(staged),
          L"startup recovers the original profile after an interrupted restore swap and clears the partial profile");
    const auto original = ReadTestBytes(folder + L"\\statistics.csv");
    Ready(WriteTestBytes(folder + L"\\statistics.csv", original + "damaged"),
          L"corrupted backup fixture prepared");
    Check(!backup::Read(folder, reopened, readIni, error) && !error.empty(),
          L"backup checksums reject corruption before a profile can be replaced");

    batch.Next(L"iTunes Library.xml, MusicBee CSV/TSV, XSPF playlists and metadata-fallback matching import cleanly");
    const std::string itunesXml =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<!DOCTYPE plist PUBLIC \"-//Apple Computer//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
        "<plist version=\"1.0\"><dict>\n"
        "  <key>Tracks</key><dict>\n"
        "    <key>101</key><dict>\n"
        "      <key>Track ID</key><integer>101</integer>\n"
        "      <key>Name</key><string>One &amp; Only</string>\n"
        "      <key>Artist</key><string>Bj\xC3\xB6rk</string>\n"
        "      <key>Album</key><string>Debut</string>\n"
        "      <key>Total Time</key><integer>210000</integer>\n"
        "      <key>Date Added</key><date>2021-03-04T05:06:07Z</date>\n"
        "      <key>Play Count</key><integer>19</integer>\n"
        "      <key>Skip Count</key><integer>2</integer>\n"
        "      <key>Play Date UTC</key><date>2024-05-06T07:08:09Z</date>\n"
        "      <key>Rating</key><integer>80</integer>\n"
        "      <key>Location</key><string>file://localhost/D:/Music/Bj%C3%B6rk/One.flac</string>\n"
        "    </dict>\n"
        "    <key>102</key><dict>\n"
        "      <key>Track ID</key><integer>102</integer>\n"
        "      <key>Name</key><string>Computed Only</string>\n"
        "      <key>Artist</key><string>Artist B</string>\n"
        "      <key>Rating</key><integer>100</integer>\n"
        "      <key>Rating Computed</key><true/>\n"
        "      <key>Location</key><string>file://localhost/D:/Music/Two.flac</string>\n"
        "    </dict>\n"
        "  </dict>\n"
        "  <key>Playlists</key><array>\n"
        "    <dict><key>Name</key><string>Library</string><key>Master</key><true/><key>Playlist Items</key><array><dict><key>Track ID</key><integer>101</integer></dict></array></dict>\n"
        "    <dict><key>Name</key><string>Music</string><key>Distinguished Kind</key><integer>4</integer><key>Playlist Items</key><array><dict><key>Track ID</key><integer>101</integer></dict></array></dict>\n"
        "    <dict><key>Name</key><string>Favorites</string><key>Playlist Items</key><array><dict><key>Track ID</key><integer>101</integer></dict></array></dict>\n"
        "  </array>\n"
        "</dict></plist>\n";
    migration::ImportBundle bundle;
    migration::ImportFormat fmt = migration::ImportFormat::Unknown;
    const bool itunesOk = migration::ReadImportBytes(itunesXml, "Library", bundle, fmt, error);
    Check(itunesOk && fmt == migration::ImportFormat::ItunesXml && bundle.statistics.size() == 2 &&
              bundle.statistics[0].title == "One & Only" && bundle.statistics[0].count == 19 &&
              bundle.statistics[0].skips == 2 && bundle.statistics[0].rating == 80 &&
              bundle.statistics[0].hasRating && !bundle.statistics[1].hasRating &&
              bundle.playlists.size() == 1 && bundle.playlists[0].name == "Favorites" &&
              bundle.playlists[0].tracks.size() == 1,
          L"iTunes Library.xml parses tracks, ignores Rating Computed, decodes URIs and skips built-in playlists: %ls",
          error.c_str());

    const std::string mbTsv =
        "Path\tTitle\tArtist\tPlay Count\tSkip Count\tRating\tDate Added\tLast Played\tPlaylist\n"
        "C:\\Old\\Song.mp3\tOne & Only\tBj\xC3\xB6rk\t11\t1\t4.5\t2022-01-02 03:04:05\t2024-01-02T03:04:05Z\tRoadtrip\n";
    migration::ImportBundle mbBundle;
    const bool mbOk = migration::ReadImportBytes(mbTsv, "Export", mbBundle, fmt, error);
    Check(mbOk && fmt == migration::ImportFormat::MusicBeeCsv && mbBundle.statistics.size() == 1 &&
              mbBundle.statistics[0].count == 11 && mbBundle.statistics[0].skips == 1 &&
              mbBundle.statistics[0].rating == 90 && mbBundle.playlists.size() == 1 &&
              mbBundle.playlists[0].name == "Roadtrip",
          L"MusicBee TSV export parses flexible headers, half-star ratings, dates and playlists: %ls",
          error.c_str());

    const std::string xspf =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<playlist version=\"1\" xmlns=\"http://xspf.org/ns/0/\"><title>Chill</title><trackList>"
        "<track><location>file:///D:/Music/Bj%C3%B6rk/One.flac</location><title>One &amp; Only</title><creator>Bj\xC3\xB6rk</creator></track>"
        "</trackList></playlist>";
    migration::ImportBundle xspfBundle;
    const bool xspfOk = migration::ReadImportBytes(xspf, "Fallback", xspfBundle, fmt, error);
    Check(xspfOk && fmt == migration::ImportFormat::Xspf && xspfBundle.playlists.size() == 1 &&
              xspfBundle.playlists[0].name == "Chill" && xspfBundle.playlists[0].tracks.size() == 1,
          L"XSPF playlist parses title and track locations: %ls", error.c_str());

    Library metaLib;
    TrackId metaId = metaLib.Add(L"X:\\Library\\Bjork - One.flac");
    metaLib[metaId].title = metaLib.Intern("One & Only");
    metaLib[metaId].artist = metaLib.Intern("Bj\xC3\xB6rk");
    migration::Statistics noPathRow;
    noPathRow.title = "one & only";
    noPathRow.artist = "bj\xC3\xB6rk";
    noPathRow.count = 7;
    noPathRow.hasCount = true;
    auto metaPlan = migration::PlanStatistics(metaLib, {noPathRow}, {});
    auto plPlan = migration::PlanPlaylists(metaLib, mbBundle.playlists, {});
    Check(metaPlan.matched.size() == 1 && metaPlan.matched[0].first == metaId &&
              plPlan.size() == 1 && plPlan[0].tracks.size() == 1 && plPlan[0].tracks[0] == metaId,
          L"PlanStatistics and PlanPlaylists fall back to normalized artist+title when paths differ or are absent");

    const std::string spotifyExt =
        "[\n"
        "  {\"ts\":\"2024-03-15T14:22:10Z\",\"ms_played\":185000,\"master_metadata_track_name\":\"One & Only\","
        "   \"master_metadata_album_artist_name\":\"Bj\\u00f6rk\",\"master_metadata_album_album_name\":\"Debut\",\"skipped\":false},\n"
        "  {\"ts\":\"2024-03-15T14:25:00Z\",\"ms_played\":12000,\"master_metadata_track_name\":\"One & Only\","
        "   \"master_metadata_album_artist_name\":\"Bj\\u00f6rk\",\"skipped\":true},\n"
        "  {\"ts\":\"2024-03-15T15:00:00Z\",\"ms_played\":90000,\"master_metadata_track_name\":null,\"episode_name\":\"Podcast\"}\n"
        "]\n";
    migration::ImportBundle spBundle;
    const bool spOk = migration::ReadImportBytes(spotifyExt, "Streaming_History_Audio_2024", spBundle, fmt, error);
    const auto spPlan = migration::PlanPlayLog(metaLib, spBundle.plays, {});
    Check(spOk && fmt == migration::ImportFormat::SpotifyHistoryJson && spBundle.plays.size() == 2 &&
              spBundle.statistics.size() == 1 && spBundle.statistics[0].count == 1 && spBundle.statistics[0].skips == 1 &&
              spPlan.events.size() == 2 && spPlan.events[0].id == metaId &&
              (spPlan.events[0].flags & PlayEvent::kCounted) != 0 && (spPlan.events[1].flags & PlayEvent::kSkip) != 0,
          L"Spotify Extended Streaming History JSON parses music listens, skips podcasts, aggregates stats, and plans play log: %ls",
          error.c_str());

    const std::string spotifyClassic =
        "[{\"endTime\":\"2023-07-04 18:30\",\"artistName\":\"Bj\\u00f6rk\",\"trackName\":\"One & Only\",\"msPlayed\":210000}]";
    migration::ImportBundle spClassicBundle;
    const bool spClassicOk = migration::ReadImportBytes(spotifyClassic, "StreamingHistory_music_0", spClassicBundle, fmt, error);
    Check(spClassicOk && fmt == migration::ImportFormat::SpotifyHistoryJson && spClassicBundle.plays.size() == 1 &&
              spClassicBundle.plays[0].seconds == 210 && (spClassicBundle.plays[0].flags & PlayEvent::kCounted) != 0,
          L"Spotify Account Data StreamingHistory JSON parses endTime and msPlayed: %ls", error.c_str());

    const std::string spotifyIsoEdge =
        "[{\"ts\":\"2024-05-01T12:00:00.123+02:00\",\"ms_played\":180000,"
        "\"master_metadata_track_name\":\"Bad\\uD800Surrogate\","
        "\"master_metadata_album_artist_name\":\"Artist\",\"skipped\":false}]";
    migration::ImportBundle spEdgeBundle;
    const bool spEdgeOk = migration::ReadImportBytes(spotifyIsoEdge, "Streaming_History_Audio_2024", spEdgeBundle, fmt, error);
    Check(spEdgeOk && spEdgeBundle.plays.size() == 1 &&
              spEdgeBundle.plays[0].time == 1714557600u &&
              spEdgeBundle.plays[0].title.find("\xEF\xBF\xBD") != std::string::npos,
          L"Spotify JSON handles ISO fractional seconds/timezone offsets and replaces unpaired UTF-16 surrogates: %ls",
          error.c_str());

    const std::string histCsv =
        "\xEF\xBB\xBFtrack_id,path,played_at_utc,listened_seconds,counted,skipped\r\n"
        "0,X:\\Library\\Bjork - One.flac,2024-05-01T12:00:00Z,180,1,0\r\n";
    migration::ImportBundle histBundle;
    const bool histOk = migration::ReadImportBytes(histCsv, "history", histBundle, fmt, error);
    const auto histPlan = migration::PlanPlayLog(metaLib, histBundle.plays, {});
    Check(histOk && fmt == migration::ImportFormat::CordinalHistoryCsv && histBundle.plays.size() == 1 &&
              histPlan.events.size() == 1 && histPlan.events[0].id == metaId && histPlan.events[0].seconds == 180,
          L"cordinal history.csv imports timestamped listening events: %ls", error.c_str());
}
