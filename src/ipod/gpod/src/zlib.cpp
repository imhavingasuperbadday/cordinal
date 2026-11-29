#include "gpod/zlib.hpp"

#include <cstddef>
#include <cstdint>
#include <string>

#include "gpod/error.hpp"
#include "inflate.h"

namespace gpod {
namespace {

constexpr std::size_t kMaxOutput = 1U << 28;
constexpr std::uint32_t kAdlerBase = 65521U;

std::uint32_t adler32(std::span<const std::uint8_t> data) noexcept {
    std::uint32_t s1 = 1U, s2 = 0U;
    for (std::uint8_t b : data) {
        s1 += b;
        if (s1 >= kAdlerBase) s1 -= kAdlerBase;
        s2 += s1;
        if (s2 >= kAdlerBase) s2 -= kAdlerBase;
    }
    return (s2 << 16U) | s1;
}

}  // namespace

Bytes zlib_compress(std::span<const std::uint8_t> data) {
    Bytes out;
    out.reserve(data.size() + (data.size() / 65535U + 1U) * 5U + 6U);
    out.push_back(0x78U);
    out.push_back(0x01U);

    std::size_t offset = 0;
    do {
        const std::size_t remaining = data.size() - offset;
        const std::uint16_t chunk =
            static_cast<std::uint16_t>(remaining > 65535U ? 65535U : remaining);
        const bool final_block = (offset + chunk == data.size());
        out.push_back(final_block ? 0x01U : 0x00U);
        out.push_back(static_cast<std::uint8_t>(chunk & 0xFFU));
        out.push_back(static_cast<std::uint8_t>((chunk >> 8U) & 0xFFU));
        const std::uint16_t nlen = static_cast<std::uint16_t>(~chunk);
        out.push_back(static_cast<std::uint8_t>(nlen & 0xFFU));
        out.push_back(static_cast<std::uint8_t>((nlen >> 8U) & 0xFFU));
        if (chunk > 0) {
            out.insert(out.end(), data.begin() + static_cast<std::ptrdiff_t>(offset),
                       data.begin() + static_cast<std::ptrdiff_t>(offset + chunk));
        }
        offset += chunk;
    } while (offset < data.size());

    const std::uint32_t checksum = adler32(data);
    out.push_back(static_cast<std::uint8_t>((checksum >> 24U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((checksum >> 16U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((checksum >> 8U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>(checksum & 0xFFU));
    return out;
}

Bytes zlib_decompress(std::span<const std::uint8_t> data) {
    if (data.size() < 6U) {
        fail(ErrorCode::Corrupt, "zlib stream is too short");
    }
    const std::uint8_t cmf = data[0];
    const std::uint8_t flg = data[1];
    const unsigned check = (static_cast<unsigned>(cmf) << 8U) | flg;
    if ((cmf & 0x0FU) != 8U || (cmf >> 4U) > 7U || (check % 31U) != 0U) {
        fail(ErrorCode::Corrupt, "invalid zlib header");
    }
    if ((flg & 0x20U) != 0U) {
        fail(ErrorCode::Unsupported, "zlib preset dictionaries are not supported");
    }

    std::string inflated;
    if (!::Inflate(data.data() + 2, data.size() - 6U, kMaxOutput, inflated)) {
        fail(ErrorCode::Corrupt, "corrupt DEFLATE stream");
    }

    const std::size_t n = data.size();
    const std::uint32_t expected = (static_cast<std::uint32_t>(data[n - 4]) << 24U) |
                                   (static_cast<std::uint32_t>(data[n - 3]) << 16U) |
                                   (static_cast<std::uint32_t>(data[n - 2]) << 8U) |
                                   static_cast<std::uint32_t>(data[n - 1]);
    Bytes out(reinterpret_cast<const std::uint8_t*>(inflated.data()),
              reinterpret_cast<const std::uint8_t*>(inflated.data()) + inflated.size());
    if (adler32(out) != expected) {
        fail(ErrorCode::Corrupt, "zlib Adler-32 checksum mismatch");
    }
    return out;
}

}  // namespace gpod
