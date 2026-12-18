// Both bit orders keep up to 31 pending bits, so even a 32-bit field
// fits in the accumulator and needs at most one whole-word write.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>
#ifdef _MSC_VER
#include <intrin.h>
#endif

namespace cordinal::encode {

template<bool LsbFirst>
class BitStreamWriter {
public:
    __forceinline void Put(uint32_t value, unsigned bits) {
        const uint64_t field = value & ((1ull << bits) - 1);
        PutMasked(field, bits);
    }

    // Fast path when `field` is already known to fit in `bits` (0 <= bits <= 32).
    __forceinline void PutMasked(uint64_t field, unsigned bits) {
        if constexpr (LsbFirst) acc_ |= field << count_;
        else acc_ = (acc_ << bits) | field;
        count_ += bits;
        if (count_ >= 32) {
            count_ -= 32;
            const uint32_t word = (uint32_t)(LsbFirst ? acc_ : acc_ >> count_);
            if constexpr (LsbFirst) acc_ >>= 32;
            EmitWord(word);
        }
    }

    void PutZeros(uint32_t n) {
        while (n >= 32) {
            PutMasked(0, 32);
            n -= 32;
        }
        if (n) PutMasked(0, n);
    }

    void PutUnaryOnes(uint32_t n) requires LsbFirst {
        while (n >= 32) {
            PutMasked(UINT32_MAX, 32);
            n -= 32;
        }
        PutMasked((1ull << n) - 1, n + 1);
    }

    void Align() {
        if (!count_) return;
        const unsigned padded = (count_ + 7) & ~7u;
        if constexpr (!LsbFirst) acc_ <<= padded - count_;
        for (unsigned i = 0; i < padded; i += 8)
            bytes_.push_back((uint8_t)(acc_ >> (LsbFirst ? i : padded - 8 - i)));
        acc_ = 0;
        count_ = 0;
    }

    size_t Bits() const { return bytes_.size() * 8 + count_; }
    void Reserve(size_t bytes) { bytes_.reserve(bytes); }
    void Clear() { bytes_.clear(); acc_ = 0; count_ = 0; }

    const std::vector<uint8_t>& BytesVector() {
        Align();
        return bytes_;
    }

    std::vector<uint8_t> Finish() {
        Align();
        return std::move(bytes_);
    }

private:
#ifdef _MSC_VER
    __declspec(noinline)
#else
    __attribute__((noinline))
#endif
    void EmitWord(uint32_t word) {
        if constexpr (!LsbFirst) {
#ifdef _MSC_VER
            word = _byteswap_ulong(word);
#else
            word = __builtin_bswap32(word);
#endif
        }
        const size_t at = bytes_.size();
        if (at + 4 > bytes_.capacity()) bytes_.reserve(std::max<size_t>(at + 64, bytes_.capacity() * 2));
        bytes_.resize(at + 4);
        std::memcpy(bytes_.data() + at, &word, 4);
    }

    uint64_t acc_ = 0;
    unsigned count_ = 0;
    std::vector<uint8_t> bytes_;
};

using BitWriter = BitStreamWriter<false>;
using LsbBitWriter = BitStreamWriter<true>;

}  // namespace cordinal::encode
