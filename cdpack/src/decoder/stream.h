// Whole-buffer decoding of CDX packed streams (format version 5, spec.md); caller owns all memory.
// Freestanding: zero allocations, zero CRT calls, zero writable globals, integer registers only.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "../format.h"

#if defined(__GNUC__)
#define CDP_INLINE inline __attribute__((always_inline))
#define CDP_NOINLINE __attribute__((noinline))
#define CDP_LIKELY(x) __builtin_expect(!!(x), 1)
#define CDP_UNLIKELY(x) __builtin_expect(!!(x), 0)
#else
#define CDP_INLINE __forceinline
#define CDP_NOINLINE __declspec(noinline)
#define CDP_LIKELY(x) (x)
#define CDP_UNLIKELY(x) (x)
#endif

namespace cdp {
enum class DecodeStatus : uint32_t { ok, input, output, distance, framing, workspace };

constexpr uint32_t kRansL = 1u << 16;
constexpr uint32_t kLitBits = 10;
constexpr uint32_t kLitScale = 1u << kLitBits; // 1024

template <uint32_t Scale, uint32_t Alpha>
struct SplitModel {
    uint8_t sym[Scale];
    uint32_t fc[Alpha]; // low 16: freq, high 16: cum
};

// Compact 11,416-byte decoder workspace (fits in 12 KiB workspace_slot vs LZMA's 32 KiB).
struct Models {
    SplitModel<1024, 256> lit[4]; // 8,192 B (10-bit literal models, up to 4 contexts)
    SplitModel<1024, 192> tok;    // 1,792 B (10-bit combined sequence token)
    SplitModel<256, 32> ex;       //   384 B (8-bit log2 extra length)
    SplitModel<256, 28> of_s;     //   368 B (8-bit short offset slots 0..27, dist 1..1024)
    SplitModel<256, 26> of_l;     //   360 B (8-bit long offset slots 28..53, dist 1025..8M)
    SplitModel<256, 16> al;       //   320 B (8-bit low 4 alignment bits)
};
static_assert(sizeof(Models) <= workspace_slot);

// Tailored 4-class x64 context map for lm == 1 (ctx 0 = after-match sub_rep0, ctx 1..3 = prev class).
constexpr uint8_t kX64Ctx3[256] = {
    1,3,3,3,3,3,3,3, 3,3,3,3,3,3,3,1, 3,3,3,3,3,3,3,3, 3,3,3,3,3,3,3,3,
    3,3,3,3,3,3,3,3, 3,3,3,3,3,3,3,3, 3,3,3,3,3,3,3,3, 3,3,3,3,3,3,3,3,
    1,1,1,1,1,1,1,1, 1,1,1,1,1,1,1,1, 2,2,2,2,2,2,2,2, 2,2,2,2,2,2,2,2,
    2,2,2,2,2,2,1,2, 2,2,2,2,2,2,2,2, 2,2,2,2,2,2,2,2, 2,2,2,2,2,2,2,2,
    2,2,2,2,2,2,2,2, 2,2,2,2,2,2,2,2, 3,3,3,3,3,3,3,3, 3,3,3,3,3,3,3,3,
    3,3,3,3,3,3,3,3, 3,3,3,3,3,3,3,3, 3,3,3,3,3,3,3,3, 3,3,3,3,3,3,3,3,
    3,3,3,3,3,3,3,3, 3,3,3,3,3,3,3,3, 3,3,3,3,3,3,3,3, 3,3,3,3,3,3,3,3,
    3,3,3,3,3,3,3,3, 3,3,3,3,3,3,3,3, 3,3,1,1,3,3,3,3, 3,3,3,3,3,3,3,1,
};

// Tailored 4-class data/ASCII/UTF-16LE context map for lm == 3:
//   0: 0x00, 1: 0x01..0x3F, 2: 0x40..0x7F, 3: 0x80..0xFF.
CDP_INLINE uint32_t data_ctx4(uint8_t b) {
    if (!b)
        return 0;
    return b < 0x40 ? 1u : (b < 0x80 ? 2u : 3u);
}

constexpr uint32_t kExBase[32] = {
    0,    1,    2,     3,     4,     5,     6,     7,    8,    9,     10,    11,    12,    13,    14,    15,
    16,   18,   22,    30,    46,    78,    142,   270,  526,  1038,  2062,  4110,  8206,  16398, 32782, 65550};
constexpr uint8_t kExBits[32] = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};

