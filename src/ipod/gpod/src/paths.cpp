#include "gpod/paths.hpp"

#include <algorithm>
#include <cstdio>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dirent.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#endif

namespace gpod::fs {
namespace {

#ifdef _WIN32
std::wstring to_wide(std::string_view s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

std::string to_utf8(std::wstring_view s) {
    if (s.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n, nullptr, nullptr);
    return out;
}

bool is_sep(wchar_t c) noexcept { return c == L'\\' || c == L'/'; }
#else
std::string to_utf8(std::wstring_view s) {
    std::string out;
    out.reserve(s.size());
    for (wchar_t wc : s) {
        std::uint32_t cp = static_cast<std::uint32_t>(wc);
        if (cp < 0x80) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }
    return out;
}

std::wstring to_wide(std::string_view s) {
    std::wstring out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size();) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        std::uint32_t cp = c;
        std::size_t extra = 0;
        if (c < 0x80) extra = 0;
        else if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; extra = 1; }
        else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; extra = 2; }
        else if ((c & 0xF8) == 0xF0) { cp = c & 0x07; extra = 3; }
        else { out.push_back(L'\uFFFD'); ++i; continue; }
        if (i + extra >= s.size()) { out.push_back(L'\uFFFD'); break; }
        for (std::size_t j = 1; j <= extra; ++j) {
            cp = (cp << 6) | (static_cast<unsigned char>(s[i + j]) & 0x3F);
        }
        out.push_back(static_cast<wchar_t>(cp));
        i += extra + 1;
    }
    return out;
}

bool is_sep(char c) noexcept { return c == '/'; }
#endif

}  // namespace

path::path(std::string_view utf8) {
#ifdef _WIN32
    raw_ = to_wide(utf8);
#else
    raw_.assign(utf8.data(), utf8.size());
#endif
}

path::path(std::wstring_view wide) {
#ifdef _WIN32
    raw_.assign(wide.data(), wide.size());
#else
    raw_ = to_utf8(wide);
#endif
}

std::string path::string() const {
#ifdef _WIN32
    return to_utf8(raw_);
#else
    return raw_;
#endif
}

std::wstring path::wstring() const {
#ifdef _WIN32
    return raw_;
#else
    return to_wide(raw_);
#endif
}

std::string path::generic_string() const {
    std::string out = string();
#ifdef _WIN32
    std::replace(out.begin(), out.end(), '\\', '/');
#endif
    return out;
}

path path::filename() const {
    if (raw_.empty()) return {};
    std::size_t end = raw_.size();
    while (end > 0 && is_sep(raw_[end - 1])) --end;
    if (end == 0) return {};
    std::size_t pos = end;
    while (pos > 0 && !is_sep(raw_[pos - 1])) --pos;
    path out;
    out.raw_ = raw_.substr(pos, end - pos);
    return out;
}

path path::extension() const {
    const path name = filename();
    const std::size_t dot = name.raw_.rfind(static_cast<value_type>('.'));
    if (dot == string_type::npos || dot == 0) return {};
    path out;
    out.raw_ = name.raw_.substr(dot);
    return out;
}

path path::parent_path() const {
    if (raw_.empty()) return {};
    std::size_t end = raw_.size();
    while (end > 0 && is_sep(raw_[end - 1])) --end;
    while (end > 0 && !is_sep(raw_[end - 1])) --end;
    while (end > 1 && is_sep(raw_[end - 1])) --end;
    path out;
    out.raw_ = raw_.substr(0, end);
    return out;
}

bool path::is_absolute() const noexcept {
#ifdef _WIN32
    return (raw_.size() >= 3 && raw_[1] == L':' && is_sep(raw_[2])) ||
           (raw_.size() >= 2 && is_sep(raw_[0]) && is_sep(raw_[1]));
#else
    return !raw_.empty() && raw_[0] == '/';
#endif
}

bool path::has_root_directory() const noexcept {
    if (raw_.empty()) return false;
#ifdef _WIN32
    if (raw_.size() >= 3 && raw_[1] == L':' && is_sep(raw_[2])) return true;
#endif
    return is_sep(raw_[0]);
}

