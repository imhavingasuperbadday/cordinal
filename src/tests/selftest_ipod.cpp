// Classic iPod detection and iTunesDB sync, against a fake empty iPod directory.
#include "selftest_common.h"
#include "ipod.h"

#include <gpod/model.hpp>

namespace {

std::wstring IpodPath(const std::wstring& scratch) { return scratch + L"\\ipod"; }

ipod::SourceTrack Source(const std::wstring& file, const char* title, bool missing = false) {
    ipod::SourceTrack track;
    track.path = file;
    track.title = title;
    track.artist = "Artist";
    track.album = "Album";
    std::error_code error;
    track.size = std::filesystem::file_size(file, error);
    if (error) track.size = 0;
    track.durationMs = 1000;
    track.missing = missing;
    return track;
}

void MakeEmptyIpod(const std::wstring& root) {
    CreateDirectoryW(root.c_str(), nullptr);
    CreateDirectoryW((root + L"\\iPod_Control").c_str(), nullptr);
    CreateDirectoryW((root + L"\\iPod_Control\\Music").c_str(), nullptr);
    CreateDirectoryW((root + L"\\iPod_Control\\Music\\F00").c_str(), nullptr);
    CreateDirectoryW((root + L"\\iPod_Control\\Device").c_str(), nullptr);
}

}  // namespace

