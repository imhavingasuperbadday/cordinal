// Reversible PE64 transforms for format version 5:
//   1. x64 rel32 stream splitter (body + call RVA + jmp disp32 + rip RVA), with SWAR 8-byte fast unsplit.
//   2. .pdata RUNTIME_FUNCTION 3-stream delta-varint transform (begin-prev_end, end-begin, zigzag(unwind-prev)).
// Freestanding: zero allocations, zero CRT dependencies.
#pragma once
#include "decoder/stream.h"
#include "format.h"

namespace cdp {
// Compact lookup tables for x64 RIP-relative instruction opcodes (256 bytes each, in .rdata).
constexpr uint8_t kRexOpLut[256] = {
    0,1,0,1,0,0,0,0, 0,1,0,1,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0,
    0,1,0,1,0,0,0,0, 0,1,0,1,0,0,0,0, 0,1,0,1,0,0,0,0, 1,1,1,1,0,0,0,0,
    0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0,
    0,0,0,1,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0,
    1,1,0,1,0,1,0,0, 1,1,1,1,0,1,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,1,1, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,1,1, 0,0,0,0,0,0,0,1,
};
constexpr uint8_t kNonRexOpLut[256] = {
    0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,1,0,1,0,0,0,0,
    0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0,
    0,0,0,1,0,1,0,0, 1,1,1,1,0,1,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,1, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0,
};
// bit 0: plain/REX 0F + op + ModRM(00,101); bit 1: SSE-prefixed (F2/F3/66 [REX]) 0F + op + ModRM(00,101).
constexpr uint8_t k0fOpLut[256] = {
    0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 3,3,0,0,0,0,0,0, 0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0, 3,3,2,0,2,0,3,3, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 3,3,0,0,3,0,3,0,
    0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,3, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,3,
    0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,1, 0,0,0,0,0,0,1,1, 0,0,0,0,0,0,1,1,
    0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0,
};

// Matches an x64 branch or RIP-relative instruction purely from unchanged prefix bytes.
// Returns prefix length (0 = no match) and sets kind: 1=CALL(RVA), 2=JMP/Jcc(disp32), 3=RIP-rel(RVA).
inline uint32_t x64_match_prefix(const uint8_t *p, size_t rem, uint32_t &kind) {
    const uint8_t b0 = p[0];
    if (b0 == 0xe8) {
        kind = 1;
        return 1;
    }
    if (b0 == 0xe9) {
        kind = 2;
        return 1;
    }
    if (rem >= 2) {
        const uint8_t b1 = p[1];
        if (b0 == 0x0f) {
            if ((b1 & 0xf0) == 0x80) {
                kind = 2;
                return 2;
            }
            if (rem >= 3 && (p[2] & 0xc7) == 5 && (k0fOpLut[b1] & 1)) {
                kind = 3;
                return 3;
            }
            return 0;
        }
        if (b0 == 0xff) {
            if (b1 == 0x15 || b1 == 0x25) {
                kind = 3;
                return 2;
            }
            return 0;
        }
        if ((b0 & 0xf0) == 0x40) {
            if (rem >= 3) {
                if ((p[2] & 0xc7) == 5 && kRexOpLut[b1]) {
                    kind = 3;
                    return 3;
                }
                if (rem >= 4 && b1 == 0x0f && (p[3] & 0xc7) == 5 && (k0fOpLut[p[2]] & 1)) {
                    kind = 3;
                    return 4;
                }
            }
            return 0;
        }
        if ((b1 & 0xc7) == 5 && kNonRexOpLut[b0]) {
            kind = 3;
            return 2;
        }
        if (b0 == 0xf2 || b0 == 0xf3 || b0 == 0x66) {
            const size_t off = (b1 & 0xf0) == 0x40 ? 2u : 1u;
            if (rem >= off + 3 && p[off] == 0x0f && (p[off + 2] & 0xc7) == 5 &&
                (k0fOpLut[p[off + 1]] & 2)) {
                kind = 3;
                return uint32_t(off + 3);
            }
        }
    }
    return 0;
}

CDP_INLINE uint64_t swar_zero_bytes(uint64_t x) {
    return (x - UINT64_C(0x0101010101010101)) & ~x & UINT64_C(0x8080808080808080);
}

// 8-byte SWAR prefilter: lane k (0..7) has 0x80 set if pb[bi+k] might start a matched x64 instruction.
CDP_INLINE uint64_t x64_swar_candidates(uint64_t v0, uint64_t v4) {
    const uint64_t m_br =
        swar_zero_bytes((v0 & UINT64_C(0xfefefefefefefefe)) ^ UINT64_C(0xe8e8e8e8e8e8e8e8)) |
        swar_zero_bytes(v0 ^ UINT64_C(0x0f0f0f0f0f0f0f0f)) |
        swar_zero_bytes(v0 ^ UINT64_C(0xffffffffffffffff));
    const uint64_t m0 =
        swar_zero_bytes((v0 & UINT64_C(0xc7c7c7c7c7c7c7c7)) ^ UINT64_C(0x0505050505050505));
    const uint64_t m4 =
        swar_zero_bytes((v4 & UINT64_C(0xc7c7c7c7c7c7c7c7)) ^ UINT64_C(0x0505050505050505));
    const uint64_t k1 = (m0 >> 8) | ((m4 & UINT64_C(0x000000ff00000000)) << 24);
    const uint64_t k2 = (m0 >> 16) | ((m4 & UINT64_C(0x0000ffff00000000)) << 16);
    const uint64_t k3 = (m0 >> 24) | ((m4 & UINT64_C(0x00ffffff00000000)) << 8);
    return m_br | k1 | k2 | k3 | m4;
}

// Reconstructs one code extent of `ex_sz` bytes at `rva` into `out`, consuming from the split cursors.
inline bool x64_unsplit_extent(const uint8_t *&pb, const uint8_t *eb, const uint8_t *&pc,
                               const uint8_t *ec, const uint8_t *&pj, const uint8_t *ej,
                               const uint8_t *&pr, const uint8_t *er, bool jmp_varint, uint8_t *out,
                               size_t ex_sz, uint32_t rva) {
    size_t at = 0;
    auto read_disp = [&](uint32_t kind, uint32_t next_rva, uint32_t &val) -> bool {
        if (kind == 1) {
            if (size_t(ec - pc) < 4)
                return false;
            val = read32(pc) - next_rva;
            pc += 4;
            return true;
        }
        if (kind == 2) {
            if (jmp_varint) {
                uint32_t zz = 0;
                if (!read_varint(pj, ej, zz))
                    return false;
                val = (zz >> 1) ^ (0u - (zz & 1));
                return true;
            }
            if (size_t(ej - pj) < 4)
                return false;
            val = read32(pj);
            pj += 4;
            return true;
        }
        if (size_t(er - pr) < 4)
            return false;
        val = read32(pr) - next_rva;
        pr += 4;
        return true;
    };

    while (at + 16 <= ex_sz && size_t(eb - pb) >= 12) {
        const uint64_t v0 = read64(pb), v4 = read64(pb + 4);
        const uint64_t mask = x64_swar_candidates(v0, v4);
        if (!mask) {
            write64(out + at, v0);
            at += 8;
            pb += 8;
            continue;
        }
        const uint32_t skip = uint32_t(__builtin_ctzll(mask) >> 3);
        if (skip) {
            write64(out + at, v0);
            at += skip;
            pb += skip;
        }
        uint32_t kind = 0;
        const uint32_t pref = x64_match_prefix(pb, ex_sz - at, kind);
        if (pref) {
            for (uint32_t k = 0; k < pref; ++k)
                out[at + k] = pb[k];
            pb += pref;
            uint32_t val = 0;
            if (!read_disp(kind, rva + uint32_t(at + pref + 4), val))
                return false;
            write32(out + at + pref, val);
            at += pref + 4;
        } else {
            out[at++] = *pb++;
        }
    }
    while (at < ex_sz) {
        if (pb >= eb)
            return false;
        const size_t avail = size_t(eb - pb) < ex_sz - at ? size_t(eb - pb) : ex_sz - at;
        uint32_t kind = 0;
        const uint32_t pref = x64_match_prefix(pb, avail, kind);
        if (pref && ex_sz - at >= pref + 4) {
            for (uint32_t k = 0; k < pref; ++k)
                out[at + k] = pb[k];
            pb += pref;
            uint32_t val = 0;
            if (!read_disp(kind, rva + uint32_t(at + pref + 4), val))
                return false;
            write32(out + at + pref, val);
            at += pref + 4;
        } else {
            out[at++] = *pb++;
        }
    }
    return true;
}

// Reconstructs a .pdata extent of `n` bytes from its 3-stream delta-varint payload.
inline bool pdata_untransform(const uint8_t *src, size_t src_n, uint8_t *dst, size_t n) {
    if (src_n < 12)
        return false;
    const uint32_t nb = read32(src), nl = read32(src + 4), nu = read32(src + 8);
    const size_t cnt = n / 12, rem = n - cnt * 12;
    if (12 + size_t(nb) + nl + nu + rem != src_n)
        return false;
    const uint8_t *pb = src + 12, *const eb = pb + nb;
    const uint8_t *pl = eb, *const el = pl + nl;
    const uint8_t *pu = el, *const eu = pu + nu;
    uint32_t prev_e = 0, prev_u = 0;
    for (size_t i = 0; i < cnt; ++i) {
        uint32_t db = 0, ln = 0, zz = 0;
        if (!read_varint(pb, eb, db) || !read_varint(pl, el, ln) || !read_varint(pu, eu, zz))
            return false;
        const uint32_t b = prev_e + db;
        const uint32_t e = b + ln;
        const uint32_t u = prev_u + ((zz >> 1) ^ (0u - (zz & 1)));
        write32(dst + i * 12, b);
        write32(dst + i * 12 + 4, e);
        write32(dst + i * 12 + 8, u);
        prev_e = e;
        prev_u = u;
    }
    if (pb != eb || pl != el || pu != eu)
        return false;
    if (rem)
        copy_u8(dst + cnt * 12, eu, rem);
    return true;
}
} // namespace cdp
