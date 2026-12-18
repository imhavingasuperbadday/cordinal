// Classic iPod detection and iTunesDB sync. See ipod.h for the ownership split.
#include "ipod.h"

#include "library.h"  // ToUtf8/FromUtf8, shared with the rest of cordinal
#include "sort.h"

#include <gpod/error.hpp>
#include <gpod/fileops.hpp>
#include <gpod/hash.hpp>
#include <gpod/model.hpp>
#include <gpod/paths.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <limits>
#include <memory>
#include <string_view>
#include <system_error>
#include <unordered_set>

#ifdef _WIN32
#include <windows.h>
#endif

namespace ipod {
namespace {

using namespace gpod::fs;

std::wstring Wide(const path& value) {
    return value.wstring();
}

std::string LowerExtension(const path& value) {
    std::string extension = value.extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return extension;
}

bool IsClassicAudioExtension(std::string_view extension) {
    return extension == ".mp3" || extension == ".m4a" || extension == ".m4b" ||
           extension == ".aac" || extension == ".wav" || extension == ".aiff" ||
           extension == ".aif" || extension == ".alac";
}

bool IsRockboxAudioExtension(std::string_view extension) {
    if (IsClassicAudioExtension(extension)) return true;
    return extension == ".flac" || extension == ".ogg" || extension == ".oga" ||
           extension == ".opus" || extension == ".wv" || extension == ".ape" ||
           extension == ".mpc" || extension == ".mp+" || extension == ".mpp" ||
           extension == ".tta" || extension == ".spx" || extension == ".wma" ||
           extension == ".mod" || extension == ".s3m" || extension == ".xm" ||
           extension == ".it" || extension == ".sid" || extension == ".spc" ||
           extension == ".nsf" || extension == ".gbs" || extension == ".vgm" ||
           extension == ".vgz" || extension == ".mid" || extension == ".midi";
}

std::FILE* OpenFile(const path& file, bool write) {
    std::FILE* stream = nullptr;
#ifdef _WIN32
    _wfopen_s(&stream, file.c_str(), write ? L"wb" : L"rb");
#else
    stream = std::fopen(file.c_str(), write ? "wb" : "rb");
#endif
    return stream;
}

bool SameContents(const path& left, const path& right) {
    std::FILE* a = OpenFile(left, false);
    std::FILE* b = OpenFile(right, false);
    bool same = a && b;
    char bufA[65536], bufB[65536];
    while (same) {
        const size_t na = std::fread(bufA, 1, sizeof(bufA), a);
        const size_t nb = std::fread(bufB, 1, sizeof(bufB), b);
        if (na != nb || (na && std::memcmp(bufA, bufB, na) != 0)) same = false;
        if (!same || na == 0) break;
    }
    if (a) std::fclose(a);
    if (b) std::fclose(b);
    return same;
}

bool ReadSmallFile(const path& file, size_t maxBytes, std::string& out) {
    out.clear();
    std::FILE* stream = OpenFile(file, false);
    if (!stream) return false;
    char buf[4096];
    while (out.size() < maxBytes) {
        const size_t want = std::min(sizeof(buf), maxBytes - out.size());
        const size_t got = std::fread(buf, 1, want, stream);
        if (got == 0) break;
        out.append(buf, got);
    }
    const bool ok = !std::ferror(stream);
    std::fclose(stream);
    return ok;
}

bool WriteFileAtomic(const path& target, std::string_view bytes, std::error_code& ec) {
    ec.clear();
    const path temp(target.wstring() + L".tmp");
    std::FILE* stream = OpenFile(temp, true);
    if (!stream) {
        ec = std::make_error_code(std::errc::io_error);
        return false;
    }
    const bool wrote = bytes.empty() || std::fwrite(bytes.data(), 1, bytes.size(), stream) == bytes.size();
    const bool flushed = wrote && std::fflush(stream) == 0;
    const bool closed = std::fclose(stream) == 0;
    if (!flushed || !closed) {
        std::error_code rmError;
        remove(temp, rmError);
        ec = std::make_error_code(std::errc::io_error);
        return false;
    }
    gpod::fs::rename(temp, target, ec);
    if (ec) {
        std::error_code rmError;
        remove(temp, rmError);
        return false;
    }
    return true;
}

std::string TrimAscii(std::string_view text) {
    size_t start = 0, end = text.size();
    while (start < end && (text[start] == ' ' || text[start] == '\t' || text[start] == '\r' || text[start] == '\n'))
        ++start;
    while (end > start && (text[end - 1] == ' ' || text[end - 1] == '\t' || text[end - 1] == '\r' || text[end - 1] == '\n'))
        --end;
    return std::string(text.substr(start, end - start));
}

void ReadRockboxInfo(const path& mountpoint, std::string& target, std::string& version) {
    std::string text;
    if (!ReadSmallFile(mountpoint / ".rockbox" / "rockbox-info.txt", 8192, text)) return;
    size_t pos = 0;
    while (pos < text.size()) {
        const size_t nl = text.find('\n', pos);
        const std::string_view line = nl == std::string::npos
                                          ? std::string_view(text).substr(pos)
                                          : std::string_view(text).substr(pos, nl - pos);
        pos = nl == std::string::npos ? text.size() : nl + 1;
        const size_t colon = line.find(':');
        if (colon == std::string_view::npos) continue;
        const std::string key = TrimAscii(line.substr(0, colon));
        const std::string val = TrimAscii(line.substr(colon + 1));
        if (key == "Target" && !val.empty()) target = val;
        else if (key == "Version" && !val.empty()) version = val;
    }
}

bool IsReservedFatName(std::string_view name) {
    std::string upper;
    upper.reserve(name.size());
    for (char c : name) {
        if (c == '.') break;
        upper.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
    }
    if (upper == "CON" || upper == "PRN" || upper == "AUX" || upper == "NUL") return true;
    if (upper.size() == 4 && (upper.compare(0, 3, "COM") == 0 || upper.compare(0, 3, "LPT") == 0) &&
        upper[3] >= '1' && upper[3] <= '9') {
        return true;
    }
    return false;
}

// Clamps UTF-8 to at most `maxBytes` without splitting a multibyte code point.
std::string ClampUtf8(std::string text, size_t maxBytes) {
    if (text.size() <= maxBytes) return text;
    size_t cut = maxBytes;
    while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80) --cut;
    text.resize(cut);
    return text;
}

// FAT32-safe single path component (no slashes, illegal chars, trailing dots/spaces, or DOS names).
std::string SanitizeFat32(std::string_view raw, std::string_view fallback, size_t maxBytes = 96) {
    std::string out;
    out.reserve(std::min(raw.size(), maxBytes));
    for (unsigned char c : raw) {
        if (c < 0x20 || c == '<' || c == '>' || c == ':' || c == '"' || c == '/' || c == '\\' ||
            c == '|' || c == '?' || c == '*') {
            out.push_back('_');
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    out = ClampUtf8(std::move(out), maxBytes);
    while (!out.empty() && (out.front() == ' ' || out.front() == '\t')) out.erase(out.begin());
    while (!out.empty() && (out.back() == ' ' || out.back() == '\t' || out.back() == '.')) out.pop_back();
    if (out.empty()) out = std::string(fallback);
    if (IsReservedFatName(out)) out.push_back('_');
    return out;
}

std::string LowerAscii(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

bool ParseUint32(std::string_view text, uint32_t& out) {
    if (text.empty()) return false;
    uint64_t val = 0;
    for (char c : text) {
        if (c < '0' || c > '9') return false;
        val = val * 10 + static_cast<uint64_t>(c - '0');
        if (val > std::numeric_limits<uint32_t>::max()) return false;
    }
    out = static_cast<uint32_t>(val);
    return true;
}

std::string FileTypeName(const path& value) {
    const std::string extension = LowerExtension(value);
    if (extension == ".mp3") return "MP3";
    if (extension == ".wav") return "WAV";
    if (extension == ".aiff" || extension == ".aif") return "AIFF";
    if (extension == ".m4b") return "AAC audiobook";
    return "AAC";
}

std::string ModelName(const gpod::IpodInfo& info) {
    std::string name(gpod::to_string(info.generation));
    if (info.model != gpod::IpodModel::Invalid && info.model != gpod::IpodModel::Unknown) {
        name += " / ";
        name += gpod::to_string(info.model);
    }
    return name;
}

#ifdef _WIN32
std::wstring VolumeLabel(const path& mountpoint) {
    wchar_t label[MAX_PATH + 1]{};
    if (GetVolumeInformationW(mountpoint.c_str(), label, static_cast<DWORD>(std::size(label)),
                              nullptr, nullptr, nullptr, nullptr, 0) != 0 &&
        label[0] != L'\0') {
        return label;
    }
    return {};
}
#else
std::wstring VolumeLabel(const path&) { return {}; }
#endif

bool SameFile(const path& path, std::error_code& error) {
    return is_regular_file(path, error) && !error;
}

// libgpod has already copied the media file; this is the rollback list for a database write
// that fails afterwards, so an interrupted sync does not leave unindexed files behind.
void RemoveCopiedFiles(const std::vector<path>& files) {
    std::error_code error;
    for (const path& file : files) remove(file, error);
}

bool ExistingTrackMatches(const gpod::Track& existing, const SourceTrack& source, uint64_t size) {
    return existing.title == source.title && existing.artist == source.artist &&
           existing.album == source.album &&
           existing.size == static_cast<std::uint32_t>(
                                std::min<std::uint64_t>(
                                    size, std::numeric_limits<std::uint32_t>::max()));
}

void Error(SyncResult& result, std::string text) {
    result.errors.push_back(std::move(text));
}

}  // namespace

bool IsSupportedAudio(std::wstring_view file) {
    return IsClassicAudioExtension(LowerExtension(path(file)));
}

bool IsSupportedAudio(std::string_view file) {
    return IsClassicAudioExtension(LowerExtension(path(file)));
}

bool IsRockboxAudio(std::wstring_view file) {
    return IsRockboxAudioExtension(LowerExtension(path(file)));
}

bool IsRockboxAudio(std::string_view file) {
    return IsRockboxAudioExtension(LowerExtension(path(file)));
}

bool IsProtectedAudio(std::wstring_view file) {
    const std::string extension = LowerExtension(path(file));
    return extension == ".m4p" || extension == ".aa" || extension == ".aax";
}

bool IsProtectedAudio(std::string_view file) {
    const std::string extension = LowerExtension(path(file));
    return extension == ".m4p" || extension == ".aa" || extension == ".aax";
}

std::optional<Device> Inspect(const std::wstring& mountpointStr) {
    const path mountpoint(mountpointStr);
    std::error_code error;
    if (mountpoint.empty()) return std::nullopt;
    const bool hasIpodControl = is_directory(mountpoint / "iPod_Control", error);
    error.clear();
    const bool hasRockbox = is_directory(mountpoint / ".rockbox", error);
    if (!hasIpodControl && !hasRockbox) return std::nullopt;

    Device result;
    result.mountpoint = mountpoint.wstring();
    result.rockbox = hasRockbox;
    if (hasIpodControl) {
        result.initialized = is_regular_file(gpod::itunesdb_path(mountpoint), error) ||
                             is_regular_file(gpod::itunescdb_path(mountpoint), error);
        gpod::Device device;
        try {
            device.set_mountpoint(mountpoint);
            const gpod::IpodInfo info = device.ipod_info();
            result.model = ModelName(info);
            result.classic = !device.supports_sqlite_db();
            if (const auto storage = device.storage_info()) {
                result.capacity = storage->capacity;
                result.free = storage->free;
            }
        } catch (const std::exception&) {
            result.model = "Unknown iPod";
            result.classic = false;
        }
    }
    if (hasRockbox) {
        std::string target, version;
        ReadRockboxInfo(mountpoint, target, version);
        result.rockboxVersion = std::move(version);
        if (result.model.empty()) {
            result.model = target.empty() ? "Rockbox" : ("Rockbox (" + target + ")");
        }
        error.clear();
        const path scrobbler = mountpoint / ".scrobbler.log";
        if (is_regular_file(scrobbler, error) && !error) {
            const uint64_t bytes = file_size(scrobbler, error);
            result.hasScrobblerLog = !error && bytes > 0;
        }
    }
    if (result.capacity == 0) {
        error.clear();
        const auto spaceInfo = space(mountpoint, error);
        if (!error) {
            result.capacity = spaceInfo.capacity;
            result.free = spaceInfo.available;
        }
    }
    result.name = VolumeLabel(mountpoint);
    if (result.name.empty()) result.name = Wide(mountpoint.filename());
    if (result.name.empty()) result.name = hasRockbox && !hasIpodControl ? L"Rockbox" : L"iPod";
    return result;
}

std::vector<Device> Detect() {
    std::vector<Device> devices;
    const auto consider = [&devices](const path& root) {
        if (const auto device = Inspect(root.wstring())) {
            const bool duplicate = std::any_of(
                devices.begin(), devices.end(), [&device](const Device& existing) {
                    return existing.mountpoint == device->mountpoint;
                });
            if (!duplicate) devices.push_back(*device);
        }
    };
#ifdef _WIN32
    const DWORD mask = GetLogicalDrives();
    for (int index = 0; index < 26; ++index) {
        if ((mask & (1UL << static_cast<unsigned>(index))) == 0) continue;
        wchar_t root[] = {static_cast<wchar_t>(L'A' + index), L':', L'\\', L'\0'};
        const UINT type = GetDriveTypeW(root);
        if (type == DRIVE_REMOVABLE || type == DRIVE_FIXED || type == DRIVE_REMOTE) consider(root);
    }
    wchar_t manual[32768]{};
    const DWORD length = GetEnvironmentVariableW(L"CORDINAL_IPOD_PATH", manual,
                                                 static_cast<DWORD>(std::size(manual)));
    if (length > 0 && length < std::size(manual)) consider(path(manual));
#else
    // Linux mounts removable media below one of these roots, usually with a user-name
    // directory in between (/media/<user>/<label>). Walk those two levels.
    for (const char* base : {"/media", "/mnt", "/run/media", "/Volumes"}) {
        std::error_code error;
        for (const auto& entry : directory_iterator(base, error)) {
            if (!entry.is_directory(error)) continue;
            consider(entry.path());
            std::error_code childError;
            for (const auto& child : directory_iterator(entry.path(), childError)) {
                if (child.is_directory(childError)) consider(child.path());
            }
        }
    }
#endif
    SortObjects(devices.begin(), devices.end(), [](const Device& left, const Device& right) {
        return left.mountpoint < right.mountpoint;
    });
    return devices;
}

SyncResult SyncRockbox(const std::vector<SourceTrack>& tracks, const path& mountpoint,
                       const Device& device, const SyncOptions& options, const Progress& progress) {
    SyncResult result;
    result.rockbox = true;
    result.initialized = true;
    if (!device.rockbox) {
        Error(result, "The selected device does not have a .rockbox folder");
        return result;
    }

    uint64_t freeBytes = device.free;
    std::unordered_set<std::string> claimedLower;
    std::vector<std::string> playlistEntries;
    playlistEntries.reserve(tracks.size());

    for (size_t index = 0; index < tracks.size(); ++index) {
        const SourceTrack& source = tracks[index];
        const path sourcePath(source.path);
        if (progress && !progress(index, tracks.size(), Wide(sourcePath.filename()))) {
            result.cancelled = true;
            break;
        }
        std::error_code error;
        if (source.missing || !SameFile(sourcePath, error)) {
            ++result.skippedMissing;
            Error(result, "Missing: " + ToUtf8(source.path));
            continue;
        }
        if (source.protectedFile || IsProtectedAudio(source.path)) {
            ++result.skippedProtected;
            Error(result, "Protected purchase was not copied: " + source.title);
            continue;
        }
        if (!IsRockboxAudio(source.path)) {
            ++result.skippedUnsupported;
            Error(result, "Not supported by Rockbox: " + ToUtf8(source.path));
            continue;
        }
        std::error_code sizeError;
        const uint64_t byteCount = file_size(sourcePath, sizeError);
        const uint64_t size = sizeError ? source.size : byteCount;

        const std::string artist = SanitizeFat32(
            !source.albumArtist.empty() ? source.albumArtist : source.artist, "Unknown Artist", 64);
        const std::string album = SanitizeFat32(source.album, "Unknown Album", 64);
        std::string stem;
        if (source.discNo > 1 && source.trackNo > 0) {
            char prefix[24];
            std::snprintf(prefix, sizeof(prefix), "%u-%02u - ", static_cast<unsigned>(source.discNo),
                          static_cast<unsigned>(source.trackNo));
            stem = prefix;
        } else if (source.trackNo > 0) {
            char prefix[16];
            std::snprintf(prefix, sizeof(prefix), "%02u - ", static_cast<unsigned>(source.trackNo));
            stem = prefix;
        }
        const std::string title = SanitizeFat32(source.title, "Track", 80);
        stem += title;
        const std::string ext = LowerExtension(sourcePath);

        // Avoid collisions within this batch and with unrelated files already on the player. Only an
        // existing file with identical contents counts as already synced; never overwrite another
        // song just because its name matches.
        const path destDir = mountpoint / "Music" / artist / album;
        std::string fileName, relKey, m3uPath;
        path destFile;
        bool alreadyThere = false, choseName = false;
        for (int suffix = 1; suffix <= 999; ++suffix) {
            fileName = suffix == 1 ? stem + ext : stem + " (" + std::to_string(suffix) + ")" + ext;
            relKey = LowerAscii("Music/" + artist + "/" + album + "/" + fileName);
            if (claimedLower.count(relKey)) continue;
            destFile = destDir / fileName;
            std::error_code existErr;
            if (is_regular_file(destFile, existErr) && !existErr) {
                std::error_code destSizeErr;
                if (file_size(destFile, destSizeErr) == size && !destSizeErr && SameContents(sourcePath, destFile)) {
                    alreadyThere = true;
                    claimedLower.insert(relKey);
                    choseName = true;
                    break;
                }
                continue;
            }
            claimedLower.insert(relKey);
            choseName = true;
            break;
        }
        if (!choseName) {
            ++result.failed;
            Error(result, "Too many files with the same name for " + source.title);
            continue;
        }
        m3uPath = "/Music/" + artist + "/" + album + "/" + fileName;
        if (alreadyThere) {
            ++result.skippedExisting;
            playlistEntries.push_back(m3uPath);
            continue;
        }

        if (freeBytes != 0 && size + (1u << 20) > freeBytes) {
            ++result.failed;
            Error(result, "Not enough free space for " + source.title);
            break;
        }

        create_directories(destDir, error);
        if (error) {
            ++result.failed;
            Error(result, "Could not create folder for " + source.title + ": " + error.message());
            continue;
        }

        // Write to a sibling .part file and rename when complete so an unplugged player never keeps
        // a truncated file under its real name.
        const path partFile(destFile.wstring() + L".part");
        copy_file(sourcePath, partFile, copy_options::overwrite_existing, error);
        if (error) {
            std::error_code rmErr;
            remove(partFile, rmErr);
            ++result.failed;
            Error(result, "Could not copy " + source.title + ": " + error.message());
            continue;
        }
        gpod::fs::rename(partFile, destFile, error);
        if (error) {
            std::error_code rmErr;
            remove(partFile, rmErr);
            ++result.failed;
            Error(result, "Could not finish " + source.title + ": " + error.message());
            continue;
        }

        playlistEntries.push_back(m3uPath);
        ++result.added;
        result.bytesCopied += size;
        freeBytes = size + (1u << 20) >= freeBytes ? 0 : freeBytes - size - (1u << 20);
    }

    if (!result.cancelled && !options.playlistName.empty() && !playlistEntries.empty()) {
        std::error_code error;
        const path playlistsDir = mountpoint / "Playlists";
        create_directories(playlistsDir, error);
        if (!error) {
            const std::string safeName = SanitizeFat32(options.playlistName, "cordinal", 80);
            std::string body = "#EXTM3U\n";
            for (const std::string& entry : playlistEntries) {
                body += entry;
                body.push_back('\n');
            }
            if (WriteFileAtomic(playlistsDir / (safeName + ".m3u8"), body, error)) {
                result.playlistWritten = true;
            } else {
                Error(result, "Could not write playlist " + safeName + ".m3u8");
            }
        } else {
            Error(result, "Could not create Playlists folder: " + error.message());
        }
    }

    return result;
}

SyncResult Sync(const std::vector<SourceTrack>& tracks, const std::wstring& mountpointStr,
                const SyncOptions& options, const Progress& progress) {
    const path mountpoint(mountpointStr);
    SyncResult result;
    const auto device = Inspect(mountpointStr);
    if (!device) {
        Error(result, "The selected folder is not an iPod or Rockbox player");
        return result;
    }
    if (options.rockbox) {
        return SyncRockbox(tracks, mountpoint, *device, options, progress);
    }
    if (!device->classic) {
        Error(result, "This is an iOS or SQLite iPod; its music database cannot be written here");
        return result;
    }
    std::error_code error;
    if (!device->initialized && !options.initializeIfNeeded) {
        Error(result, "This iPod has no iTunes database yet; enable initialization first");
        return result;
    }

    result.initialized = true;
    if (!device->initialized) {
        create_directories(gpod::itunes_dir(mountpoint), error);
        create_directories(gpod::music_dir(mountpoint), error);
        create_directories(gpod::device_dir(mountpoint), error);
        for (int index = 0; index < 20; ++index) {
            char name[8];
            std::snprintf(name, sizeof(name), "F%02d", index);
            create_directories(gpod::music_dir(mountpoint) / name, error);
        }
        if (error) {
            Error(result, "Could not create the iPod folder layout: " + error.message());
            return result;
        }
    }

    // Back up the database once, before changing anything. libgpod writes atomically, but a
    // corrupt or unsupported database is easier to recover with the previous file beside it.
    // A device may have only the compressed iTunesCDB; missing files are not an error.
    if (device->initialized) {
        std::error_code existsError;
        const path database = gpod::itunesdb_path(mountpoint);
        if (is_regular_file(database, existsError)) {
            copy_file(database, gpod::itunes_dir(mountpoint) / "iTunesDB.cordinal-backup",
                      copy_options::overwrite_existing, error);
        } else if (existsError != std::errc::no_such_file_or_directory) {
            error = existsError;
        }
        if (!error) {
            const path compressed = gpod::itunescdb_path(mountpoint);
            if (is_regular_file(compressed, existsError)) {
                copy_file(compressed, gpod::itunes_dir(mountpoint) / "iTunesCDB.cordinal-backup",
                          copy_options::overwrite_existing, error);
            } else if (existsError != std::errc::no_such_file_or_directory) {
                error = existsError;
            }
        }
        if (error) {
            Error(result, "Could not back up the iPod database: " + error.message());
            return result;
        }
    }

    std::unique_ptr<gpod::Itdb> database;
    try {
        database = device->initialized ? gpod::Itdb::parse(mountpoint) : gpod::Itdb::create();
        if (!database) {
            Error(result, "Could not read the iPod database");
            return result;
        }
        if (!device->initialized) {
            database->set_mountpoint(mountpoint);
            auto master = std::make_unique<gpod::Playlist>();
            master->name = "iPod";
            master->set_master();
            database->add_playlist(std::move(master));
        }
    } catch (const std::exception& exception) {
        Error(result, std::string("Could not open the iPod database: ") + exception.what());
        return result;
    }

    gpod::Playlist* master = database->master_playlist();
    if (master == nullptr) {
        auto playlist = std::make_unique<gpod::Playlist>();
        playlist->name = "iPod";
        playlist->set_master();
        master = database->add_playlist(std::move(playlist));
    }

    uint64_t freeBytes = device->free;
    bool changed = !device->initialized;
    std::vector<path> copied;
    for (size_t index = 0; index < tracks.size(); ++index) {
        const SourceTrack& source = tracks[index];
        const path sourcePath(source.path);
        if (progress && !progress(index, tracks.size(), Wide(sourcePath.filename()))) {
            result.cancelled = true;
            break;
        }
        if (source.missing || !SameFile(sourcePath, error)) {
            ++result.skippedMissing;
            Error(result, "Missing: " + ToUtf8(source.path));
            continue;
        }
        if (source.protectedFile || IsProtectedAudio(source.path)) {
            ++result.skippedProtected;
            Error(result, "Protected purchase was not copied: " + source.title);
            continue;
        }
        if (!IsSupportedAudio(source.path)) {
            ++result.skippedUnsupported;
            Error(result, "Not supported by classic iPods: " + ToUtf8(source.path));
            continue;
        }
        std::error_code sizeError;
        const uint64_t byteCount = file_size(sourcePath, sizeError);
        const uint64_t size = sizeError ? source.size : byteCount;
        if (std::any_of(database->tracks.begin(), database->tracks.end(),
                        [&source, size](const std::unique_ptr<gpod::Track>& existing) {
                            return ExistingTrackMatches(*existing, source, size);
                        })) {
            ++result.skippedExisting;
            continue;
        }
        if (size > std::numeric_limits<std::uint32_t>::max()) {
            ++result.skippedUnsupported;
            Error(result, "File is too large for an iTunesDB entry: " + source.title);
            continue;
        }
        // Keep a little room for the database and filesystem metadata.
        if (freeBytes != 0 && size + (1u << 20) > freeBytes) {
            ++result.failed;
            Error(result, "Not enough free space for " + source.title);
            break;
        }

        auto destination = std::make_unique<gpod::Track>();
        destination->title = source.title;
        destination->artist = source.artist;
        destination->album = source.album;
        destination->albumartist = source.albumArtist;
        destination->genre = source.genre;
        destination->composer = source.composer;
        destination->tracklen = static_cast<std::int32_t>(
            std::min<std::uint64_t>(source.durationMs,
                                    static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max())));
        destination->track_nr = static_cast<std::int32_t>(source.trackNo);
        destination->cd_nr = static_cast<std::int32_t>(source.discNo);
        destination->year = static_cast<std::int32_t>(source.year);
        destination->bitrate = static_cast<std::int32_t>(
            std::min<std::uint32_t>(source.bitrate, static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max())));
        destination->samplerate = source.sampleRate;
        destination->rating = std::min<uint32_t>(source.rating, 100);
        destination->playcount = source.playCount;
        destination->skipcount = source.skipCount;
        destination->filetype = FileTypeName(sourcePath);
        destination->mediatype = source.audiobook ? gpod::Mediatype::Audiobook : gpod::Mediatype::Audio;
        destination->time_added = std::time(nullptr);
        destination->time_modified = destination->time_added;
        gpod::Track* added = database->add_track(std::move(destination));
        try {
            gpod::copy_track_to_ipod(*added, sourcePath);
        } catch (const std::exception& exception) {
            database->remove_track(added);
            ++result.failed;
            Error(result, "Could not copy " + source.title + ": " + exception.what());
            continue;
        }
        master->add_track(added);
        copied.push_back(added->filename_on_ipod());
        ++result.added;
        result.bytesCopied += size;
        freeBytes = size + (1u << 20) >= freeBytes ? 0 : freeBytes - size - (1u << 20);
        changed = true;
    }

    if (result.cancelled && result.added == 0) changed = false;
    if (changed) {
        try {
            database->write();
            result.databaseWritten = true;
        } catch (const std::exception& exception) {
            Error(result, std::string("Could not write the iPod database: ") + exception.what());
            RemoveCopiedFiles(copied);
            return result;
        }
        // The database now references the copied files, so a rename failure must not delete them.
        try {
            gpod::rename_files(mountpoint);
        } catch (const std::exception& exception) {
            Error(result, std::string("The database was written, but file names were not normalized: ") +
                               exception.what());
        }
    }
    return result;
}

// A wall-clock time counted as if it were UTC, as a player that doesn't know its time zone stamps it, as
// the UTC moment that wall clock names here.
static uint32_t LocalWallClockToUtc(uint32_t wall) {
    const std::time_t t = static_cast<std::time_t>(wall);
    std::tm fields{};
#ifdef _WIN32
    if (gmtime_s(&fields, &t) != 0) return wall;
#else
    if (!gmtime_r(&t, &fields)) return wall;
#endif
    fields.tm_isdst = -1;  // whether summer time applied then, as the local rules say
    const std::time_t utc = std::mktime(&fields);
    return utc <= 0 || utc > static_cast<std::time_t>(std::numeric_limits<uint32_t>::max()) ? wall
                                                                                           : static_cast<uint32_t>(utc);
}

std::vector<ScrobbleEntry> ReadScrobblerLog(const std::wstring& mountpointStr) {
    std::vector<ScrobbleEntry> entries;
    // Rockbox heads its log "#TZ/UNKNOWN": the player keeps local time, so its stamps are this computer's
    // wall clock, not UTC. Only "#TZ/UTC" means what it says.
    bool utc = false;
    std::string text;
    if (!ReadSmallFile(path(mountpointStr) / ".scrobbler.log", 4u << 20, text)) return entries;
    size_t pos = 0;
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB && static_cast<unsigned char>(text[2]) == 0xBF) {
        pos = 3;
    }
    while (pos < text.size()) {
        const size_t nl = text.find('\n', pos);
        std::string_view line = nl == std::string::npos
                                    ? std::string_view(text).substr(pos)
                                    : std::string_view(text).substr(pos, nl - pos);
        pos = nl == std::string::npos ? text.size() : nl + 1;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (line.starts_with("#TZ/")) utc = line.substr(4) == "UTC";
        if (line.empty() || line.front() == '#') continue;

        // Tab-separated: artist, album, title, trackNo, durationSec, rating (L|S), timestamp[, mbid]
        std::string_view fields[7];
        size_t start = 0;
        int count = 0;
        while (count < 7) {
            const size_t tab = line.find('\t', start);
            if (tab == std::string_view::npos) {
                fields[count++] = line.substr(start);
                break;
            }
            fields[count++] = line.substr(start, tab - start);
            start = tab + 1;
        }
        if (count < 7) continue;
        if (fields[5] != "L" && fields[5] != "S") continue;
        uint32_t duration = 0, timestamp = 0;
        if (!ParseUint32(fields[4], duration) || !ParseUint32(fields[6], timestamp)) continue;
        if (fields[2].empty() || timestamp == 0) continue;

        ScrobbleEntry entry;
        entry.artist = std::string(fields[0]);
        entry.album = std::string(fields[1]);
        entry.title = std::string(fields[2]);
        entry.durationSec = duration;
        entry.timestamp = utc ? timestamp : LocalWallClockToUtc(timestamp);
        entry.skipped = fields[5] == "S";
        entries.push_back(std::move(entry));
    }
    return entries;
}

bool ArchiveScrobblerLog(const std::wstring& mountpointStr) {
    const path mountpoint(mountpointStr);
    const path log = mountpoint / ".scrobbler.log";
    std::error_code ec;
    if (!is_regular_file(log, ec) || ec) return false;
    gpod::fs::rename(log, mountpoint / ".scrobbler.log.imported", ec);
    return !ec;
}

std::array<uint8_t, 20> Sha1(std::string_view bytes) {
    gpod::Sha1 sha;
    sha.update(bytes.data(), bytes.size());
    return sha.finish();
}

}  // namespace ipod
