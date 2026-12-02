// Classic iPod and Rockbox detection, sync, and .scrobbler.log import.
//
// The classic iPod database work is the pure C++ libgpod subset under src/ipod/gpod. Rockbox
// devices (including dual-boot classic iPods with a .rockbox folder) sync directly to FAT32-safe
// Music/ folders with optional .m3u8 playlists and no iTunesDB. This header keeps Win32 out of
// the worker: the UI captures plain track metadata, the worker copies files and writes the
// database or playlist, and the result comes back as data. iOS devices use an undocumented
// database and are reported as unsupported unless Rockbox is installed.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ipod {

struct Device {
    std::wstring mountpoint;
    std::wstring name;
    std::string model;
    uint64_t capacity = 0, free = 0;
    bool initialized = false;
    bool classic = false;          // classic iTunesDB/iTunesCDB can be written
    bool rockbox = false;          // .rockbox/ directory is present on the mountpoint
    std::string rockboxVersion;    // Version from .rockbox/rockbox-info.txt, if present
    bool hasScrobblerLog = false;  // non-empty .scrobbler.log is present at the root
};

// One entry parsed from Rockbox's /.scrobbler.log (Audioscrobbler Portable Player Log v1.1).
struct ScrobbleEntry {
    std::string artist, album, title;
    uint32_t durationSec = 0;
    uint32_t timestamp = 0;
    bool skipped = false;
};

// Everything the worker needs from one library track, copied on the UI thread.
struct SourceTrack {
    std::wstring path;
    std::string title, artist, album, albumArtist, genre, composer;
    uint64_t size = 0;
    uint32_t durationMs = 0, year = 0;
    uint16_t trackNo = 0, discNo = 0, bitrate = 0, sampleRate = 0;
    uint32_t playCount = 0, skipCount = 0;
    uint8_t rating = 0;
    bool missing = false;
    bool protectedFile = false;
    bool audiobook = false;
};

struct SyncOptions {
    bool initializeIfNeeded = false;
    bool rockbox = false;      // copy to Music/ folders + optional Playlists/<name>.m3u8
    std::string playlistName;  // optional playlist name to write under Playlists/ in Rockbox mode
};

struct SyncResult {
    size_t added = 0, skippedExisting = 0, skippedMissing = 0, skippedProtected = 0,
           skippedUnsupported = 0, failed = 0;
    uint64_t bytesCopied = 0;
    bool initialized = false, databaseWritten = false, playlistWritten = false, rockbox = false,
         cancelled = false;
    std::vector<std::string> errors;
};

// Return false to stop after the current track. `done` counts the track being
// started, `total` is the snapshot size.
using Progress = std::function<bool(size_t done, size_t total, const std::wstring& title)>;

// Enumerates mounted drives and the optional CORDINAL_IPOD_PATH override.
std::vector<Device> Detect();
std::optional<Device> Inspect(const std::wstring& mountpoint);

// Copies the tracks into the master playlist (classic) or Music/ + .m3u8 (Rockbox). The caller
// must pass an iPod or Rockbox mount point and decide explicitly whether an empty classic device
// may be initialized.
SyncResult Sync(const std::vector<SourceTrack>& tracks, const std::wstring& mountpoint,
                const SyncOptions& options, const Progress& progress);

bool IsSupportedAudio(std::wstring_view path);
bool IsSupportedAudio(std::string_view path);
bool IsRockboxAudio(std::wstring_view path);
bool IsRockboxAudio(std::string_view path);
bool IsProtectedAudio(std::wstring_view path);
bool IsProtectedAudio(std::string_view path);

// Parses /.scrobbler.log from a Rockbox device. Malformed lines and other # headers are ignored, and
// timestamps come back in UTC: under "#TZ/UNKNOWN", as Rockbox writes, they are read as local time.
std::vector<ScrobbleEntry> ReadScrobblerLog(const std::wstring& mountpoint);

// Atomically renames /.scrobbler.log to /.scrobbler.log.imported so plays are not imported twice
// while keeping a backup copy on the device.
bool ArchiveScrobblerLog(const std::wstring& mountpoint);

// The libgpod subset's SHA-1, shared so the CD disc id (cdrip.cpp) needs no second copy.
std::array<uint8_t, 20> Sha1(std::string_view bytes);

}  // namespace ipod