path path::relative_path() const {
    std::size_t start = 0;
#ifdef _WIN32
    if (raw_.size() >= 2 && raw_[1] == L':') start = 2;
#endif
    while (start < raw_.size() && is_sep(raw_[start])) ++start;
    path out;
    out.raw_ = raw_.substr(start);
    return out;
}

path path::lexically_relative(const path& base) const {
    std::string a = generic_string();
    std::string b = base.generic_string();
    while (b.size() > 1 && b.back() == '/') b.pop_back();
    if (b.empty()) return *this;
    auto eq = [](char x, char y) {
#ifdef _WIN32
        if (x >= 'A' && x <= 'Z') x = static_cast<char>(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z') y = static_cast<char>(y - 'A' + 'a');
#endif
        return x == y;
    };
    if (a.size() > b.size() && std::equal(b.begin(), b.end(), a.begin(), eq) &&
        (b.back() == '/' || a[b.size()] == '/')) {
        std::size_t start = b.back() == '/' ? b.size() : b.size() + 1;
        while (start < a.size() && a[start] == '/') ++start;
        return path(std::string_view(a).substr(start));
    }
    return path("..");
}

path& path::operator/=(const path& rhs) {
    if (rhs.empty()) return *this;
    if (rhs.is_absolute() || raw_.empty()) {
        raw_ = rhs.raw_;
        return *this;
    }
    if (!is_sep(raw_.back())) raw_.push_back(preferred_separator);
    std::size_t start = 0;
    while (start < rhs.raw_.size() && is_sep(rhs.raw_[start])) ++start;
    raw_.append(rhs.raw_, start, string_type::npos);
    return *this;
}

#ifdef _WIN32

static std::error_code win_err(DWORD code) noexcept {
    if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND) {
        return std::make_error_code(std::errc::no_such_file_or_directory);
    }
    return std::error_code(static_cast<int>(code), std::system_category());
}