CDP_INLINE uint32_t slot_extra_bits(uint32_t slot) { return slot < 16 ? 0 : ((slot - 8) >> 1) - 1; }
CDP_INLINE uint32_t slot_base(uint32_t slot) {
    if (slot < 16)
        return slot + 1;
    const uint32_t b = ((slot - 8) >> 1) - 1;
    return ((2u | (slot & 1)) << b) + 1;
}

inline CDP_NOINLINE bool read_varint(const uint8_t *&p, const uint8_t *end, uint32_t &v) {
    v = 0;
    uint32_t shift = 0;
    for (unsigned i = 0; i < 5; ++i) {
        if (p >= end)
            return false;
        const uint8_t b = *p++;
        if (i == 4 && (b & 0xf0))
            return false;
        v |= uint32_t(b & 0x7f) << shift;
        if (!(b & 0x80))
            return true;
        shift += 7;
    }
    return false;
}

inline CDP_NOINLINE void fill_u8(uint8_t *dst, uint8_t v, size_t n) {
    for (size_t i = 0; i < n; ++i)
        dst[i] = v;
}

inline CDP_NOINLINE void copy_u8(uint8_t *dst, const uint8_t *src, size_t n) {
    size_t i = 0;
    while (i + 8 <= n) {
        write64(dst + i, read64(src + i));
        i += 8;
    }
    while (i < n) {
        dst[i] = src[i];
        ++i;
    }
}

struct BitReader {
    const uint8_t *p, *end;
    uint64_t acc = 0;
    uint32_t bits = 0;

    CDP_NOINLINE void refill() {
        if (bits < 32) {
            if (size_t(end - p) >= 4) {
                acc |= uint64_t(read32(p)) << bits;
                p += 4;
                bits += 32;
            } else {
                while (p < end && bits <= 55) {
                    acc |= uint64_t(*p++) << bits;
                    bits += 8;
                }
            }
        }
    }
    CDP_INLINE uint32_t get_fast(uint32_t n) {
        if (bits < n) {
            acc |= uint64_t(read32(p)) << bits;
            p += 4;
            bits += 32;
        }
        const uint32_t out = uint32_t(acc & ((UINT64_C(1) << n) - 1));
        acc >>= n;
        bits -= n;
        return out;
    }
    CDP_NOINLINE bool get(uint32_t n, uint32_t &out) {
        if (bits < n)
            refill();
        if (bits < n)
            return false;
        out = uint32_t(acc & ((UINT64_C(1) << n) - 1));
        acc >>= n;
        bits -= n;
        return true;
    }
    CDP_NOINLINE bool get_gamma(uint32_t &out) {
        refill();
        if (!bits)
            return false;
        const uint64_t a = acc | (UINT64_C(1) << bits);
        const uint32_t zeros = uint32_t(__builtin_ctzll(a));
        if (zeros >= bits || zeros > 16)
            return false;
        acc >>= (zeros + 1);
        bits -= (zeros + 1);
        uint32_t rem = 0;
        if (zeros && !get(zeros, rem))
            return false;
        out = (1u << zeros) | rem;
        return true;
    }
    inline bool consumed_exact() const {
        if (p != end || bits >= 8)
            return false;
        return acc == 0;
    }
};

