#ifndef GPOD_PATH_HPP
#define GPOD_PATH_HPP

#include <cstdint>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace gpod::fs {

class path {
public:
#ifdef _WIN32
    using string_type = std::wstring;
    using value_type = wchar_t;
    static constexpr value_type preferred_separator = L'\\';
#else
    using string_type = std::string;
    using value_type = char;
    static constexpr value_type preferred_separator = '/';
#endif

    path() = default;
    path(std::string_view utf8);
    path(const std::string& utf8) : path(std::string_view(utf8)) {}
    path(const char* utf8) : path(utf8 ? std::string_view(utf8) : std::string_view{}) {}
    path(std::wstring_view wide);
    path(const std::wstring& wide) : path(std::wstring_view(wide)) {}
    path(const wchar_t* wide) : path(wide ? std::wstring_view(wide) : std::wstring_view{}) {}

    [[nodiscard]] bool empty() const noexcept { return raw_.empty(); }
    [[nodiscard]] const value_type* c_str() const noexcept { return raw_.c_str(); }
    [[nodiscard]] const string_type& native() const noexcept { return raw_; }
    [[nodiscard]] std::string string() const;
    [[nodiscard]] std::wstring wstring() const;
    [[nodiscard]] std::string generic_string() const;
    [[nodiscard]] path filename() const;
    [[nodiscard]] path extension() const;
    [[nodiscard]] path parent_path() const;
    [[nodiscard]] bool is_absolute() const noexcept;
    [[nodiscard]] bool has_root_directory() const noexcept;
    [[nodiscard]] path relative_path() const;
    [[nodiscard]] path lexically_relative(const path& base) const;

    path& operator/=(const path& rhs);
    path& operator+=(const path& suffix) { raw_ += suffix.raw_; return *this; }

    friend path operator/(const path& lhs, const path& rhs) {
        path out = lhs;
        out /= rhs;
        return out;
    }
    friend bool operator==(const path& a, const path& b) noexcept { return a.raw_ == b.raw_; }
    friend bool operator!=(const path& a, const path& b) noexcept { return a.raw_ != b.raw_; }
    friend bool operator<(const path& a, const path& b) noexcept { return a.raw_ < b.raw_; }

private:
    string_type raw_;
};

struct space_info {
    std::uint64_t capacity = 0;
    std::uint64_t free = 0;
    std::uint64_t available = 0;
};

enum class copy_options : unsigned {
    none = 0,
    overwrite_existing = 1,
};

struct directory_entry {
    fs::path p;
    bool dir = false;

    [[nodiscard]] const fs::path& path() const noexcept { return p; }
    [[nodiscard]] bool is_directory(std::error_code& ec) const noexcept {
        ec.clear();
        return dir;
    }
    [[nodiscard]] bool is_regular_file(std::error_code& ec) const noexcept {
        ec.clear();
        return !dir;
    }
};

struct directory_iterator {
    std::vector<directory_entry> entries;

    directory_iterator() = default;
    directory_iterator(const path& dir, std::error_code& ec);

    [[nodiscard]] auto begin() const noexcept { return entries.begin(); }
    [[nodiscard]] auto end() const noexcept { return entries.end(); }
};

[[nodiscard]] bool exists(const path& p, std::error_code& ec) noexcept;
[[nodiscard]] bool is_directory(const path& p, std::error_code& ec) noexcept;
[[nodiscard]] bool is_regular_file(const path& p, std::error_code& ec) noexcept;
[[nodiscard]] std::uint64_t file_size(const path& p, std::error_code& ec) noexcept;
bool create_directories(const path& p, std::error_code& ec) noexcept;
bool remove(const path& p, std::error_code& ec) noexcept;
void rename(const path& from, const path& to, std::error_code& ec) noexcept;
bool copy_file(const path& from, const path& to, copy_options opts, std::error_code& ec) noexcept;
[[nodiscard]] space_info space(const path& p, std::error_code& ec) noexcept;

}  // namespace gpod::fs

#endif  // GPOD_PATH_HPP