directory_iterator::directory_iterator(const path& dir, std::error_code& ec) {
    ec.clear();
    WIN32_FIND_DATAW fd{};
    const path pattern = dir / "*";
    HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) {
        ec = win_err(GetLastError());
        return;
    }
    do {
        if ((fd.cFileName[0] == L'.' && fd.cFileName[1] == L'\0') ||
            (fd.cFileName[0] == L'.' && fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0')) {
            continue;
        }
        entries.push_back({dir / path(fd.cFileName), (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0});
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

bool exists(const path& p, std::error_code& ec) noexcept {
    ec.clear();
    const DWORD attrs = GetFileAttributesW(p.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        const DWORD err = GetLastError();
        if (err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND) ec = win_err(err);
        return false;
    }
    return true;
}

bool is_directory(const path& p, std::error_code& ec) noexcept {
    ec.clear();
    const DWORD attrs = GetFileAttributesW(p.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        const DWORD err = GetLastError();
        if (err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND) ec = win_err(err);
        return false;
    }
    return (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

bool is_regular_file(const path& p, std::error_code& ec) noexcept {
    ec.clear();
    const DWORD attrs = GetFileAttributesW(p.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        const DWORD err = GetLastError();
        ec = win_err(err);
        return false;
    }
    return (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

std::uint64_t file_size(const path& p, std::error_code& ec) noexcept {
    ec.clear();
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &data) ||
        (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        ec = win_err(GetLastError());
        return static_cast<std::uint64_t>(-1);
    }
    return (static_cast<std::uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
}

bool create_directories(const path& p, std::error_code& ec) noexcept {
    ec.clear();
    if (p.empty()) return false;
    if (is_directory(p, ec)) return false;
    ec.clear();
    const path parent = p.parent_path();
    if (!parent.empty() && parent != p) {
        create_directories(parent, ec);
        if (ec) return false;
    }
    if (!CreateDirectoryW(p.c_str(), nullptr)) {
        const DWORD err = GetLastError();
        if (err == ERROR_ALREADY_EXISTS) return false;
        ec = win_err(err);
        return false;
    }
    return true;
}

bool remove(const path& p, std::error_code& ec) noexcept {
    ec.clear();
    if (DeleteFileW(p.c_str()) || RemoveDirectoryW(p.c_str())) return true;
    const DWORD err = GetLastError();
    if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) return false;
    ec = win_err(err);
    return false;
}

void rename(const path& from, const path& to, std::error_code& ec) noexcept {
    ec.clear();
    if (!MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        ec = win_err(GetLastError());
    }
}

bool copy_file(const path& from, const path& to, copy_options opts, std::error_code& ec) noexcept {
    ec.clear();
    const BOOL fail_if_exists = (opts == copy_options::overwrite_existing) ? FALSE : TRUE;
    if (!CopyFileW(from.c_str(), to.c_str(), fail_if_exists)) {
        ec = win_err(GetLastError());
        return false;
    }
    return true;
}

space_info space(const path& p, std::error_code& ec) noexcept {
    ec.clear();
    ULARGE_INTEGER avail{}, total{}, free_bytes{};
    if (!GetDiskFreeSpaceExW(p.c_str(), &avail, &total, &free_bytes)) {
        ec = win_err(GetLastError());
        return {};
    }
    return {total.QuadPart, free_bytes.QuadPart, avail.QuadPart};
}

#else

static std::error_code posix_err(int code) noexcept {
    return std::error_code(code, std::generic_category());
}

directory_iterator::directory_iterator(const path& dir, std::error_code& ec) {
    ec.clear();
    DIR* d = opendir(dir.c_str());
    if (!d) {
        ec = posix_err(errno);
        return;
    }
    while (dirent* ent = readdir(d)) {
        if ((ent->d_name[0] == '.' && ent->d_name[1] == '\0') ||
            (ent->d_name[0] == '.' && ent->d_name[1] == '.' && ent->d_name[2] == '\0')) {
            continue;
        }
        const path full = dir / path(ent->d_name);
        struct stat st{};
        const bool is_dir = (stat(full.c_str(), &st) == 0 && S_ISDIR(st.st_mode));
        entries.push_back({full, is_dir});
    }
    closedir(d);
}

bool exists(const path& p, std::error_code& ec) noexcept {
    ec.clear();
    struct stat st{};
    if (stat(p.c_str(), &st) != 0) {
        if (errno != ENOENT && errno != ENOTDIR) ec = posix_err(errno);
        return false;
    }
    return true;
}

bool is_directory(const path& p, std::error_code& ec) noexcept {
    ec.clear();
    struct stat st{};
    if (stat(p.c_str(), &st) != 0) {
        if (errno != ENOENT && errno != ENOTDIR) ec = posix_err(errno);
        return false;
    }
    return S_ISDIR(st.st_mode);
}

bool is_regular_file(const path& p, std::error_code& ec) noexcept {
    ec.clear();
    struct stat st{};
    if (stat(p.c_str(), &st) != 0) {
        ec = posix_err(errno);
        return false;
    }
    return S_ISREG(st.st_mode);
}

std::uint64_t file_size(const path& p, std::error_code& ec) noexcept {
    ec.clear();
    struct stat st{};
    if (stat(p.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
        ec = posix_err(errno ? errno : EINVAL);
        return static_cast<std::uint64_t>(-1);
    }
    return static_cast<std::uint64_t>(st.st_size);
}

bool create_directories(const path& p, std::error_code& ec) noexcept {
    ec.clear();
    if (p.empty()) return false;
    if (is_directory(p, ec)) return false;
    ec.clear();
    const path parent = p.parent_path();
    if (!parent.empty() && parent != p) {
        create_directories(parent, ec);
        if (ec) return false;
    }
    if (mkdir(p.c_str(), 0755) != 0) {
        if (errno == EEXIST) return false;
        ec = posix_err(errno);
        return false;
    }
    return true;
}

bool remove(const path& p, std::error_code& ec) noexcept {
    ec.clear();
    if (unlink(p.c_str()) == 0 || rmdir(p.c_str()) == 0) return true;
    if (errno == ENOENT) return false;
    ec = posix_err(errno);
    return false;
}

void rename(const path& from, const path& to, std::error_code& ec) noexcept {
    ec.clear();
    if (::rename(from.c_str(), to.c_str()) != 0) {
        ec = posix_err(errno);
    }
}

bool copy_file(const path& from, const path& to, copy_options opts, std::error_code& ec) noexcept {
    ec.clear();
    if (opts != copy_options::overwrite_existing && exists(to, ec)) {
        ec = std::make_error_code(std::errc::file_exists);
        return false;
    }
    std::FILE* in = std::fopen(from.c_str(), "rb");
    if (!in) { ec = posix_err(errno); return false; }
    std::FILE* out = std::fopen(to.c_str(), "wb");
    if (!out) { ec = posix_err(errno); std::fclose(in); return false; }
    char buf[16384];
    bool ok = true;
    for (;;) {
        const std::size_t n = std::fread(buf, 1, sizeof(buf), in);
        if (n > 0 && std::fwrite(buf, 1, n, out) != n) { ok = false; break; }
        if (n < sizeof(buf)) { ok = !std::ferror(in); break; }
    }
    std::fclose(in);
    if (std::fclose(out) != 0) ok = false;
    if (!ok) { ec = posix_err(errno ? errno : EIO); unlink(to.c_str()); }
    return ok;
}

space_info space(const path& p, std::error_code& ec) noexcept {
    ec.clear();
    struct statvfs st{};
    if (statvfs(p.c_str(), &st) != 0) {
        ec = posix_err(errno);
        return {};
    }
    const std::uint64_t unit = st.f_frsize ? static_cast<std::uint64_t>(st.f_frsize)
                                           : static_cast<std::uint64_t>(st.f_bsize);
    return {unit * st.f_blocks, unit * st.f_bfree, unit * st.f_bavail};
}

#endif

}  // namespace gpod::fs

namespace gpod {

fs::path control_dir(const fs::path& mountpoint) { return mountpoint / "iPod_Control"; }
fs::path itunes_dir(const fs::path& mountpoint) { return control_dir(mountpoint) / "iTunes"; }
fs::path music_dir(const fs::path& mountpoint) { return control_dir(mountpoint) / "Music"; }
fs::path artwork_dir(const fs::path& mountpoint) { return control_dir(mountpoint) / "Artwork"; }
fs::path photos_dir(const fs::path& mountpoint) { return control_dir(mountpoint) / "Photos"; }
fs::path photos_thumb_dir(const fs::path& mountpoint) { return photos_dir(mountpoint) / "Thumbs"; }
fs::path device_dir(const fs::path& mountpoint) { return control_dir(mountpoint) / "Device"; }
fs::path itunesdb_path(const fs::path& mountpoint) { return itunes_dir(mountpoint) / "iTunesDB"; }
fs::path itunescdb_path(const fs::path& mountpoint) { return itunes_dir(mountpoint) / "iTunesCDB"; }
fs::path itunessd_path(const fs::path& mountpoint) { return itunes_dir(mountpoint) / "iTunesSD"; }
fs::path artworkdb_path(const fs::path& mountpoint) { return artwork_dir(mountpoint) / "ArtworkDB"; }
fs::path photodb_path(const fs::path& mountpoint) { return photos_dir(mountpoint) / "Photo Database"; }
fs::path path_in(const fs::path& directory, const fs::path& file) { return directory / file; }

fs::path ipod_path_to_fs(std::string_view ipod_path) {
    std::string converted(ipod_path);
    std::replace(converted.begin(), converted.end(), ':', '/');
    return fs::path(converted);
}

std::string fs_path_to_ipod(const fs::path& path) {
    std::string converted = path.generic_string();
    std::replace(converted.begin(), converted.end(), '/', ':');
    return converted;
}

}  // namespace gpod