void TestIpod(const std::wstring& scratch) {
    using namespace app;
    testlog::Group group(L"classic iPod");
    testlog::Batch batch;
    CreateDirectoryW(scratch.c_str(), nullptr);
    const std::wstring root = IpodPath(scratch);
    MakeEmptyIpod(root);
    const std::wstring file = scratch + L"\\track.mp3";
    Ready(WriteTestBytes(file, "ID3fake audio"), L"the fake audio file is written");

    Check(!ipod::Inspect(scratch).has_value(), L"a folder without iPod_Control is not an iPod");
    const auto empty = ipod::Inspect(root);
    Check(empty.has_value() && empty->classic && !empty->initialized,
          L"an empty iPod is detected, classic, and not initialized");

    ipod::SyncOptions options;
    ipod::SyncResult refused = ipod::Sync({Source(file, "Track")}, root, options, {});
    Check(refused.added == 0 && !refused.errors.empty() &&
              !std::filesystem::exists(root + L"\\iPod_Control\\iTunes\\iTunesDB"),
          L"syncing an empty iPod requires explicit initialization");

    options.initializeIfNeeded = true;
    ipod::SyncResult first = ipod::Sync({Source(file, "Track")}, root, options, {});
    batch.Next(L"the first sync initializes the database and copies the file");
    Check(first.initialized && first.added == 1 && first.databaseWritten,
          L"one track is copied and the iTunesDB is written");
    Check(std::filesystem::exists(root + L"\\iPod_Control\\iTunes\\iTunesDB"),
          L"the iTunesDB exists after the first sync");
    Check(std::filesystem::exists(root + L"\\iPod_Control\\Music\\F00"), L"the F00 directory is available");

    const auto initialized = ipod::Inspect(root);
    Check(initialized.has_value() && initialized->initialized, L"the initialized iPod is recognized");

    auto database = gpod::Itdb::parse(root);
    Check(database && database->tracks.size() == 1 && database->tracks[0]->title == "Track",
          L"the written database round-trips the copied track");

    ipod::SyncResult again = ipod::Sync({Source(file, "Track")}, root, options, {});
    batch.Next(L"a repeated sync leaves the existing track alone");
    Check(again.added == 0 && again.skippedExisting == 1, L"the same metadata and size is skipped as existing");
    Check(std::filesystem::exists(root + L"\\iPod_Control\\iTunes\\iTunesDB.cordinal-backup"),
          L"the existing database is backed up before a later write");

    const std::wstring protectedFile = scratch + L"\\protected.m4p";
    const std::wstring unsupported = scratch + L"\\unsupported.flac";
    Ready(WriteTestBytes(protectedFile, "fake"), L"the protected fixture is written");
    Ready(WriteTestBytes(unsupported, "fake"), L"the unsupported fixture is written");
    ipod::SyncResult skipped = ipod::Sync(
        {Source(protectedFile, "Protected"), Source(unsupported, "Unsupported"), Source(scratch + L"\\gone.mp3", "Gone", true)},
        root, options, {});
    Check(skipped.added == 0 && skipped.skippedProtected == 1 && skipped.skippedUnsupported == 1 &&
              skipped.skippedMissing == 1,
          L"protected, unsupported and missing files are reported separately");

    Check(ipod::IsSupportedAudio("song.MP3") && ipod::IsSupportedAudio("book.m4b") &&
              !ipod::IsSupportedAudio("song.flac"),
          L"classic iPod audio extensions are selected case-insensitively");
    Check(ipod::IsProtectedAudio("song.M4P") && ipod::IsProtectedAudio("book.aax"),
          L"protected purchase extensions are recognized");

    SetEnvironmentVariableW(L"CORDINAL_IPOD_PATH", root.c_str());
    const auto detected = ipod::Detect();
    SetEnvironmentVariableW(L"CORDINAL_IPOD_PATH", nullptr);
    Check(std::any_of(detected.begin(), detected.end(), [&root](const ipod::Device& device) {
              return device.mountpoint == root;
          }),
          L"the explicit mount override is included in detection");

    // Rockbox detection, FAT32-safe folder sync, .m3u8 playlist, and .scrobbler.log import.
    batch.Next(L"Rockbox detection, sync, playlist export, and scrobbler log");
    const std::wstring rbRoot = scratch + L"\\rockbox";
    CreateDirectoryW(rbRoot.c_str(), nullptr);
    CreateDirectoryW((rbRoot + L"\\.rockbox").c_str(), nullptr);
    Ready(WriteTestBytes(rbRoot + L"\\.rockbox\\rockbox-info.txt",
                         "Target: ipodvideo\nVersion: 3.15\n"),
          L"rockbox-info.txt is written");
    Ready(WriteTestBytes(rbRoot + L"\\.scrobbler.log",
                         "#AUDIOSCROBBLER/1.1\n"
                         "#TZ/UTC\n"
                         "#CLIENT/Rockbox ipodvideo 3.15\n"
                         "Boards of Canada\tGeogaddi\tMusic Is Math\t2\t321\tL\t1700000100\n"
                         "Boards of Canada\tGeogaddi\tReady Lets Go\t1\t59\tS\t1700000200\n"
                         "malformed line\n"),
          L".scrobbler.log is written");

    const auto rbDevice = ipod::Inspect(rbRoot);
    Check(rbDevice.has_value() && rbDevice->rockbox && !rbDevice->classic &&
              rbDevice->rockboxVersion == "3.15" && rbDevice->model == "Rockbox (ipodvideo)" &&
              rbDevice->hasScrobblerLog,
          L"a pure Rockbox player is detected with its version, target, and scrobbler log");

    Check(ipod::IsRockboxAudio("track.FLAC") && ipod::IsRockboxAudio("track.opus") &&
              ipod::IsRockboxAudio("track.ogg") && !ipod::IsRockboxAudio("notes.txt"),
          L"Rockbox audio extensions include FLAC, Opus, and Ogg");

    ipod::SourceTrack rbTrack = Source(unsupported, "What: A/Track?...");
    rbTrack.artist = "Artist: One";
    rbTrack.album = "Album*Name.";
    rbTrack.trackNo = 3;
    ipod::SyncOptions rbOpts;
    rbOpts.rockbox = true;
    rbOpts.playlistName = "Road: Trip";
    const ipod::SyncResult rbFirst = ipod::Sync({rbTrack}, rbRoot, rbOpts, {});
    const std::wstring expectedDest =
        rbRoot + L"\\Music\\Artist_ One\\Album_Name\\03 - What_ A_Track_.flac";
    Check(rbFirst.rockbox && rbFirst.added == 1 && rbFirst.playlistWritten &&
              std::filesystem::exists(expectedDest),
          L"Rockbox sync copies FLAC to a FAT32-safe Music/ path and writes the playlist");

    std::string m3u;
    Ready(ReadFileBytes(rbRoot + L"\\Playlists\\Road_ Trip.m3u8", m3u), L"the .m3u8 playlist can be read");
    Check(m3u.find("#EXTM3U\n") == 0 &&
              m3u.find("/Music/Artist_ One/Album_Name/03 - What_ A_Track_.flac\n") != std::string::npos,
          L"the .m3u8 playlist uses Rockbox forward-slash root paths");

    const ipod::SyncResult rbAgain = ipod::Sync({rbTrack}, rbRoot, rbOpts, {});
    Check(rbAgain.added == 0 && rbAgain.skippedExisting == 1 && rbAgain.playlistWritten,
          L"a repeated Rockbox sync skips the existing file and still updates the playlist");

    const std::wstring rbCollisionFile = scratch + L"\\collision.flac";
    Ready(WriteTestBytes(rbCollisionFile, "other bytes"), L"the Rockbox collision fixture is written");
    ipod::SourceTrack rbCollisionTrack = Source(rbCollisionFile, "What: A/Track?...");
    rbCollisionTrack.artist = rbTrack.artist;
    rbCollisionTrack.album = rbTrack.album;
    rbCollisionTrack.trackNo = rbTrack.trackNo;
    const ipod::SyncResult rbCollision = ipod::Sync({rbCollisionTrack}, rbRoot, rbOpts, {});
    Check(rbCollision.added == 1 && std::filesystem::exists(
              rbRoot + L"\\Music\\Artist_ One\\Album_Name\\03 - What_ A_Track_ (2).flac"),
          L"a different song with the same Rockbox path is suffixed instead of overwriting or aliasing");

    const auto scrobbles = ipod::ReadScrobblerLog(rbRoot);
    Check(scrobbles.size() == 2 && scrobbles[0].artist == "Boards of Canada" &&
              scrobbles[0].title == "Music Is Math" && !scrobbles[0].skipped &&
              scrobbles[0].timestamp == 1700000100u && scrobbles[1].skipped,
          L".scrobbler.log entries are parsed with plays, skips, and timestamps");
    Check(ipod::ArchiveScrobblerLog(rbRoot) &&
              !std::filesystem::exists(rbRoot + L"\\.scrobbler.log") &&
              std::filesystem::exists(rbRoot + L"\\.scrobbler.log.imported"),
          L"archiving .scrobbler.log renames it to .scrobbler.log.imported");
    // Rockbox itself heads the log #TZ/UNKNOWN: its stamps are the player's local wall clock, so the play
    // comes back as the UTC moment that reads 1700000100 on this computer's clock.
    Ready(WriteTestBytes(rbRoot + L"\\.scrobbler.log",
                         "#AUDIOSCROBBLER/1.1\r\n#TZ/UNKNOWN\r\n"
                         "Boards of Canada\tGeogaddi\tMusic Is Math\t2\t321\tL\t1700000100\r\n"),
          L"a local-time .scrobbler.log is written");
    const auto localScrobbles = ipod::ReadScrobblerLog(rbRoot);
    std::tm wall{};
    const std::time_t localStamp = localScrobbles.empty() ? 0 : (std::time_t)localScrobbles[0].timestamp;
    Check(localScrobbles.size() == 1 && localtime_s(&wall, &localStamp) == 0 && _mkgmtime(&wall) == 1700000100,
          L".scrobbler.log stamps under #TZ/UNKNOWN are read as local time (%u)",
          localScrobbles.empty() ? 0u : localScrobbles[0].timestamp);

    // Dual-boot classic iPod + Rockbox.
    CreateDirectoryW((root + L"\\.rockbox").c_str(), nullptr);
    const auto dualBoot = ipod::Inspect(root);
    Check(dualBoot.has_value() && dualBoot->classic && dualBoot->rockbox,
          L"a dual-boot iPod reports both classic and Rockbox support");

    std::filesystem::remove_all(rbRoot);
    std::filesystem::remove_all(root);
    DeleteFileW(file.c_str());
    DeleteFileW(protectedFile.c_str());
    DeleteFileW(unsupported.c_str());
}
