#include "gpod/fileops.hpp"

#include "gpod/error.hpp"
#include "gpod/paths.hpp"
#include "gpod/sysinfo.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <random>
#include <string_view>
#include <system_error>

namespace gpod {
namespace {

gpod::fs::path resolve_existing(const gpod::fs::path& directory,
                                       std::string_view name) {
    std::error_code ec;
    const gpod::fs::path exact = directory / name;
    if (gpod::fs::exists(exact, ec)) {
        return exact;
    }

    std::string lowered(name);
    std::transform(lowered.begin(), lowered.end(), lowered.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    const gpod::fs::path lower = directory / lowered;
    if (gpod::fs::exists(lower, ec)) {
        return lower;
    }

    for (const auto& entry : gpod::fs::directory_iterator(directory, ec)) {
        std::string candidate = entry.path().filename().string();
        std::transform(candidate.begin(), candidate.end(), candidate.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (candidate == lowered) {
            return entry.path();
        }
    }
    return {};
}

std::string lowercase_extension(const gpod::fs::path& source) {
    std::string suffix = source.extension().string();
    std::transform(suffix.begin(), suffix.end(), suffix.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return suffix;
}

std::uint32_t filetype_marker(const gpod::fs::path& destination) {
    std::string suffix = destination.extension().string();
    std::uint32_t marker = 0;
    for (std::size_t i = 1; i <= 4; ++i) {
        marker <<= 8;
        unsigned char c = ' ';
        if (suffix.size() > i) {
            c = static_cast<unsigned char>(suffix[i]);
        }
        marker |= static_cast<std::uint32_t>(std::toupper(c));
    }
    return marker;
}

gpod::fs::path choose_destination(const gpod::fs::path& mountpoint,
                                         int directory_count,
                                         const gpod::fs::path& source) {
    if (directory_count <= 0) {
        fail(ErrorCode::NotFound, "no F.. directories found in " +
                                      music_dir(mountpoint).string());
    }

    // Not a thread_local engine: its 5,000 bytes would be allocated for every thread in the process.
    std::random_device generator;
    std::uniform_int_distribution<int> directory_distribution(0, directory_count - 1);
    const int directory = directory_distribution(generator);
    char dir_name[16];
    std::snprintf(dir_name, sizeof(dir_name), "F%02d", directory);
    const gpod::fs::path parent = music_dir(mountpoint) / dir_name;

    const std::string suffix = lowercase_extension(source);
    std::uniform_int_distribution<int> number_distribution(0, 899999);
    int number = number_distribution(generator);
    for (int attempt = 0; attempt < 1'000'000; ++attempt) {
        char name_buf[32];
        std::snprintf(name_buf, sizeof(name_buf), "libgpod%06d", (number + attempt) % 1'000'000);
        const gpod::fs::path candidate = parent / (std::string(name_buf) + suffix);
        std::error_code ec;
        if (!gpod::fs::exists(candidate, ec)) {
            return candidate;
        }
    }
    fail(ErrorCode::Io, "could not find a free filename in " + parent.string());
}

}  // namespace

void copy_file(const gpod::fs::path& from, const gpod::fs::path& to) {
#ifdef _WIN32
    std::FILE* input = nullptr;
    _wfopen_s(&input, from.c_str(), L"rb");
#else
    std::FILE* input = std::fopen(from.c_str(), "rb");
#endif
    if (!input) {
        fail(ErrorCode::NotFound, "could not open '" + from.string() + "' for reading");
    }
#ifdef _WIN32
    std::FILE* output = nullptr;
    _wfopen_s(&output, to.c_str(), L"wb");
#else
    std::FILE* output = std::fopen(to.c_str(), "wb");
#endif
    if (!output) {
        std::fclose(input);
        fail(ErrorCode::Io, "could not open '" + to.string() + "' for writing");
    }

    std::vector<char> buffer(64 * 1024);
    bool read_err = false, write_err = false;
    for (;;) {
        const std::size_t count = std::fread(buffer.data(), 1, buffer.size(), input);
        if (count > 0 && std::fwrite(buffer.data(), 1, count, output) != count) {
            write_err = true;
            break;
        }
        if (count < buffer.size()) {
            read_err = std::ferror(input) != 0;
            break;
        }
    }
    std::fclose(input);
    const bool close_err = std::fclose(output) != 0;
    if (write_err || read_err || close_err) {
        std::error_code ec;
        gpod::fs::remove(to, ec);
        if (write_err) fail(ErrorCode::Io, "error writing '" + to.string() + "'");
        if (read_err) fail(ErrorCode::Io, "error reading '" + from.string() + "'");
        fail(ErrorCode::Io, "error closing '" + to.string() + "'");
    }
}

int musicdir_count(const gpod::fs::path& mountpoint) {
    return static_cast<int>(count_musicdirs(mountpoint));
}

int musicdir_count(Device& device) {
    if (device.musicdirs <= 0) {
        device.musicdirs = musicdir_count(device.mountpoint);
    }
    return device.musicdirs;
}

gpod::fs::path destination_filename(Track& track, const gpod::fs::path& source) {
    if (!track.ipod_path.empty()) {
        return track.filename_on_ipod();
    }
    if (track.itdb == nullptr || track.itdb->device == nullptr ||
        track.itdb->device->mountpoint.empty()) {
        fail(ErrorCode::NotFound, "mountpoint not set");
    }
    return choose_destination(track.itdb->device->mountpoint, musicdir_count(*track.itdb->device),
                              source);
}

gpod::fs::path destination_filename(const gpod::fs::path& mountpoint,
                                           const gpod::fs::path& source) {
    return choose_destination(mountpoint, musicdir_count(mountpoint), source);
}

Track& finalize_track(Track& track, const gpod::fs::path& destination,
                      const gpod::fs::path& mountpoint) {
    std::error_code ec;
    const auto size = gpod::fs::file_size(destination, ec);
    if (ec) {
        fail(ErrorCode::NotFound,
             "'" + destination.string() + "' could not be accessed");
    }

    const gpod::fs::path relative = destination.lexically_relative(mountpoint);
    const std::string relative_text = relative.generic_string();
    if (relative.empty() || relative_text == ".." || relative_text.starts_with("../") ||
        relative.is_absolute()) {
        fail(ErrorCode::Corrupt, "destination file '" + destination.string() +
                                     "' is not inside the iPod mountpoint");
    }

    track.transferred = true;
    track.size = static_cast<std::uint32_t>(std::min<std::uint64_t>(
        size, std::numeric_limits<std::uint32_t>::max()));
    track.filetype_marker = filetype_marker(destination);
    track.ipod_path = "/" + fs_path_to_ipod(relative);
    return track;
}

std::unique_ptr<Track> track_from_file(const gpod::fs::path& destination,
                                       const gpod::fs::path& mountpoint) {
    auto track = std::make_unique<Track>();
    finalize_track(*track, destination, mountpoint);
    return track;
}

bool copy_track_to_ipod(Track& track, const gpod::fs::path& source) {
    if (track.transferred) {
        return true;
    }
    if (track.itdb == nullptr || track.itdb->device == nullptr) {
        fail(ErrorCode::NotFound, "track is not attached to an iPod database");
    }

    const gpod::fs::path destination = destination_filename(track, source);
    gpod::copy_file(source, destination);
    finalize_track(track, destination, track.itdb->device->mountpoint);
    return true;
}

void rename_files(const gpod::fs::path& mountpoint) {
    const gpod::fs::path directory = itunes_dir(mountpoint);
    std::error_code ec;
    if (!gpod::fs::is_directory(directory, ec)) {
        fail(ErrorCode::NotFound, "no iTunes directory at '" + directory.string() + "'");
    }

    const gpod::fs::path play_counts = resolve_existing(directory, "Play Counts");
    if (!play_counts.empty()) {
        gpod::fs::rename(play_counts, directory / "Play Counts.bak", ec);
        if (ec) {
            fail(ErrorCode::Io, "could not rename '" + play_counts.string() + "'");
        }
    }

    for (const std::string_view name : {"OTGPlaylistInfo", "iTunesShuffle", "iTunesStats"}) {
        const gpod::fs::path transient = resolve_existing(directory, name);
        if (!transient.empty()) {
            gpod::fs::remove(transient, ec);
            if (ec) {
                fail(ErrorCode::Io, "could not remove '" + transient.string() + "'");
            }
        }
    }
}

}  // namespace gpod