inline CDP_NOINLINE bool read_split_model_raw(BitReader &br, uint8_t *sym_tbl, uint32_t *fc_tbl,
                                              uint32_t scale, uint32_t alpha) {
    uint32_t mode = 0;
    if (!br.get(2, mode))
        return false;
    const uint32_t sb = alpha <= 16 ? 4u : (alpha <= 32 ? 5u : 8u);
    if (mode == 0) {
        uint32_t sym = 0;
        if (!br.get(sb, sym) || sym >= alpha)
            return false;
        fill_u8(sym_tbl, uint8_t(sym), scale);
        fc_tbl[sym] = scale;
        return true;
    }
    uint32_t cum = 0;
    if (mode == 1) {
        uint32_t last_nz = 0;
        if (!br.get(sb, last_nz) || last_nz >= alpha)
            return false;
        for (uint32_t i = 0; i < last_nz; ++i) {
            uint32_t pres = 0;
            if (!br.get(1, pres))
                return false;
            if (!pres)
                continue;
            uint32_t f = 0;
            if (!br.get_gamma(f) || !f || cum + f >= scale)
                return false;
            fill_u8(sym_tbl + cum, uint8_t(i), f);
            fc_tbl[i] = f | (cum << 16);
            cum += f;
        }
        const uint32_t f = scale - cum;
        if (!f)
            return false;
        fill_u8(sym_tbl + cum, uint8_t(last_nz), f);
        fc_tbl[last_nz] = f | (cum << 16);
        return true;
    }
    if (mode == 2) {
        uint32_t nz = 0;
        if (!br.get_gamma(nz) || nz < 2 || nz > alpha)
            return false;
        int sym = -1;
        for (uint32_t k = 0; k < nz; ++k) {
            uint32_t d = 0;
            if (!br.get_gamma(d))
                return false;
            sym += int(d);
            if (sym < 0 || uint32_t(sym) >= alpha)
                return false;
            uint32_t f = 0;
            if (k + 1 < nz) {
                if (!br.get_gamma(f) || !f || cum + f >= scale)
                    return false;
            } else {
                f = scale - cum;
                if (!f)
                    return false;
            }
            fill_u8(sym_tbl + cum, uint8_t(sym), f);
            fc_tbl[sym] = f | (cum << 16);
            cum += f;
        }
        return true;
    }
    return false;
}

template <uint32_t Scale, uint32_t Alpha>
inline bool read_split_model(BitReader &br, SplitModel<Scale, Alpha> &m) {
    return read_split_model_raw(br, m.sym, m.fc, Scale, Alpha);
}

inline CDP_NOINLINE uint8_t rans_get_safe_raw(uint32_t &s, const uint8_t *&p, const uint8_t *end,
                                              const uint8_t *sym_tbl, const uint32_t *fc_tbl,
                                              uint32_t sb, bool &ok) {
    const uint32_t slot = s & ((1u << sb) - 1);
    const uint8_t sym = sym_tbl[slot];
    const uint32_t fc = fc_tbl[sym];
    s = (s >> sb) * (fc & 0xffff) + slot - (fc >> 16);
    if (s < kRansL) {
        if (size_t(end - p) < 2) {
            ok = false;
            return 0;
        }
        s = (s << 16) | read16(p);
        p += 2;
    }
    return sym;
}

template <uint32_t SB, uint32_t Scale, uint32_t Alpha>
inline uint8_t model_get_safe(uint32_t &s, const uint8_t *&p, const uint8_t *end,
                              const SplitModel<Scale, Alpha> &m, bool &ok) {
    return rans_get_safe_raw(s, p, end, m.sym, m.fc, SB, ok);
}

template <uint32_t SB, uint32_t Scale, uint32_t Alpha>
CDP_INLINE uint8_t model_get_fast(uint32_t &s, const uint8_t *&p, const SplitModel<Scale, Alpha> &m) {
    const uint32_t slot = s & (Scale - 1);
    const uint8_t sym = m.sym[slot];
    const uint32_t fc = m.fc[sym];
    s = (s >> SB) * (fc & 0xffff) + slot - (fc >> 16);
    if (s < kRansL) {
        s = (s << 16) | read16(p);
        p += 2;
    }
    return sym;
}

