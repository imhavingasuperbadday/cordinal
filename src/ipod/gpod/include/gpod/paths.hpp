// Canonical iPod directory layout.  These replace the gchar* helpers from
// itdb_itunesdb.c with gpod::fs::path.

#ifndef GPOD_PATHS_HPP
#define GPOD_PATHS_HPP

#include "gpod/path.hpp"

namespace gpod {

[[nodiscard]] gpod::fs::path control_dir(const gpod::fs::path& mountpoint);
[[nodiscard]] gpod::fs::path itunes_dir(const gpod::fs::path& mountpoint);
[[nodiscard]] gpod::fs::path music_dir(const gpod::fs::path& mountpoint);
[[nodiscard]] gpod::fs::path artwork_dir(const gpod::fs::path& mountpoint);
[[nodiscard]] gpod::fs::path photos_dir(const gpod::fs::path& mountpoint);
[[nodiscard]] gpod::fs::path photos_thumb_dir(const gpod::fs::path& mountpoint);
[[nodiscard]] gpod::fs::path device_dir(const gpod::fs::path& mountpoint);
[[nodiscard]] gpod::fs::path itunesdb_path(const gpod::fs::path& mountpoint);
[[nodiscard]] gpod::fs::path itunescdb_path(const gpod::fs::path& mountpoint);
[[nodiscard]] gpod::fs::path itunessd_path(const gpod::fs::path& mountpoint);
[[nodiscard]] gpod::fs::path artworkdb_path(const gpod::fs::path& mountpoint);
[[nodiscard]] gpod::fs::path photodb_path(const gpod::fs::path& mountpoint);
[[nodiscard]] gpod::fs::path path_in(const gpod::fs::path& directory,
                                           const gpod::fs::path& file);

// Convert between the ":"-separated paths stored in iTunesDB and a native
// filesystem path.
[[nodiscard]] gpod::fs::path ipod_path_to_fs(std::string_view ipod_path);
[[nodiscard]] std::string fs_path_to_ipod(const gpod::fs::path& path);

}  // namespace gpod

#endif  // GPOD_PATHS_HPP
