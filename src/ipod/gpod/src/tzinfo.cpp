#include "gpod/time.hpp"

#include "gpod/model.hpp"
#include "gpod/paths.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <limits>
#include <optional>
#include <system_error>

namespace gpod {
namespace {

constexpr std::int8_t kNoCity = -128;

// Standard UTC offsets in 15-minute units indexed by 6th-gen iPod city id (0x01..0xcd),
// derived from upstream libgpod src/itdb_tzinfo_data.h. 0x00 and 0x95 (Victoria) fall back
// to the host timezone.
constexpr std::int8_t kCityOffsetQuarterHours[206] = {
    kNoCity, -32, -24, -40, -36, -32, -32, -32, -32, -32, -32, -32, -28, -28, -28, -28,
    -24, -24, -24, -24, -24, -24, -24, -24, -32, -24, -24, -24, -24, -20, -20, -20,
    -20, -20, -20, -20, -20, -20,   0, -20, -20, -20, -20, -20, -20, -20, -20, -20,
    -20, -12, -16, -16, -16, -16, -12, -16, -16, -14, -12, -12, -12, -12,  -8, -12,
    -12,   4, -12,  -8,  -4,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
      0,   0,   0,   0,   4,   4,   4,   4,   4,   4,   4,   4,   4,   4,   4,   4,
      4,   4,   4,   4,   4,   4,   4,   4,   4,   4,   4,   8,   4,   4,   4,   4,
      4,  12,   8,   8,   8,   8,   8,   8,   8,  12,   8,   8,   8,   8,   8,   8,
     12,  12,  12,  12,  12,  12,  12,  12,  12,  12,  12,  12,  12,  12,  12,  12,
     12,  12,  16,  16,  16, kNoCity,  20,  20,  20,  20,  24,  24,  28,  32,  32,  32,
     32,  32,  32,  32,  32,  32,  32,  32,  38,  38,  40,  40,  40,  40,  40,  40,
     40,  44,  44,  48,  48, -40, -44,  14,  18,  22,  22,  22,  22,  22,  23,  36,
     36,  36,  36,  36,   8,  26,  28, -24,  28,  28,  28,  28,  12,  28,
};

std::optional<std::int32_t> city_utc_shift(std::int16_t city_id) noexcept {
    if (city_id < 0 || static_cast<std::size_t>(city_id) >= std::size(kCityOffsetQuarterHours)) {
        return std::nullopt;
    }
    const std::int8_t qh = kCityOffsetQuarterHours[city_id];
    if (qh == kNoCity) {
        return std::nullopt;
    }
    return static_cast<std::int32_t>(qh) * 900;
}

std::int32_t raw_shift_4g(std::int16_t raw) {
    if (raw < 0 || raw > ((2 * 12) << 1)) {
        return std::numeric_limits<std::int32_t>::min();
    }
    raw = static_cast<std::int16_t>(raw - 0x19);
    std::int32_t shift = (raw >> 1) * 3600;
    if ((raw & 1) != 0) {
        shift += 3600;
    }
    return shift;
}

std::int32_t raw_shift_5g(std::int16_t raw) {
    // Minutes from Tokyo, increasing eastward.
    return static_cast<std::int32_t>(raw) * 60 - 8 * 3600;
}

bool read_preferences_shift(const gpod::fs::path& preferences, std::int32_t& shift) {
    std::error_code ec;
    const auto size = gpod::fs::file_size(preferences, ec);
    if (ec) {
        return false;
    }

    std::size_t offset = 0;
    enum class Layout { FourG, FiveG, SixG } layout;
    switch (size) {
    case 2892:
        offset = 0xb10;
        layout = Layout::FourG;
        break;
    case 2924:
        offset = 0xb22;
        layout = Layout::FiveG;
        break;
    case 2952:
    case 2956:
    case 2960:
        offset = 0xb70;
        layout = Layout::SixG;
        break;
    default:
        return false;
    }

#ifdef _WIN32
    std::FILE* input = nullptr;
    _wfopen_s(&input, preferences.c_str(), L"rb");
#else
    std::FILE* input = std::fopen(preferences.c_str(), "rb");
#endif
    if (!input) {
        return false;
    }
    std::array<unsigned char, 2> bytes{};
    const bool ok = std::fseek(input, static_cast<long>(offset), SEEK_SET) == 0 &&
                    std::fread(bytes.data(), 1, bytes.size(), input) == bytes.size();
    std::fclose(input);
    if (!ok) {
        return false;
    }

    const auto raw = static_cast<std::int16_t>(
        static_cast<std::uint16_t>(bytes[0]) | (static_cast<std::uint16_t>(bytes[1]) << 8));
    std::int32_t converted = 0;
    switch (layout) {
    case Layout::FourG:
        converted = raw_shift_4g(raw);
        break;
    case Layout::FiveG:
        converted = raw_shift_5g(raw);
        break;
    case Layout::SixG: {
        const auto city_shift = city_utc_shift(raw);
        if (!city_shift) {
            return false;
        }
        converted = *city_shift;
        break;
    }
    }
    if (converted == std::numeric_limits<std::int32_t>::min()) {
        return false;
    }
    constexpr std::int32_t kEastLimit = 12 * 3600;
    constexpr std::int32_t kCityEastLimit = 14 * 3600;
    if (converted < -12 * 3600 ||
        converted > (layout == Layout::SixG ? kCityEastLimit : kEastLimit)) {
        return false;
    }
    shift = converted;
    return true;
}

}  // namespace

std::time_t mac_time_to_unix(std::uint64_t mac_time, std::int32_t timezone_shift) noexcept {
    if (mac_time == 0) {
        return 0;
    }
    const auto seconds = static_cast<std::int64_t>(mac_time) - kMacEpochOffset - timezone_shift;
    return static_cast<std::time_t>(seconds);
}

std::uint64_t unix_time_to_mac(std::time_t unix_time, std::int32_t timezone_shift) noexcept {
    if (unix_time == 0) {
        return 0;
    }
    return static_cast<std::uint64_t>(static_cast<std::int64_t>(unix_time) +
                                      kMacEpochOffset + timezone_shift);
}

std::int32_t local_timezone_shift() noexcept {
    const std::time_t now = std::time(nullptr);
    if (now == static_cast<std::time_t>(-1)) {
        return 0;
    }

    std::tm local{};
#if defined(_WIN32)
    if (localtime_s(&local, &now) != 0) {
        return 0;
    }
    const std::time_t local_as_utc = _mkgmtime64(&local);
#else
    if (localtime_r(&now, &local) == nullptr) {
        return 0;
    }
    const std::time_t local_as_utc = timegm(&local);
#endif
    if (local_as_utc == static_cast<std::time_t>(-1)) {
        return 0;
    }

    const auto shift = static_cast<std::int64_t>(std::difftime(local_as_utc, now));
    if (shift < std::numeric_limits<std::int32_t>::min() ||
        shift > std::numeric_limits<std::int32_t>::max()) {
        return 0;
    }
    return static_cast<std::int32_t>(shift);
}

void update_timezone_shift(Device& device) {
    device.timezone_shift = local_timezone_shift();
    if (device.mountpoint.empty()) {
        return;
    }

    gpod::fs::path preferences = path_in(device_dir(device.mountpoint), "Preferences");
    std::error_code ec;
    if (!gpod::fs::exists(preferences, ec)) {
        preferences = path_in(device_dir(device.mountpoint), "preferences");
    }

    std::int32_t shift = 0;
    if (read_preferences_shift(preferences, shift)) {
        device.timezone_shift = shift;
    }
}

}  // namespace gpod