inline bool decode_rans4_bulk(const uint8_t *p, const uint8_t *end, uint8_t *dst, size_t n,
                              const SplitModel<1024, 256> *models, bool aligned4) {
    if (!n)
        return p == end;
    if (size_t(end - p) < 16)
        return false;
    uint32_t s0 = read32(p), s1 = read32(p + 4), s2 = read32(p + 8), s3 = read32(p + 12);
    p += 16;
    if (s0 < kRansL || s1 < kRansL || s2 < kRansL || s3 < kRansL)
        return false;
    const auto &m0 = models[0];
    const auto &m1 = aligned4 ? models[1] : models[0];
    const auto &m2 = aligned4 ? models[2] : models[0];
    const auto &m3 = aligned4 ? models[3] : models[0];
    size_t i = 0;
    while (i + 4 <= n && size_t(end - p) >= 8) {
        const uint32_t sl0 = s0 & 1023, sl1 = s1 & 1023, sl2 = s2 & 1023, sl3 = s3 & 1023;
        const uint8_t y0 = m0.sym[sl0], y1 = m1.sym[sl1], y2 = m2.sym[sl2], y3 = m3.sym[sl3];
        const uint32_t f0 = m0.fc[y0], f1 = m1.fc[y1], f2 = m2.fc[y2], f3 = m3.fc[y3];
        dst[i] = y0;
        dst[i + 1] = y1;
        dst[i + 2] = y2;
        dst[i + 3] = y3;
        s0 = (s0 >> 10) * (f0 & 0xffff) + sl0 - (f0 >> 16);
        s1 = (s1 >> 10) * (f1 & 0xffff) + sl1 - (f1 >> 16);
        s2 = (s2 >> 10) * (f2 & 0xffff) + sl2 - (f2 >> 16);
        s3 = (s3 >> 10) * (f3 & 0xffff) + sl3 - (f3 >> 16);
        if (s0 < kRansL) { s0 = (s0 << 16) | read16(p); p += 2; }
        if (s1 < kRansL) { s1 = (s1 << 16) | read16(p); p += 2; }
        if (s2 < kRansL) { s2 = (s2 << 16) | read16(p); p += 2; }
        if (s3 < kRansL) { s3 = (s3 << 16) | read16(p); p += 2; }
        i += 4;
    }
    bool ok = true;
    while (i < n) {
        const uint32_t lane = uint32_t(i & 3);
        uint32_t &st = lane == 0 ? s0 : (lane == 1 ? s1 : (lane == 2 ? s2 : s3));
        dst[i] = model_get_safe<10>(st, p, end, aligned4 ? models[lane] : m0, ok);
        if (!ok)
            return false;
        ++i;
    }
    return s0 == kRansL && s1 == kRansL && s2 == kRansL && s3 == kRansL && p == end;
}

// Compact LZ block decoder: keeps CDPX small while preserving fast-margin + 8-byte wild-copy speed.
inline CDP_NOINLINE DecodeStatus decode_lz_block(uint8_t lm, uint8_t *out, size_t produced,
                                                 size_t block_end, uint32_t seq_cnt, Models *ws,
                                                 uint8_t *lit_ptr, uint8_t *lit_end,
                                                 const uint8_t *p_lit, const uint8_t *e_lit,
                                                 uint32_t s_lit, const uint8_t *p_tok,
                                                 const uint8_t *e_tok, uint32_t s_tok,
                                                 const uint8_t *p_of, const uint8_t *e_of,
                                                 uint32_t s_of, const uint8_t *p_al,
                                                 const uint8_t *e_al, uint32_t s_al, BitReader &br,
                                                 uint32_t (&rep)[4]) {
    const bool bulk = (lm == 0 || lm == 4);
    bool ok = true;
    size_t pos = produced;
    uint32_t r0 = rep[0], r1 = rep[1], r2 = rep[2], r3 = rep[3];

    auto emit_lits_safe = [&](uint32_t count) -> DecodeStatus {
        if (count > block_end - pos)
            return DecodeStatus::output;
        if (bulk) {
            if (count > size_t(lit_end - lit_ptr))
                return DecodeStatus::framing;
            if (lm == 0) {
                if (out + pos != lit_ptr)
                    for (uint32_t k = 0; k < count; ++k)
                        out[pos + k] = lit_ptr[k];
                pos += count;
                lit_ptr += count;
            } else {
                for (uint32_t k = 0; k < count; ++k) {
                    const uint8_t b = pos >= r0 ? out[pos - r0] : 0;
                    out[pos++] = uint8_t(*lit_ptr++ + b);
                }
            }
            return DecodeStatus::ok;
        }
        if (lm == 2) {
            for (uint32_t k = 0; k < count; ++k) {
                out[pos] = model_get_safe<10>(s_lit, p_lit, e_lit, ws->lit[pos & 3], ok);
                ++pos;
            }
        } else if (lm == 1) {
            uint8_t prev = pos ? out[pos - 1] : 0;
            uint32_t k = 0;
            if (pos > produced && count) {
                uint8_t d = model_get_safe<10>(s_lit, p_lit, e_lit, ws->lit[0], ok);
                if (pos >= r0)
                    d = uint8_t(d + out[pos - r0]);
                prev = d;
                out[pos++] = prev;
                ++k;
            }
            for (; k < count; ++k) {
                prev = model_get_safe<10>(s_lit, p_lit, e_lit, ws->lit[kX64Ctx3[prev]], ok);
                out[pos++] = prev;
            }
        } else { // lm == 3
            uint8_t prev = pos ? out[pos - 1] : 0;
            for (uint32_t k = 0; k < count; ++k) {
                prev = model_get_safe<10>(s_lit, p_lit, e_lit, ws->lit[data_ctx4(prev)], ok);
                out[pos++] = prev;
            }
        }
        return ok ? DecodeStatus::ok : DecodeStatus::input;
    };

    uint32_t si = 0;
    // Fast margin loop: eliminates per-symbol bounds checks and uses 8-byte wild-copy for matches.
    for (; si < seq_cnt; ++si) {
        if (CDP_UNLIKELY(size_t(e_tok - p_tok) < 6 || size_t(e_of - p_of) < 2 ||
                         size_t(e_al - p_al) < 2 || size_t(br.end - br.p) < 12 ||
                         block_end - pos < 24 || (!bulk && size_t(e_lit - p_lit) < 12)))
            break;

        const uint8_t tk = model_get_fast<10>(s_tok, p_tok, ws->tok);
        uint32_t ll = tk & 3;
        const uint32_t ml_c = (tk >> 2) & 7;
        const uint32_t ot = tk >> 5;
        if (CDP_UNLIKELY(ll == 3)) {
            const uint32_t c = model_get_fast<8>(s_tok, p_tok, ws->ex);
            const uint32_t eb = kExBits[c];
            ll = 3 + kExBase[c] + (eb ? br.get_fast(eb) : 0u);
        }
        uint32_t ml = ml_c + (ot == 0 ? 1u : 2u);
        if (CDP_UNLIKELY(ml_c == 7)) {
            const uint32_t c = model_get_fast<8>(s_tok, p_tok, ws->ex);
            const uint32_t eb = kExBits[c];
            ml += kExBase[c] + (eb ? br.get_fast(eb) : 0u);
        }

        if (ll) {
            if (!bulk && CDP_LIKELY(ll <= 4 && ll <= block_end - pos)) {
                if (lm == 1) {
                    uint8_t prev = pos ? out[pos - 1] : 0;
                    uint32_t k = 0;
                    if (pos > produced) {
                        uint8_t d = model_get_fast<10>(s_lit, p_lit, ws->lit[0]);
                        if (pos >= r0)
                            d = uint8_t(d + out[pos - r0]);
                        prev = d;
                        out[pos++] = prev;
                        k = 1;
                    }
                    for (; k < ll; ++k) {
                        prev = model_get_fast<10>(s_lit, p_lit, ws->lit[kX64Ctx3[prev]]);
                        out[pos++] = prev;
                    }
                } else if (lm == 2) {
                    for (uint32_t k = 0; k < ll; ++k) {
                        out[pos] = model_get_fast<10>(s_lit, p_lit, ws->lit[pos & 3]);
                        ++pos;
                    }
                } else {
                    uint8_t prev = pos ? out[pos - 1] : 0;
                    for (uint32_t k = 0; k < ll; ++k) {
                        prev = model_get_fast<10>(s_lit, p_lit, ws->lit[data_ctx4(prev)]);
                        out[pos++] = prev;
                    }
                }
            } else if (lm == 0 && CDP_LIKELY(ll <= 8 && size_t(lit_end - lit_ptr) >= 8 &&
                                             block_end - pos >= 8)) {
                if (out + pos != lit_ptr)
                    write64(out + pos, read64(lit_ptr));
                pos += ll;
                lit_ptr += ll;
            } else {
                const auto st = emit_lits_safe(ll);
                if (st != DecodeStatus::ok)
                    return st;
            }
        }

        uint32_t dist;
        if (ot < 4) {
            if (ot == 0) {
                dist = r0;
            } else if (ot == 1) {
                dist = r1;
                r1 = r0;
                r0 = dist;
            } else if (ot == 2) {
                dist = r2;
                r2 = r1;
                r1 = r0;
                r0 = dist;
            } else {
                dist = r3;
                r3 = r2;
                r2 = r1;
                r1 = r0;
                r0 = dist;
            }
        } else {
            const uint32_t sl = ot == 4 ? uint32_t(model_get_fast<8>(s_of, p_of, ws->of_s))
                                        : 28u + uint32_t(model_get_fast<8>(s_of, p_of, ws->of_l));
            dist = slot_base(sl);
            const uint32_t eb = slot_extra_bits(sl);
            if (eb >= 4) {
                const uint32_t low = model_get_fast<8>(s_al, p_al, ws->al);
                const uint32_t hi = eb > 4 ? br.get_fast(eb - 4) : 0u;
                dist += (hi << 4) | low;
            } else if (eb > 0) {
                dist += br.get_fast(eb);
            }
            r3 = r2;
            r2 = r1;
            r1 = r0;
            r0 = dist;
        }
        if (CDP_UNLIKELY(!dist || dist > pos))
            return DecodeStatus::distance;
        if (CDP_UNLIKELY(ml > block_end - pos))
            return DecodeStatus::output;

        const size_t mend = pos + ml;
        if (CDP_LIKELY(dist >= 8 && block_end - mend >= 8 &&
                       (!bulk || mend + 8 <= size_t(lit_ptr - out)))) {
            uint8_t *d = out + pos;
            const uint8_t *s = d - dist;
            write64(d, read64(s));
            if (CDP_UNLIKELY(ml > 8)) {
                size_t c = 8;
                do {
                    write64(d + c, read64(s + c));
                    c += 8;
                } while (c < ml);
            }
            pos = mend;
        } else {
            if (dist >= 8) {
                while (mend - pos >= 8) {
                    write64(out + pos, read64(out + pos - dist));
                    pos += 8;
                }
            } else if (dist == 1 && ml >= 8) {
                const uint64_t fill = uint64_t(out[pos - 1]) * UINT64_C(0x0101010101010101);
                while (mend - pos >= 8) {
                    write64(out + pos, fill);
                    pos += 8;
                }
            }
            while (pos < mend) {
                out[pos] = out[pos - dist];
                ++pos;
            }
        }
    }

    // Safe checked tail loop near end of block/streams.
    for (; si < seq_cnt; ++si) {
        const uint8_t tk = model_get_safe<10>(s_tok, p_tok, e_tok, ws->tok, ok);
        if (!ok)
            return DecodeStatus::input;
        uint32_t ll = tk & 3;
        const uint32_t ml_c = (tk >> 2) & 7;
        const uint32_t ot = tk >> 5;
        if (ll == 3) {
            const uint32_t c = model_get_safe<8>(s_tok, p_tok, e_tok, ws->ex, ok);
            if (!ok || c >= 32)
                return DecodeStatus::input;
            const uint32_t eb = kExBits[c];
            uint32_t rem = 0;
            if (eb && !br.get(eb, rem))
                return DecodeStatus::input;
            ll = 3 + kExBase[c] + rem;
        }
        uint32_t ml = ml_c + (ot == 0 ? 1u : 2u);
        if (ml_c == 7) {
            const uint32_t c = model_get_safe<8>(s_tok, p_tok, e_tok, ws->ex, ok);
            if (!ok || c >= 32)
                return DecodeStatus::input;
            const uint32_t eb = kExBits[c];
            uint32_t rem = 0;
            if (eb && !br.get(eb, rem))
                return DecodeStatus::input;
            ml += kExBase[c] + rem;
        }
        if (ll) {
            const auto st = emit_lits_safe(ll);
            if (st != DecodeStatus::ok)
                return st;
        }
        uint32_t dist;
        if (ot == 0) {
            dist = r0;
        } else if (ot == 1) {
            dist = r1;
            r1 = r0;
            r0 = dist;
        } else if (ot == 2) {
            dist = r2;
            r2 = r1;
            r1 = r0;
            r0 = dist;
        } else if (ot == 3) {
            dist = r3;
            r3 = r2;
            r2 = r1;
            r1 = r0;
            r0 = dist;
        } else {
            uint32_t sl;
            if (ot == 4) {
                sl = model_get_safe<8>(s_of, p_of, e_of, ws->of_s, ok);
                if (!ok || sl >= 28)
                    return DecodeStatus::input;
            } else {
                const uint32_t sub = model_get_safe<8>(s_of, p_of, e_of, ws->of_l, ok);
                if (!ok || sub >= 26)
                    return DecodeStatus::input;
                sl = 28 + sub;
            }
            dist = slot_base(sl);
            const uint32_t eb = slot_extra_bits(sl);
            if (eb >= 4) {
                const uint32_t low = model_get_safe<8>(s_al, p_al, e_al, ws->al, ok);
                if (!ok)
                    return DecodeStatus::input;
                uint32_t hi = 0;
                if (eb > 4 && !br.get(eb - 4, hi))
                    return DecodeStatus::input;
                dist += (hi << 4) | low;
            } else if (eb > 0) {
                uint32_t rem = 0;
                if (!br.get(eb, rem))
                    return DecodeStatus::input;
                dist += rem;
            }
            r3 = r2;
            r2 = r1;
            r1 = r0;
            r0 = dist;
        }
        if (!dist || dist > pos)
            return DecodeStatus::distance;
        if (ml > block_end - pos)
            return DecodeStatus::output;
        const size_t mend = pos + ml;
        while (pos < mend) {
            out[pos] = out[pos - dist];
            ++pos;
        }
    }

    if (pos < block_end) {
        const auto st = emit_lits_safe(uint32_t(block_end - pos));
        if (st != DecodeStatus::ok)
            return st;
    }
    if (bulk ? (lit_ptr != lit_end) : (s_lit != kRansL || p_lit != e_lit))
        return DecodeStatus::framing;
    if (s_tok != kRansL || p_tok != e_tok || s_of != kRansL || p_of != e_of || s_al != kRansL ||
        p_al != e_al || !br.consumed_exact())
        return DecodeStatus::framing;
    rep[0] = r0;
    rep[1] = r1;
    rep[2] = r2;
    rep[3] = r3;
    return DecodeStatus::ok;
}

inline DecodeStatus decode_stream(const uint8_t *input, size_t input_bytes, uint8_t *output,
                                  size_t output_bytes, Models *models, size_t workspace_bytes) {
    if (!models || workspace_bytes < sizeof(Models) || (uintptr_t(models) & 3))
        return DecodeStatus::workspace;
    if ((!input && input_bytes) || (!output && output_bytes))
        return DecodeStatus::framing;
    if (!output_bytes)
        return input_bytes == 0 ? DecodeStatus::ok : DecodeStatus::framing;
    const uint8_t *p = input, *const end = input + input_bytes;
    size_t produced = 0;
    uint32_t rep[4] = {1, 4, 8, 16};

    while (produced < output_bytes) {
        if (p >= end)
            return DecodeStatus::input;
        const uint8_t lm = *p++;
        uint32_t blen = 0;
        if (!read_varint(p, end, blen) || !blen || blen > output_bytes - produced)
            return DecodeStatus::output;
        if (lm == 6) {
            if (size_t(end - p) < blen)
                return DecodeStatus::input;
            copy_u8(output + produced, p, blen);
            p += blen;
            produced += blen;
            continue;
        }
        if (lm == 5 || lm == 7) {
            const bool aligned4 = (lm == 7);
            uint32_t sz_hdr = 0, sz_lit = 0;
            if (!read_varint(p, end, sz_hdr) || !read_varint(p, end, sz_lit))
                return DecodeStatus::input;
            if (size_t(end - p) < size_t(sz_hdr) + sz_lit)
                return DecodeStatus::input;
            BitReader hdr_br{p, p + sz_hdr};
            const uint32_t nctx = aligned4 ? 4u : 1u;
            for (uint32_t c = 0; c < nctx; ++c)
                if (!read_split_model(hdr_br, models->lit[c]))
                    return DecodeStatus::framing;
            if (!hdr_br.consumed_exact())
                return DecodeStatus::framing;
            p += sz_hdr;
            if (!decode_rans4_bulk(p, p + sz_lit, output + produced, blen, models->lit, aligned4))
                return DecodeStatus::framing;
            p += sz_lit;
            produced += blen;
            continue;
        }
        if (lm > 4)
            return DecodeStatus::framing;

        const bool bulk = (lm == 0 || lm == 4);
        uint32_t seq_cnt = 0, lit_cnt = 0, sz_hdr = 0, sz_lit = 0, sz_tok = 0, sz_of = 0, sz_al = 0,
                 sz_bits = 0;
        if (!read_varint(p, end, seq_cnt))
            return DecodeStatus::input;
        if (bulk && (!read_varint(p, end, lit_cnt) || lit_cnt > blen))
            return DecodeStatus::framing;
        if (!read_varint(p, end, sz_hdr) || !read_varint(p, end, sz_lit) ||
            !read_varint(p, end, sz_tok) || !read_varint(p, end, sz_of) ||
            !read_varint(p, end, sz_al) || !read_varint(p, end, sz_bits))
            return DecodeStatus::input;
        const size_t need = size_t(sz_hdr) + sz_lit + sz_tok + sz_of + sz_al + sz_bits;
        if (size_t(end - p) < need)
            return DecodeStatus::input;

        BitReader hdr_br{p, p + sz_hdr};
        const uint32_t nctx = bulk ? 1u : 4u;
        for (uint32_t c = 0; c < nctx; ++c)
            if (!read_split_model(hdr_br, models->lit[c]))
                return DecodeStatus::framing;
        if (!read_split_model(hdr_br, models->tok) || !read_split_model(hdr_br, models->ex) ||
            !read_split_model(hdr_br, models->of_s) || !read_split_model(hdr_br, models->of_l) ||
            !read_split_model(hdr_br, models->al) || !hdr_br.consumed_exact())
            return DecodeStatus::framing;
        p += sz_hdr;

        const uint8_t *p_lit = p, *const e_lit = p + sz_lit;
        p += sz_lit;
        const uint8_t *p_tok = p, *const e_tok = p + sz_tok;
        p += sz_tok;
        const uint8_t *p_of = p, *const e_of = p + sz_of;
        p += sz_of;
        const uint8_t *p_al = p, *const e_al = p + sz_al;
        p += sz_al;
        const uint8_t *p_bits = p, *const e_bits = p + sz_bits;
        p += sz_bits;

        const size_t block_end = produced + blen;
        uint8_t *lit_ptr = nullptr, *lit_end = nullptr;
        uint32_t s_lit = kRansL, s_tok = kRansL, s_of = kRansL, s_al = kRansL;
        auto init_rans = [](const uint8_t *&sp, const uint8_t *se, uint32_t &st) -> DecodeStatus {
            const size_t n = size_t(se - sp);
            if (!n)
                return DecodeStatus::ok;
            if (n < 4)
                return DecodeStatus::input;
            st = read32(sp);
            sp += 4;
            return st >= kRansL ? DecodeStatus::ok : DecodeStatus::framing;
        };
        if (bulk) {
            lit_ptr = output + block_end - lit_cnt;
            lit_end = output + block_end;
            if (!decode_rans4_bulk(p_lit, e_lit, lit_ptr, lit_cnt, models->lit, false))
                return DecodeStatus::framing;
        } else if (auto st = init_rans(p_lit, e_lit, s_lit); st != DecodeStatus::ok) {
            return st;
        }
        if (auto st = init_rans(p_tok, e_tok, s_tok); st != DecodeStatus::ok)
            return st;
        if (auto st = init_rans(p_of, e_of, s_of); st != DecodeStatus::ok)
            return st;
        if (auto st = init_rans(p_al, e_al, s_al); st != DecodeStatus::ok)
            return st;
        BitReader br{p_bits, e_bits};
        const auto st = decode_lz_block(lm, output, produced, block_end, seq_cnt, models, lit_ptr,
                                        lit_end, p_lit, e_lit, s_lit, p_tok, e_tok, s_tok, p_of, e_of,
                                        s_of, p_al, e_al, s_al, br, rep);
        if (st != DecodeStatus::ok)
            return st;
        produced = block_end;
    }
    return p == end ? DecodeStatus::ok : DecodeStatus::framing;
}
} // namespace cdp
