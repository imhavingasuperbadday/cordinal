// Independent CDX (CDP1 format version 5) host encoder.
// Multi-threaded optimal-DP LZ + multi-context 10-bit rANS + PE64 x64/.pdata transforms.
// Host build tool only (never linked into the freestanding loader or shipping player).
#include "../decoder/stream.h"
#include "../filter.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {
inline uint16_t rd16(const uint8_t *p) { return cdp::read16(p); }
inline uint32_t rd32(const uint8_t *p) { return cdp::read32(p); }
inline uint64_t rd64(const uint8_t *p) { return cdp::read64(p); }
inline void wr16(uint8_t *p, uint16_t v) {
    p[0] = uint8_t(v);
    p[1] = uint8_t(v >> 8);
}
inline void wr32(uint8_t *p, uint32_t v) { cdp::write32(p, v); }

inline void put_varint(std::vector<uint8_t> &out, uint32_t v) {
    while (v >= 0x80) {
        out.push_back(uint8_t((v & 0x7f) | 0x80));
        v >>= 7;
    }
    out.push_back(uint8_t(v));
}

struct BitWriter {
    std::vector<uint8_t> buf;
    uint64_t acc = 0;
    uint32_t bits = 0;
    inline void put(uint32_t val, uint32_t n) {
        acc |= uint64_t(val) << bits;
        bits += n;
        while (bits >= 8) {
            buf.push_back(uint8_t(acc));
            acc >>= 8;
            bits -= 8;
        }
    }
    inline void put_gamma(uint32_t v) {
        const uint32_t len = 31 - __builtin_clz(v);
        put(0, len);
        put(1, 1);
        if (len)
            put(v & ((1u << len) - 1), len);
    }
    void flush() {
        if (bits) {
            buf.push_back(uint8_t(acc));
            acc = 0;
            bits = 0;
        }
    }
};

inline uint32_t dist_to_slot(uint32_t dist) {
    const uint32_t d = dist - 1;
    if (d < 16)
        return d;
    const uint32_t msb = 31 - __builtin_clz(d);
    return 8 + (msb << 1) + ((d >> (msb - 1)) & 1);
}

inline uint32_t ex_to_code(uint32_t v) {
    return v < 16 ? v : (15 + (31 - __builtin_clz(v - 14)));
}

inline uint32_t lit_nctx(uint8_t lm) { return (lm == 0 || lm == 4) ? 1u : 4u; }

inline uint32_t get_lit_ctx(uint8_t lm, size_t pos, uint8_t prev_b, bool after_match) {
    if (lm == 0 || lm == 4)
        return 0;
    if (lm == 1)
        return after_match ? 0u : uint32_t(cdp::kX64Ctx3[prev_b]);
    if (lm == 2)
        return uint32_t(pos & 3);
    return cdp::data_ctx4(prev_b);
}

inline bool use_sub_rep0(uint8_t lm, bool after_match) {
    return (lm == 4) || (lm == 1 && after_match);
}

void normalize_freqs(const uint32_t *counts, uint32_t alpha, uint32_t scale, uint16_t *freqs) {
    uint64_t total = 0;
    uint32_t nz = 0;
    for (uint32_t i = 0; i < alpha; ++i) {
        total += counts[i];
        if (counts[i])
            ++nz;
    }
    std::memset(freqs, 0, alpha * sizeof(uint16_t));
    if (!total) {
        freqs[0] = uint16_t(scale);
        return;
    }
    if (nz == 1) {
        for (uint32_t i = 0; i < alpha; ++i)
            if (counts[i])
                freqs[i] = uint16_t(scale);
        return;
    }
    uint32_t sum = 0;
    for (uint32_t i = 0; i < alpha; ++i) {
        if (!counts[i])
            continue;
        uint32_t f = uint32_t((uint64_t(counts[i]) * scale + (total >> 1)) / total);
        if (!f)
            f = 1;
        freqs[i] = uint16_t(f);
        sum += f;
    }
    while (sum > scale) {
        int best = -1;
        double best_cost = 1e30;
        for (uint32_t i = 0; i < alpha; ++i) {
            if (freqs[i] > 1) {
                const double c = counts[i] * std::log2(double(freqs[i]) / double(freqs[i] - 1));
                if (c < best_cost) {
                    best_cost = c;
                    best = int(i);
                }
            }
        }
        --freqs[best];
        --sum;
    }
    while (sum < scale) {
        int best = -1;
        double best_gain = -1.0;
        for (uint32_t i = 0; i < alpha; ++i) {
            if (counts[i]) {
                const double g = counts[i] * std::log2(double(freqs[i] + 1) / double(freqs[i]));
                if (g > best_gain) {
                    best_gain = g;
                    best = int(i);
                }
            }
        }
        ++freqs[best];
        ++sum;
    }
}

void write_freq_bits(BitWriter &bw, const uint16_t *freqs, uint32_t alpha) {
    uint32_t nz = 0, only = 0, last_nz = 0;
    for (uint32_t i = 0; i < alpha; ++i) {
        if (freqs[i]) {
            ++nz;
            only = i;
            last_nz = i;
        }
    }
    const uint32_t sb = alpha <= 16 ? 4u : (alpha <= 32 ? 5u : 8u);
    if (nz == 1) {
        bw.put(0, 2);
        bw.put(only, sb);
        return;
    }
    auto gb = [](uint32_t v) {
        const uint32_t l = 31 - __builtin_clz(v);
        return 2 * l + 1;
    };
    uint32_t b1 = sb + last_nz, b2 = gb(nz);
    int prev = -1;
    for (uint32_t i = 0; i <= last_nz; ++i) {
        if (freqs[i]) {
            const uint32_t fb = i < last_nz ? gb(freqs[i]) : 0u;
            b1 += fb;
            b2 += gb(uint32_t(i - prev)) + fb;
            prev = int(i);
        }
    }
    if (b1 <= b2) {
        bw.put(1, 2);
        bw.put(last_nz, sb);
        for (uint32_t i = 0; i < last_nz; ++i) {
            if (freqs[i]) {
                bw.put(1, 1);
                bw.put_gamma(freqs[i]);
            } else {
                bw.put(0, 1);
            }
        }
    } else {
        bw.put(2, 2);
        bw.put_gamma(nz);
        prev = -1;
        uint32_t seen = 0;
        for (uint32_t i = 0; i <= last_nz; ++i) {
            if (freqs[i]) {
                ++seen;
                bw.put_gamma(uint32_t(i - prev));
                if (seen < nz)
                    bw.put_gamma(freqs[i]);
                prev = int(i);
            }
        }
    }
}

struct MatchFinder {
    const uint8_t *buf;
    size_t len;
    std::vector<int32_t> head2, head3, prev3, head4, prev4;
    static constexpr uint32_t kH3Bits = 16, kH4Bits = 19;

    MatchFinder(const uint8_t *b, size_t n)
        : buf(b), len(n), head2(65536, -1), head3(1 << kH3Bits, -1), prev3(n, -1),
          head4(1 << kH4Bits, -1), prev4(n, -1) {}

    static inline uint32_t h3(const uint8_t *p) {
        return ((uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16)) * 2654435761u) >>
               (32 - kH3Bits);
    }
    static inline uint32_t h4(const uint8_t *p) { return (rd32(p) * 2654435761u) >> (32 - kH4Bits); }

    inline void insert(size_t pos) {
        if (pos + 2 <= len)
            head2[rd16(buf + pos)] = int32_t(pos);
        if (pos + 3 <= len) {
            const uint32_t hv = h3(buf + pos);
            prev3[pos] = head3[hv];
            head3[hv] = int32_t(pos);
        }
        if (pos + 4 <= len) {
            const uint32_t hv = h4(buf + pos);
            prev4[pos] = head4[hv];
            head4[hv] = int32_t(pos);
        }
    }

    struct Match {
        uint32_t len, dist;
    };

    uint32_t find(size_t pos, size_t block_end, Match *out, uint32_t max_depth = 128) const {
        uint32_t count = 0;
        const size_t max_len = std::min<size_t>(block_end - pos, 65535);
        if (max_len < 2)
            return 0;
        const int32_t p2 = head2[rd16(buf + pos)];
        if (p2 >= 0 && pos - size_t(p2) <= 1024)
            out[count++] = {2, uint32_t(pos - size_t(p2))};
        if (max_len >= 3) {
            int32_t cur = head3[h3(buf + pos)];
            uint32_t dep = 0;
            while (cur >= 0 && dep < 24) {
                ++dep;
                if (buf[cur] == buf[pos] && buf[cur + 1] == buf[pos + 1] && buf[cur + 2] == buf[pos + 2]) {
                    out[count++] = {3, uint32_t(pos - size_t(cur))};
                    break;
                }
                cur = prev3[cur];
            }
        }
        uint32_t best_len = 3;
        if (max_len >= 4) {
            int32_t cur = head4[h4(buf + pos)];
            uint32_t depth = 0;
            const uint32_t want4 = rd32(buf + pos);
            while (cur >= 0 && depth < max_depth) {
                ++depth;
                if (buf[cur + best_len] == buf[pos + best_len] && rd32(buf + cur) == want4) {
                    uint32_t ml = 4;
                    while (ml + 8 <= max_len && rd64(buf + cur + ml) == rd64(buf + pos + ml))
                        ml += 8;
                    while (ml < max_len && buf[cur + ml] == buf[pos + ml])
                        ++ml;
                    if (ml > best_len) {
                        out[count++] = {ml, uint32_t(pos - size_t(cur))};
                        best_len = ml;
                        if (ml >= max_len || count >= 120)
                            break;
                    }
                }
                cur = prev4[cur];
            }
        }
        return count;
    }
};

struct MatchCache {
    std::vector<uint32_t> off;
    std::vector<MatchFinder::Match> items;
    void build(size_t bstart, size_t bend, MatchFinder &mf) {
        const size_t n = bend - bstart;
        off.resize(n + 1);
        items.clear();
        if (items.capacity() < n * 8)
            items.reserve(n * 8);
        MatchFinder::Match tmp[128];
        for (size_t i = 0; i < n; ++i) {
            off[i] = uint32_t(items.size());
            const uint32_t nm = mf.find(bstart + i, bend, tmp, 128);
            mf.insert(bstart + i);
            items.insert(items.end(), tmp, tmp + nm);
        }
        off[n] = uint32_t(items.size());
    }
};

struct Seq {
    uint32_t ll, ml, dist;
    uint8_t rep_idx;
};
struct LitSym {
    uint8_t sym, ctx;
};

struct CostModel {
    float lit_cost[4][256];
    float tok_cost[192], ex_cost[32], ofs_cost[28], ofl_cost[26], al_cost[16];
    uint8_t lm = 0;

    void init_default(uint8_t mode) {
        lm = mode;
        for (int c = 0; c < 4; ++c)
            for (int i = 0; i < 256; ++i)
                lit_cost[c][i] = ((mode == 4) || (mode == 1 && c == 0)) ? (i == 0 ? 4.5f : 7.0f) : 6.2f;
        for (int i = 0; i < 192; ++i)
            tok_cost[i] = 6.5f;
        for (int i = 0; i < 32; ++i)
            ex_cost[i] = 4.5f;
        for (int i = 0; i < 28; ++i)
            ofs_cost[i] = 4.5f;
        for (int i = 0; i < 26; ++i)
            ofl_cost[i] = 4.5f;
        for (int i = 0; i < 16; ++i)
            al_cost[i] = 4.0f;
    }
};

struct DPNode {
    float cost;
    uint32_t prev_pos, dist;
    uint32_t rep[4];
    uint16_t lit_run;
    uint8_t rep_idx;
};

struct DPStep {
    uint32_t pos, len, dist;
    uint8_t rep_idx;
};

struct DPScratch {
    std::vector<DPNode> dp;
    std::vector<DPStep> steps;
};

void parse_block_dp(const uint8_t *buf, size_t bstart, size_t bend, const MatchCache &mc,
                    const CostModel &cm, std::vector<Seq> &seqs, std::vector<LitSym> &lits,
                    uint32_t init_rep[4], DPScratch &scratch) {
    const size_t n = bend - bstart;
    auto &dp = scratch.dp;
    if (dp.size() < n + 1)
        dp.resize(n + 1);
    for (size_t i = 0; i <= n; ++i)
        dp[i].cost = 1e30f;
    dp[0].cost = 0.0f;
    dp[0].lit_run = 0;
    dp[0].rep_idx = 5;
    for (int k = 0; k < 4; ++k)
        dp[0].rep[k] = init_rep[k];

    struct RepMemo {
        uint32_t d = 0, p0 = 0, end = 0;
        bool capped = false;
    } memo[64];

    for (size_t i = 0; i < n; ++i) {
        const DPNode &cur = dp[i];
        if (cur.cost >= 1e29f)
            continue;
        const size_t pos = bstart + i;
        const bool after_match = (cur.lit_run == 0 && i > 0);
        const uint8_t prev_b = pos ? buf[pos - 1] : 0;
        const uint32_t ll_c = cur.lit_run < 3 ? cur.lit_run : 3;
        const float ll_ex_cost = (cur.lit_run >= 3)
                                     ? (cm.ex_cost[ex_to_code(cur.lit_run - 3)] +
                                        cdp::kExBits[ex_to_code(cur.lit_run - 3)])
                                     : 0.0f;

        {
            uint8_t b = buf[pos];
            if (use_sub_rep0(cm.lm, after_match) && pos >= cur.rep[0])
                b = uint8_t(b - buf[pos - cur.rep[0]]);
            const uint32_t ctx = get_lit_ctx(cm.lm, pos, prev_b, after_match);
            const float nc = cur.cost + cm.lit_cost[ctx][b];
            if (nc < dp[i + 1].cost) {
                dp[i + 1].cost = nc;
                dp[i + 1].prev_pos = uint32_t(i);
                dp[i + 1].rep_idx = 5;
                dp[i + 1].lit_run = cur.lit_run < 65000 ? cur.lit_run + 1 : cur.lit_run;
                for (int k = 0; k < 4; ++k)
                    dp[i + 1].rep[k] = cur.rep[k];
            }
        }
        const size_t max_l = std::min<size_t>(bend - pos, 65535);
        for (int r = 0; r < 4; ++r) {
            const uint32_t d = cur.rep[r];
            if (!d || pos < d)
                continue;
            const uint32_t min_l = r == 0 ? 1u : 2u;
            if (max_l < min_l)
                continue;
            const uint8_t *mp = buf + pos - d;
            const uint8_t *pp = buf + pos;
            uint32_t ml = 0;
            // Memoize match end per distance to avoid O(N^2) re-scanning across long repeating runs.
            RepMemo &rm = memo[(d ^ (d >> 4) ^ (d >> 10)) & 63];
            if (rm.d == d && pos >= rm.p0 && pos <= rm.end) {
                const size_t avail = std::min<size_t>(rm.end - pos, max_l);
                ml = uint32_t(avail);
                if (rm.capped) {
                    while (ml + 8 <= max_l && rd64(mp + ml) == rd64(pp + ml))
                        ml += 8;
                    while (ml < max_l && mp[ml] == pp[ml])
                        ++ml;
                    if (pos + ml >= rm.end) {
                        rm.p0 = uint32_t(pos);
                        rm.end = uint32_t(pos + ml);
                        rm.capped = (ml == 65535 && pos + ml < bend);
                    }
                }
                if (ml < min_l)
                    continue;
            } else {
                if (min_l == 1) {
                    if (*mp != *pp)
                        continue;
                } else {
                    if (rd16(mp) != rd16(pp))
                        continue;
                }
                ml = min_l;
                while (ml + 8 <= max_l && rd64(mp + ml) == rd64(pp + ml))
                    ml += 8;
                while (ml < max_l && mp[ml] == pp[ml])
                    ++ml;
                rm.d = d;
                rm.p0 = uint32_t(pos);
                rm.end = uint32_t(pos + ml);
                rm.capped = (ml == 65535 && pos + ml < bend);
            }
            const uint32_t tok_base = ll_c | (uint32_t(r) << 5);
            for (uint32_t l = min_l; l <= ml; ++l) {
                if (l > 12 && l < ml)
                    l = ml;
                const uint32_t ml_off = l - min_l;
                const uint32_t ml_c = ml_off < 7 ? ml_off : 7;
                float c = cm.tok_cost[tok_base | (ml_c << 2)] + ll_ex_cost;
                if (ml_off >= 7) {
                    const uint32_t ec = ex_to_code(ml_off - 7);
                    c += cm.ex_cost[ec] + cdp::kExBits[ec];
                }
                const float nc = cur.cost + c;
                if (nc < dp[i + l].cost) {
                    DPNode &nxt = dp[i + l];
                    nxt.cost = nc;
                    nxt.prev_pos = uint32_t(i);
                    nxt.dist = d;
                    nxt.rep_idx = uint8_t(r);
                    nxt.lit_run = 0;
                    nxt.rep[0] = d;
                    int dk = 1;
                    for (int k = 0; k < 4; ++k)
                        if (k != r)
                            nxt.rep[dk++] = cur.rep[k];
                }
            }
        }
        for (uint32_t mi = mc.off[i]; mi < mc.off[i + 1]; ++mi) {
            const uint32_t d = mc.items[mi].dist, ml = mc.items[mi].len;
            const uint32_t min_l = d <= 1024 ? 2u : 3u;
            if (ml < min_l)
                continue;
            const uint32_t sl = dist_to_slot(d);
            const uint32_t ot = sl < 28 ? 4u : 5u;
            const uint32_t tok_base = ll_c | (ot << 5);
            const float ofs_c = sl < 28 ? cm.ofs_cost[sl] : cm.ofl_cost[sl - 28];
            const uint32_t eb = cdp::slot_extra_bits(sl);
            const float eb_c = (eb >= 4)
                                   ? (float(eb - 4) + cm.al_cost[(d - cdp::slot_base(sl)) & 15])
                                   : float(eb);
            for (uint32_t l = min_l; l <= ml; ++l) {
                if (l > 12 && l < ml)
                    l = ml;
                const uint32_t ml_off = l - 2u;
                const uint32_t ml_c = ml_off < 7 ? ml_off : 7;
                float c = cm.tok_cost[tok_base | (ml_c << 2)];
                if (cur.lit_run >= 3)
                    c += ll_ex_cost;
                if (ml_off >= 7) {
                    const uint32_t ec = ex_to_code(ml_off - 7);
                    c += cm.ex_cost[ec] + cdp::kExBits[ec];
                }
                c += ofs_c;
                c += eb_c;
                const float nc = cur.cost + c;
                if (nc < dp[i + l].cost) {
                    DPNode &nxt = dp[i + l];
                    nxt.cost = nc;
                    nxt.prev_pos = uint32_t(i);
                    nxt.dist = d;
                    nxt.rep_idx = 4;
                    nxt.lit_run = 0;
                    nxt.rep[0] = d;
                    nxt.rep[1] = cur.rep[0];
                    nxt.rep[2] = cur.rep[1];
                    nxt.rep[3] = cur.rep[2];
                }
            }
        }
    }

    auto &steps = scratch.steps;
    steps.clear();
    uint32_t at = uint32_t(n);
    while (at > 0) {
        const DPNode &nd = dp[at];
        steps.push_back({nd.prev_pos, at - nd.prev_pos, nd.dist, nd.rep_idx});
        at = nd.prev_pos;
    }
    std::reverse(steps.begin(), steps.end());

    seqs.clear();
    lits.clear();
    uint32_t rep[4] = {init_rep[0], init_rep[1], init_rep[2], init_rep[3]};
    uint32_t pending_ll = 0;
    for (const auto &st : steps) {
        if (st.rep_idx == 5) {
            const size_t pos = bstart + st.pos;
            const bool after_match = (pending_ll == 0 && st.pos > 0);
            const uint8_t prev_b = pos ? buf[pos - 1] : 0;
            uint8_t b = buf[pos];
            if (use_sub_rep0(cm.lm, after_match) && pos >= rep[0])
                b = uint8_t(b - buf[pos - rep[0]]);
            lits.push_back({b, uint8_t(get_lit_ctx(cm.lm, pos, prev_b, after_match))});
            ++pending_ll;
        } else {
            seqs.push_back({pending_ll, st.len, st.dist, st.rep_idx});
            pending_ll = 0;
            if (st.rep_idx < 4) {
                const uint32_t d = rep[st.rep_idx];
                for (int k = st.rep_idx; k > 0; --k)
                    rep[k] = rep[k - 1];
                rep[0] = d;
            } else {
                rep[3] = rep[2];
                rep[2] = rep[1];
                rep[1] = rep[0];
                rep[0] = st.dist;
            }
        }
    }
    for (int k = 0; k < 4; ++k)
        init_rep[k] = rep[k];
}

void update_costs(CostModel &cm, const std::vector<Seq> &seqs, const std::vector<LitSym> &lits) {
    uint32_t lc[4][256] = {}, tc[192] = {}, ec[32] = {}, osc[28] = {}, olc[26] = {}, ac[16] = {};
    for (const auto &l : lits)
        ++lc[l.ctx][l.sym];
    for (const auto &sq : seqs) {
        const uint32_t ll_c = sq.ll < 3 ? sq.ll : 3;
        const uint32_t base_ml = sq.rep_idx == 0 ? 1u : 2u;
        const uint32_t ml_off = sq.ml - base_ml;
        const uint32_t ml_c = ml_off < 7 ? ml_off : 7;
        uint32_t sl = 0, ot = sq.rep_idx;
        if (sq.rep_idx == 4) {
            sl = dist_to_slot(sq.dist);
            if (sl < 28) {
                ot = 4;
                ++osc[sl];
            } else {
                ot = 5;
                ++olc[sl - 28];
            }
        }
        ++tc[ll_c | (ml_c << 2) | (ot << 5)];
        if (sq.ll >= 3)
            ++ec[ex_to_code(sq.ll - 3)];
        if (ml_off >= 7)
            ++ec[ex_to_code(ml_off - 7)];
        if (sq.rep_idx == 4 && cdp::slot_extra_bits(sl) >= 4)
            ++ac[(sq.dist - cdp::slot_base(sl)) & 15];
    }
    auto to_bits = [](const uint32_t *cnt, float *cost, uint32_t a) {
        double tot = 0;
        for (uint32_t i = 0; i < a; ++i)
            tot += cnt[i];
        if (tot < 1.0)
            tot = 1.0;
        for (uint32_t i = 0; i < a; ++i)
            cost[i] = float(-std::log2((cnt[i] + 0.5) / (tot + a * 0.5)));
    };
    for (int c = 0; c < 4; ++c)
        to_bits(lc[c], cm.lit_cost[c], 256);
    to_bits(tc, cm.tok_cost, 192);
    to_bits(ec, cm.ex_cost, 32);
    to_bits(osc, cm.ofs_cost, 28);
    to_bits(olc, cm.ofl_cost, 26);
    to_bits(ac, cm.al_cost, 16);
}

std::vector<uint8_t> serialize_pure_rans(const uint8_t *buf, size_t blen, bool aligned4) {
    const uint32_t nctx = aligned4 ? 4u : 1u;
    uint32_t lc[4][256] = {};
    for (size_t i = 0; i < blen; ++i)
        ++lc[aligned4 ? (i & 3) : 0][buf[i]];
    uint16_t lf[4][256], lcum[4][256];
    for (uint32_t c = 0; c < nctx; ++c) {
        normalize_freqs(lc[c], 256, cdp::kLitScale, lf[c]);
        uint16_t a = 0;
        for (int i = 0; i < 256; ++i) {
            lcum[c][i] = a;
            a += lf[c][i];
        }
    }
    uint32_t s[4] = {cdp::kRansL, cdp::kRansL, cdp::kRansL, cdp::kRansL};
    std::vector<uint16_t> w;
    w.reserve(blen / 2 + 16);
    for (size_t i = blen; i-- > 0;) {
        const uint8_t sym = buf[i];
        const uint32_t lane = uint32_t(i & 3);
        const uint32_t c = aligned4 ? lane : 0u;
        const uint32_t f = lf[c][sym];
        if (s[lane] >= (uint64_t(f) << (32 - cdp::kLitBits))) {
            w.push_back(uint16_t(s[lane] & 0xffff));
            s[lane] >>= 16;
        }
        s[lane] = ((s[lane] / f) << cdp::kLitBits) + (s[lane] % f) + lcum[c][sym];
    }
    BitWriter bw_hdr;
    for (uint32_t c = 0; c < nctx; ++c)
        write_freq_bits(bw_hdr, lf[c], 256);
    bw_hdr.flush();

    std::vector<uint8_t> out;
    out.push_back(aligned4 ? 7 : 5);
    put_varint(out, uint32_t(blen));
    put_varint(out, uint32_t(bw_hdr.buf.size()));
    const uint32_t sz_lit = uint32_t(16 + w.size() * 2);
    put_varint(out, sz_lit);
    out.insert(out.end(), bw_hdr.buf.begin(), bw_hdr.buf.end());
    const size_t p0 = out.size();
    out.resize(p0 + sz_lit);
    for (int k = 0; k < 4; ++k)
        wr32(out.data() + p0 + k * 4, s[k]);
    uint8_t *wp = out.data() + p0 + 16;
    for (size_t i = w.size(); i-- > 0;) {
        wr16(wp, w[i]);
        wp += 2;
    }
    return out;
}

std::vector<uint8_t> serialize_block(size_t blen, uint8_t lm, const std::vector<Seq> &seqs,
                                     const std::vector<LitSym> &lits) {
    const uint32_t nctx = lit_nctx(lm);
    const bool bulk4 = (lm == 0 || lm == 4);
    uint32_t lc[4][256] = {}, tc[192] = {}, ec[32] = {}, osc[28] = {}, olc[26] = {}, ac[16] = {};
    for (const auto &l : lits)
        ++lc[l.ctx][l.sym];

    struct TokSym {
        uint8_t is_ex, sym;
    };
    struct OfSym {
        uint8_t is_long, sym;
    };
    std::vector<TokSym> toks;
    std::vector<OfSym> ofs;
    std::vector<uint8_t> als;
    toks.reserve(seqs.size() * 2);
    ofs.reserve(seqs.size());
    als.reserve(seqs.size());
    BitWriter bw_bits;

    for (const auto &sq : seqs) {
        const uint32_t ll_c = sq.ll < 3 ? sq.ll : 3;
        const uint32_t base_ml = sq.rep_idx == 0 ? 1u : 2u;
        const uint32_t ml_off = sq.ml - base_ml;
        const uint32_t ml_c = ml_off < 7 ? ml_off : 7;
        uint32_t sl = 0, ot = sq.rep_idx;
        if (sq.rep_idx == 4) {
            sl = dist_to_slot(sq.dist);
            ot = sl < 28 ? 4u : 5u;
        }
        const uint8_t tk = uint8_t(ll_c | (ml_c << 2) | (ot << 5));
        ++tc[tk];
        toks.push_back({0, tk});
        if (sq.ll >= 3) {
            const uint32_t v = sq.ll - 3, c = ex_to_code(v);
            ++ec[c];
            toks.push_back({1, uint8_t(c)});
            if (cdp::kExBits[c])
                bw_bits.put(v - cdp::kExBase[c], cdp::kExBits[c]);
        }
        if (ml_off >= 7) {
            const uint32_t v = ml_off - 7, c = ex_to_code(v);
            ++ec[c];
            toks.push_back({1, uint8_t(c)});
            if (cdp::kExBits[c])
                bw_bits.put(v - cdp::kExBase[c], cdp::kExBits[c]);
        }
        if (sq.rep_idx == 4) {
            if (sl < 28) {
                ++osc[sl];
                ofs.push_back({0, uint8_t(sl)});
            } else {
                ++olc[sl - 28];
                ofs.push_back({1, uint8_t(sl - 28)});
            }
            const uint32_t eb = cdp::slot_extra_bits(sl);
            if (eb > 0) {
                const uint32_t rem = sq.dist - cdp::slot_base(sl);
                if (eb >= 4) {
                    const uint8_t lo = uint8_t(rem & 15);
                    ++ac[lo];
                    als.push_back(lo);
                    if (eb > 4)
                        bw_bits.put(rem >> 4, eb - 4);
                } else {
                    bw_bits.put(rem, eb);
                }
            }
        }
    }
    bw_bits.flush();

    uint16_t lf[4][256], lcum[4][256];
    for (uint32_t c = 0; c < nctx; ++c) {
        normalize_freqs(lc[c], 256, cdp::kLitScale, lf[c]);
        uint16_t a = 0;
        for (int i = 0; i < 256; ++i) {
            lcum[c][i] = a;
            a += lf[c][i];
        }
    }
    uint16_t tf[192], tcum[192], ef[32], ecum[32], osf[28], oscum[28], olf[26], olcum[26], af[16],
        acum[16];
    normalize_freqs(tc, 192, 1024, tf);
    normalize_freqs(ec, 32, 256, ef);
    normalize_freqs(osc, 28, 256, osf);
    normalize_freqs(olc, 26, 256, olf);
    normalize_freqs(ac, 16, 256, af);
    auto make_cum = [](const uint16_t *f, uint16_t *cm, uint32_t a) {
        uint16_t acc = 0;
        for (uint32_t i = 0; i < a; ++i) {
            cm[i] = acc;
            acc += f[i];
        }
    };
    make_cum(tf, tcum, 192);
    make_cum(ef, ecum, 32);
    make_cum(osf, oscum, 28);
    make_cum(olf, olcum, 26);
    make_cum(af, acum, 16);

    std::vector<uint16_t> w_lit;
    uint32_t sl[4] = {cdp::kRansL, cdp::kRansL, cdp::kRansL, cdp::kRansL};
    if (bulk4) {
        for (size_t i = lits.size(); i-- > 0;) {
            const uint8_t sym = lits[i].sym;
            const uint32_t lane = uint32_t(i & 3);
            const uint32_t f = lf[0][sym];
            if (sl[lane] >= (uint64_t(f) << (32 - cdp::kLitBits))) {
                w_lit.push_back(uint16_t(sl[lane] & 0xffff));
                sl[lane] >>= 16;
            }
            sl[lane] = ((sl[lane] / f) << cdp::kLitBits) + (sl[lane] % f) + lcum[0][sym];
        }
    } else {
        for (size_t i = lits.size(); i-- > 0;) {
            const uint8_t c = lits[i].ctx, sym = lits[i].sym;
            const uint32_t f = lf[c][sym];
            if (sl[0] >= (uint64_t(f) << (32 - cdp::kLitBits))) {
                w_lit.push_back(uint16_t(sl[0] & 0xffff));
                sl[0] >>= 16;
            }
            sl[0] = ((sl[0] / f) << cdp::kLitBits) + (sl[0] % f) + lcum[c][sym];
        }
    }

    std::vector<uint16_t> w_tok, w_of, w_al;
    uint32_t s_tok = cdp::kRansL, s_of = cdp::kRansL, s_al = cdp::kRansL;
    for (size_t i = toks.size(); i-- > 0;) {
        const uint8_t sym = toks[i].sym;
        if (!toks[i].is_ex) {
            const uint32_t f = tf[sym];
            if (s_tok >= (uint64_t(f) << 22)) {
                w_tok.push_back(uint16_t(s_tok & 0xffff));
                s_tok >>= 16;
            }
            s_tok = ((s_tok / f) << 10) + (s_tok % f) + tcum[sym];
        } else {
            const uint32_t f = ef[sym];
            if (s_tok >= (uint64_t(f) << 24)) {
                w_tok.push_back(uint16_t(s_tok & 0xffff));
                s_tok >>= 16;
            }
            s_tok = ((s_tok / f) << 8) + (s_tok % f) + ecum[sym];
        }
    }
    for (size_t i = ofs.size(); i-- > 0;) {
        const uint8_t sym = ofs[i].sym;
        const uint32_t f = ofs[i].is_long ? olf[sym] : osf[sym];
        const uint32_t cm = ofs[i].is_long ? olcum[sym] : oscum[sym];
        if (s_of >= (uint64_t(f) << 24)) {
            w_of.push_back(uint16_t(s_of & 0xffff));
            s_of >>= 16;
        }
        s_of = ((s_of / f) << 8) + (s_of % f) + cm;
    }
    for (size_t i = als.size(); i-- > 0;) {
        const uint8_t sym = als[i];
        const uint32_t f = af[sym];
        if (s_al >= (uint64_t(f) << 24)) {
            w_al.push_back(uint16_t(s_al & 0xffff));
            s_al >>= 16;
        }
        s_al = ((s_al / f) << 8) + (s_al % f) + acum[sym];
    }

    BitWriter bw_hdr;
    for (uint32_t c = 0; c < nctx; ++c)
        write_freq_bits(bw_hdr, lf[c], 256);
    write_freq_bits(bw_hdr, tf, 192);
    write_freq_bits(bw_hdr, ef, 32);
    write_freq_bits(bw_hdr, osf, 28);
    write_freq_bits(bw_hdr, olf, 26);
    write_freq_bits(bw_hdr, af, 16);
    bw_hdr.flush();

    std::vector<uint8_t> out;
    out.push_back(lm);
    put_varint(out, uint32_t(blen));
    put_varint(out, uint32_t(seqs.size()));
    if (bulk4)
        put_varint(out, uint32_t(lits.size()));
    const uint32_t sz_lit = lits.empty() ? 0u : uint32_t((bulk4 ? 16 : 4) + w_lit.size() * 2);
    const uint32_t sz_tok = toks.empty() ? 0u : uint32_t(4 + w_tok.size() * 2);
    const uint32_t sz_of = ofs.empty() ? 0u : uint32_t(4 + w_of.size() * 2);
    const uint32_t sz_al = als.empty() ? 0u : uint32_t(4 + w_al.size() * 2);
    put_varint(out, uint32_t(bw_hdr.buf.size()));
    put_varint(out, sz_lit);
    put_varint(out, sz_tok);
    put_varint(out, sz_of);
    put_varint(out, sz_al);
    put_varint(out, uint32_t(bw_bits.buf.size()));
    out.insert(out.end(), bw_hdr.buf.begin(), bw_hdr.buf.end());

    if (sz_lit) {
        const size_t p0 = out.size();
        out.resize(p0 + sz_lit);
        const int ns = bulk4 ? 4 : 1;
        for (int k = 0; k < ns; ++k)
            wr32(out.data() + p0 + k * 4, sl[k]);
        uint8_t *wp = out.data() + p0 + ns * 4;
        for (size_t i = w_lit.size(); i-- > 0;) {
            wr16(wp, w_lit[i]);
            wp += 2;
        }
    }
    auto write1 = [&](uint32_t sz, uint32_t s0, const std::vector<uint16_t> &w) {
        if (!sz)
            return;
        const size_t p0 = out.size();
        out.resize(p0 + sz);
        wr32(out.data() + p0, s0);
        uint8_t *wp = out.data() + p0 + 4;
        for (size_t i = w.size(); i-- > 0;) {
            wr16(wp, w[i]);
            wp += 2;
        }
    };
    write1(sz_tok, s_tok, w_tok);
    write1(sz_of, s_of, w_of);
    write1(sz_al, s_al, w_al);
    out.insert(out.end(), bw_bits.buf.begin(), bw_bits.buf.end());
    return out;
}

std::vector<uint8_t> encode_cdx_stream(const uint8_t *buf, size_t len, int stream_kind,
                                       size_t block_size) {
    std::vector<uint8_t> out;
    if (!len)
        return out;
    uint32_t rep[4] = {1, 4, 8, 16};
    MatchFinder mf(buf, len);
    DPScratch scratch;
    MatchCache mc;
    size_t mf_pos = 0;

    for (size_t bstart = 0; bstart < len; bstart += block_size) {
        const size_t bend = std::min(bstart + block_size, len);
        const size_t blen = bend - bstart;
        while (mf_pos < bstart)
            mf.insert(mf_pos++);
        mc.build(bstart, bend, mf);
        mf_pos = bend;

        uint8_t modes[5];
        int nmodes = 0;
        if (stream_kind == 1) {
            modes[0] = 2;
            modes[1] = 0;
            nmodes = 2;
        } else if (stream_kind == 0) {
            modes[0] = 1;
            modes[1] = 4;
            modes[2] = 0;
            nmodes = 3;
        } else {
            modes[0] = 3;
            modes[1] = 1;
            modes[2] = 4;
            modes[3] = 2;
            modes[4] = 0;
            nmodes = 5;
        }

        uint8_t best_lm = modes[0];
        size_t best_est = SIZE_MAX;
        CostModel best_cm;
        std::vector<Seq> best_seqs;
        std::vector<LitSym> best_lits;
        std::vector<Seq> seqs;
        std::vector<LitSym> lits;
        for (int mi = 0; mi < nmodes; ++mi) {
            const uint8_t lm = modes[mi];
            CostModel cm;
            cm.init_default(lm);
            uint32_t r1[4];
            std::memcpy(r1, rep, 16);
            parse_block_dp(buf, bstart, bend, mc, cm, seqs, lits, r1, scratch);
            auto blk = serialize_block(blen, lm, seqs, lits);
            if (blk.size() < best_est) {
                best_est = blk.size();
                best_lm = lm;
                best_cm = cm;
                best_seqs.swap(seqs);
                best_lits.swap(lits);
            }
        }
        update_costs(best_cm, best_seqs, best_lits);
        uint32_t r2[4];
        std::memcpy(r2, rep, 16);
        parse_block_dp(buf, bstart, bend, mc, best_cm, best_seqs, best_lits, r2, scratch);
        update_costs(best_cm, best_seqs, best_lits);
        uint32_t r3[4];
        std::memcpy(r3, rep, 16);
        parse_block_dp(buf, bstart, bend, mc, best_cm, best_seqs, best_lits, r3, scratch);

        auto blk = serialize_block(blen, best_lm, best_seqs, best_lits);
        if (blen <= 32768 || blk.size() > blen * 65 / 100) {
            auto pr0 = serialize_pure_rans(buf + bstart, blen, false);
            if (pr0.size() < blk.size()) {
                blk = std::move(pr0);
                std::memcpy(r3, rep, 16);
            }
            if (stream_kind == 1 || stream_kind == 2) {
                auto pr1 = serialize_pure_rans(buf + bstart, blen, true);
                if (pr1.size() < blk.size()) {
                    blk = std::move(pr1);
                    std::memcpy(r3, rep, 16);
                }
            }
        }
        if (blk.size() >= blen + 6) {
            out.push_back(6);
            put_varint(out, uint32_t(blen));
            out.insert(out.end(), buf + bstart, buf + bend);
        } else {
            out.insert(out.end(), blk.begin(), blk.end());
            std::memcpy(rep, r3, 16);
        }
    }
    return out;
}

std::vector<uint8_t> pdata_transform(const uint8_t *src, size_t n) {
    const size_t cnt = n / 12;
    std::vector<uint8_t> sb, sl, su;
    sb.reserve(cnt * 2);
    sl.reserve(cnt * 2);
    su.reserve(cnt * 2);
    uint32_t prev_e = 0, prev_u = 0;
    for (size_t i = 0; i < cnt; ++i) {
        const uint32_t b = rd32(src + i * 12);
        const uint32_t e = rd32(src + i * 12 + 4);
        const uint32_t u = rd32(src + i * 12 + 8);
        const int32_t sdu = int32_t(u - prev_u);
        const uint32_t zz = (uint32_t(sdu) << 1) ^ uint32_t(sdu >> 31);
        put_varint(sb, b - prev_e);
        put_varint(sl, e - b);
        put_varint(su, zz);
        prev_e = e;
        prev_u = u;
    }
    std::vector<uint8_t> out(12);
    wr32(out.data(), uint32_t(sb.size()));
    wr32(out.data() + 4, uint32_t(sl.size()));
    wr32(out.data() + 8, uint32_t(su.size()));
    out.insert(out.end(), sb.begin(), sb.end());
    out.insert(out.end(), sl.begin(), sl.end());
    out.insert(out.end(), su.begin(), su.end());
    out.insert(out.end(), src + cnt * 12, src + n);
    return out;
}

struct ExtentDesc {
    uint32_t offset, rva, size, kind; // kind: 0=other, 1=code, 2=pdata
};

struct ChunkJob {
    int index = 0;
    std::string raw_path, out_path;
    std::vector<ExtentDesc> extents;
    std::vector<uint8_t> raw;
    bool has_code = false;
    bool has_pdata = false;
    bool use_pdata = false;
    bool use_jmp_var = false;
    std::vector<uint8_t> streams[5]; // 0=body, 1=call, 2=jmp, 3=rip, 4=other
    std::vector<uint8_t> encoded[5];
    size_t comp_bytes = 0;
    uint32_t tr_adler = 0;
    bool ok = false;
    std::string err;
};

struct StreamTask {
    size_t job_idx = 0;
    int sidx = 0;
    int stream_kind = 0;
    size_t block_size = 0;
    size_t bytes = 0;
};

std::vector<uint8_t> read_file(const std::string &path) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f)
        throw std::string("cannot read ") + path;
    const std::streampos end = f.tellg();
    if (end < 0)
        throw std::string("cannot stat ") + path;
    std::vector<uint8_t> buf(static_cast<size_t>(end));
    if (!buf.empty()) {
        f.seekg(0, std::ios::beg);
        if (!f.read(reinterpret_cast<char *>(buf.data()), std::streamsize(buf.size())))
            throw std::string("read failed ") + path;
    }
    return buf;
}

void write_file(const std::string &path, const std::vector<uint8_t> &data) {
    std::ofstream f(path, std::ios::binary);
    if (!f)
        throw std::string("cannot write ") + path;
    if (!data.empty())
        f.write(reinterpret_cast<const char *>(data.data()), std::streamsize(data.size()));
    if (!f)
        throw std::string("write failed ") + path;
}

void prep_chunk_job(ChunkJob &job) try {
    job.raw = read_file(job.raw_path);
    const auto &raw = job.raw;
    bool has_code = false, has_pdata = false;
    size_t code_bytes = 0, other_bytes = 0;
    for (const auto &ex : job.extents) {
        if (uint64_t(ex.offset) + ex.size > raw.size()) {
            job.err = "extent out of range";
            return;
        }
        if (ex.kind == 1) {
            has_code = true;
            code_bytes += ex.size;
        } else {
            if (ex.kind == 2)
                has_pdata = true;
            other_bytes += ex.size;
        }
    }

    std::vector<uint8_t> body, call, jmp_raw, jmp_var, rip, other_delta, other_raw;
    body.reserve(code_bytes);
    call.reserve(code_bytes / 12 + 16);
    jmp_raw.reserve(code_bytes / 16 + 16);
    jmp_var.reserve(code_bytes / 16 + 16);
    rip.reserve(code_bytes / 16 + 16);
    other_raw.reserve(other_bytes);
    other_delta.reserve(other_bytes);
    bool pdata_fits = has_pdata;
    for (const auto &ex : job.extents) {
        const uint8_t *p = raw.data() + ex.offset;
        if (ex.kind == 1) {
            size_t at = 0;
            while (at < ex.size) {
                uint32_t kind = 0;
                const uint32_t pref = cdp::x64_match_prefix(p + at, ex.size - at, kind);
                if (pref && ex.size - at >= pref + 4) {
                    body.insert(body.end(), p + at, p + at + pref);
                    const uint32_t disp = rd32(p + at + pref);
                    const uint32_t next_rva = ex.rva + uint32_t(at + pref + 4);
                    uint8_t tmp[4];
                    if (kind == 1) {
                        wr32(tmp, disp + next_rva);
                        call.insert(call.end(), tmp, tmp + 4);
                    } else if (kind == 2) {
                        wr32(tmp, disp);
                        jmp_raw.insert(jmp_raw.end(), tmp, tmp + 4);
                        const int32_t sd = int32_t(disp);
                        put_varint(jmp_var, (uint32_t(sd) << 1) ^ uint32_t(sd >> 31));
                    } else {
                        wr32(tmp, disp + next_rva);
                        rip.insert(rip.end(), tmp, tmp + 4);
                    }
                    at += pref + 4;
                } else {
                    body.push_back(p[at++]);
                }
            }
        } else if (ex.kind == 2) {
            other_raw.insert(other_raw.end(), p, p + ex.size);
            auto pd = pdata_transform(p, ex.size);
            if (pd.size() + 4 <= ex.size) {
                uint8_t hdr[4];
                wr32(hdr, uint32_t(pd.size()));
                other_delta.insert(other_delta.end(), hdr, hdr + 4);
                other_delta.insert(other_delta.end(), pd.begin(), pd.end());
            } else {
                pdata_fits = false;
            }
        } else {
            other_raw.insert(other_raw.end(), p, p + ex.size);
            other_delta.insert(other_delta.end(), p, p + ex.size);
        }
    }

    job.has_code = has_code;
    job.has_pdata = has_pdata;
    job.use_pdata = has_pdata && pdata_fits;
    job.use_jmp_var = has_code && !jmp_raw.empty() && jmp_var.size() <= jmp_raw.size();
    job.streams[0] = std::move(body);
    job.streams[1] = std::move(call);
    job.streams[2] = job.use_jmp_var ? std::move(jmp_var) : std::move(jmp_raw);
    job.streams[3] = std::move(rip);
    job.streams[4] = job.use_pdata ? std::move(other_delta) : std::move(other_raw);
    job.ok = true;
} catch (const std::string &e) {
    job.err = e;
} catch (const std::exception &e) {
    job.err = e.what();
}

void finalize_chunk_job(ChunkJob &job) try {
    if (!job.ok)
        return;
    job.ok = false;
    const auto &raw = job.raw;
    const bool has_code = job.has_code;
    const bool use_pdata = job.use_pdata;
    const bool use_jmp_var = job.use_jmp_var;

    uint8_t cflags = 0;
    if (has_code)
        cflags |= cdp::chunk_x64_split;
    if (use_jmp_var)
        cflags |= cdp::chunk_jmp_varint;
    if (use_pdata)
        cflags |= cdp::chunk_pdata_delta;

    std::vector<uint8_t> out;
    out.push_back(cflags);

    std::vector<uint8_t> tr_concat;
    if (has_code) {
        const uint32_t lens[10] = {
            uint32_t(job.streams[0].size()), uint32_t(job.streams[1].size()),
            uint32_t(job.streams[2].size()), uint32_t(job.streams[3].size()),
            uint32_t(job.streams[4].size()), uint32_t(job.encoded[0].size()),
            uint32_t(job.encoded[1].size()), uint32_t(job.encoded[2].size()),
            uint32_t(job.encoded[3].size()), uint32_t(job.encoded[4].size())};
        for (uint32_t v : lens)
            put_varint(out, v);
        size_t enc_tot = 0, raw_tot = 0;
        for (int i = 0; i < 5; ++i) {
            enc_tot += job.encoded[i].size();
            raw_tot += job.streams[i].size();
        }
        out.reserve(out.size() + enc_tot);
        tr_concat.reserve(raw_tot);
        for (int i = 0; i < 5; ++i) {
            out.insert(out.end(), job.encoded[i].begin(), job.encoded[i].end());
            tr_concat.insert(tr_concat.end(), job.streams[i].begin(), job.streams[i].end());
        }
    } else {
        put_varint(out, uint32_t(job.streams[4].size()));
        put_varint(out, uint32_t(job.encoded[4].size()));
        out.insert(out.end(), job.encoded[4].begin(), job.encoded[4].end());
        tr_concat = job.streams[4];
    }

    // Free encoding buffers before allocating verify scratch.
    for (int i = 0; i < 5; ++i) {
        job.streams[i].clear();
        job.streams[i].shrink_to_fit();
        job.encoded[i].clear();
        job.encoded[i].shrink_to_fit();
    }

    // Hard invariant: decoded transformed buffer always fits in chunk.output_bytes!
    if (tr_concat.size() > raw.size()) {
        job.err = "transformed chunk exceeded raw size";
        return;
    }

    // Self-verify round-trip with the exact freestanding decoder before writing!
    auto ws = std::make_unique<cdp::Models>();
    std::vector<uint8_t> scratch(raw.size()), verify_out(raw.size());
    const uint8_t *p = out.data() + 1, *const end = out.data() + out.size();
    size_t sum_u = 0;
    uint32_t u[5] = {}, c[5] = {};
    if (has_code) {
        for (int i = 0; i < 5; ++i)
            if (!cdp::read_varint(p, end, u[i])) {
                job.err = "verify header u";
                return;
            }
        for (int i = 0; i < 5; ++i)
            if (!cdp::read_varint(p, end, c[i])) {
                job.err = "verify header c";
                return;
            }
        for (int i = 0; i < 5; ++i) {
            if (cdp::decode_stream(p, c[i], scratch.data() + sum_u, u[i], ws.get(),
                                   sizeof(cdp::Models)) != cdp::DecodeStatus::ok) {
                job.err = "verify stream decode failed";
                return;
            }
            p += c[i];
            sum_u += u[i];
        }
    } else {
        if (!cdp::read_varint(p, end, u[4]) || !cdp::read_varint(p, end, c[4])) {
            job.err = "verify data header";
            return;
        }
        if (cdp::decode_stream(p, c[4], scratch.data(), u[4], ws.get(), sizeof(cdp::Models)) !=
            cdp::DecodeStatus::ok) {
            job.err = "verify data decode failed";
            return;
        }
        p += c[4];
        sum_u = u[4];
    }
    if (p != end || sum_u != tr_concat.size() ||
        std::memcmp(scratch.data(), tr_concat.data(), sum_u) != 0) {
        job.err = "verify transformed bytes mismatch";
        return;
    }

    // Verify untransform produces exact raw chunk bytes!
    const uint8_t *pb = scratch.data(), *const eb = pb + u[0];
    const uint8_t *pc = eb, *const ec = pc + u[1];
    const uint8_t *pj = ec, *const ej = pj + u[2];
    const uint8_t *pr = ej, *const er = pr + u[3];
    const uint8_t *po = er, *const eo = po + u[4];
    for (const auto &ex : job.extents) {
        uint8_t *dst = verify_out.data() + ex.offset;
        if (ex.kind == 1) {
            if (!cdp::x64_unsplit_extent(pb, eb, pc, ec, pj, ej, pr, er, use_jmp_var, dst, ex.size,
                                         ex.rva)) {
                job.err = "verify x64 unsplit failed";
                return;
            }
        } else if (ex.kind == 2 && use_pdata) {
            if (size_t(eo - po) < 4) {
                job.err = "verify pdata hdr";
                return;
            }
            const uint32_t pdsz = rd32(po);
            po += 4;
            if (size_t(eo - po) < pdsz || !cdp::pdata_untransform(po, pdsz, dst, ex.size)) {
                job.err = "verify pdata decode failed";
                return;
            }
            po += pdsz;
        } else {
            if (size_t(eo - po) < ex.size) {
                job.err = "verify raw copy";
                return;
            }
            std::memcpy(dst, po, ex.size);
            po += ex.size;
        }
    }
    if (pb != eb || pc != ec || pj != ej || pr != er || po != eo || verify_out != raw) {
        job.err = "verify final raw mismatch";
        return;
    }

    write_file(job.out_path, out);
    job.comp_bytes = out.size();
    job.tr_adler = cdp::adler32(tr_concat.data(), tr_concat.size());
    job.raw.clear();
    job.raw.shrink_to_fit();
    job.ok = true;
} catch (const std::string &e) {
    job.err = e;
} catch (const std::exception &e) {
    job.err = e.what();
}

// Fast native FNV-1a helpers matching cdpack/tools/pack.py and tools/make-code-profile.py exactly.
inline uint32_t fnv1a_bytes(const char *data, size_t len, uint32_t value = 2166136261u) {
    for (size_t i = 0; i < len; ++i)
        value = (value ^ uint8_t(data[i])) * 16777619u;
    return value;
}

inline uint32_t code_profile_hash_str(const std::string &obj, const std::string &name) {
    uint32_t v = fnv1a_bytes(obj.data(), obj.size());
    const char sep = '|';
    v = fnv1a_bytes(&sep, 1, v);
    return fnv1a_bytes(name.data(), name.size(), v);
}

inline uint32_t name_key_str(const std::string &name) {
    uint32_t v = 2166136261u;
    v = (v ^ uint8_t('|')) * 16777619u;
    size_t i = 0, n = name.size();
    static constexpr const char kLam[] = "<lambda_";
    while (i < n) {
        if (name[i] == '<' && i + 9 < n && std::memcmp(name.data() + i, kLam, 8) == 0) {
            size_t j = i + 8;
            while (j < n && name[j] >= '0' && name[j] <= '9')
                ++j;
            if (j > i + 8 && j < n && name[j] == '>') {
                for (size_t k = 0; k < 8; ++k)
                    v = (v ^ uint8_t(kLam[k])) * 16777619u;
                v = (v ^ uint8_t('>')) * 16777619u;
                i = j + 1;
                continue;
            }
        }
        v = (v ^ uint8_t(name[i++])) * 16777619u;
    }
    return v;
}

inline bool is_hex8_lower(const char *p) {
    for (int i = 0; i < 8; ++i) {
        const char c = p[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
            return false;
    }
    return true;
}

inline bool is_hex16_lower(const char *p) {
    for (int i = 0; i < 16; ++i) {
        const char c = p[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
            return false;
    }
    return true;
}

inline bool is_ws(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

// Exact C++ equivalent of MAP_FUNCTION = r"^\s*0001:([0-9a-f]{8})\s+(\S+)\s+[0-9a-f]{16}\s+f\s.*?(\S+)\s*$"
bool parse_map_func_line(const char *line, size_t len, uint32_t &out_off, std::string &out_obj,
                         std::string &out_name) {
    size_t i = 0;
    while (i < len && is_ws(line[i]))
        ++i;
    if (len - i < 13 || std::memcmp(line + i, "0001:", 5) != 0)
        return false;
    i += 5;
    if (!is_hex8_lower(line + i))
        return false;
    uint32_t off = 0;
    for (int k = 0; k < 8; ++k) {
        const char c = line[i + k];
        off = (off << 4) | uint32_t(c <= '9' ? c - '0' : c - 'a' + 10);
    }
    i += 8;
    if (i >= len || !is_ws(line[i]))
        return false;
    while (i < len && is_ws(line[i]))
        ++i;
    const size_t name_start = i;
    while (i < len && !is_ws(line[i]))
        ++i;
    const size_t name_end = i;
    if (name_end == name_start || i >= len)
        return false;
    while (i < len && is_ws(line[i]))
        ++i;
    if (len - i < 18 || !is_hex16_lower(line + i))
        return false;
    i += 16;
    if (!is_ws(line[i]))
        return false;
    while (i < len && is_ws(line[i]))
        ++i;
    if (len - i < 2 || line[i] != 'f' || !is_ws(line[i + 1]))
        return false;
    size_t end = len;
    while (end > i + 1 && is_ws(line[end - 1]))
        --end;
    size_t obj_start = end;
    while (obj_start > i + 1 && !is_ws(line[obj_start - 1]))
        --obj_start;
    if (obj_start == end)
        return false;
    size_t colon = end;
    for (size_t k = end; k > obj_start; --k) {
        if (line[k - 1] == ':') {
            colon = k - 1;
            break;
        }
    }
    const size_t real_obj_start = (colon < end) ? (colon + 1) : obj_start;
    out_off = off;
    out_name.assign(line + name_start, name_end - name_start);
    out_obj.assign(line + real_obj_start, end - real_obj_start);
    return true;
}

bool prefer_external_less(const std::string &a, const std::string &b) {
    auto rank = [](const std::string &n) {
        return (n.find("?A0x") != std::string::npos || n.find("<lambda_") != std::string::npos ||
                n.find("@?") != std::string::npos)
                   ? 1
                   : 0;
    };
    const int ra = rank(a), rb = rank(b);
    return ra != rb ? ra < rb : a < b;
}

int cmd_write_order(const char *map_path, const char *profile_path, const char *out_path) {
    const auto prof_bytes = read_file(profile_path);
    std::string prof_text(reinterpret_cast<const char *>(prof_bytes.data()), prof_bytes.size());
    std::unordered_set<uint32_t> wanted, by_name;
    size_t pos = 0;
    while (pos < prof_text.size()) {
        size_t nl = prof_text.find('\n', pos);
        if (nl == std::string::npos)
            nl = prof_text.size();
        size_t end = nl;
        if (end > pos && prof_text[end - 1] == '\r')
            --end;
        if (end > pos) {
            if (prof_text[pos] == '=') {
                uint32_t v = uint32_t(std::strtoul(prof_text.c_str() + pos + 1, nullptr, 16));
                by_name.insert(v);
            } else {
                size_t p = pos;
                while (p < end && is_ws(prof_text[p]))
                    ++p;
                if (p < end)
                    wanted.insert(uint32_t(std::strtoul(prof_text.c_str() + p, nullptr, 16)));
            }
        }
        pos = nl + 1;
    }

    const auto map_bytes = read_file(map_path);
    const char *mdata = reinterpret_cast<const char *>(map_bytes.data());
    const size_t mlen = map_bytes.size();
    std::map<uint32_t, std::vector<std::pair<std::string, std::string>>> by_addr;
    size_t lp = 0;
    std::string obj, name;
    while (lp < mlen) {
        const char *nl = static_cast<const char *>(std::memchr(mdata + lp, '\n', mlen - lp));
        const size_t end = nl ? size_t(nl - mdata) : mlen;
        uint32_t off = 0;
        if (parse_map_func_line(mdata + lp, end - lp, off, obj, name))
            by_addr[off].emplace_back(std::move(obj), std::move(name));
        lp = nl ? (end + 1) : mlen;
    }

    std::vector<std::string> hot_names, rest_names;
    hot_names.reserve(by_addr.size());
    rest_names.reserve(by_addr.size());
    for (const auto &kv : by_addr) {
        const auto &aliases = kv.second;
        bool has_hot = false;
        std::string best;
        for (const auto &al : aliases) {
            if (wanted.count(code_profile_hash_str(al.first, al.second))) {
                if (!has_hot || prefer_external_less(al.second, best))
                    best = al.second;
                has_hot = true;
            }
        }
        if (!has_hot) {
            for (const auto &al : aliases) {
                if (by_name.count(name_key_str(al.second))) {
                    if (!has_hot || prefer_external_less(al.second, best))
                        best = al.second;
                    has_hot = true;
                }
            }
        }
        if (has_hot) {
            hot_names.push_back(std::move(best));
        } else {
            best = aliases[0].second;
            for (size_t i = 1; i < aliases.size(); ++i)
                if (prefer_external_less(aliases[i].second, best))
                    best = aliases[i].second;
            rest_names.push_back(std::move(best));
        }
    }
    std::sort(hot_names.begin(), hot_names.end());
    std::sort(rest_names.begin(), rest_names.end());
    std::unordered_set<std::string> seen;
    seen.reserve(hot_names.size() + rest_names.size());
    std::string out;
    out.reserve((hot_names.size() + rest_names.size()) * 48);
    for (const auto &n : hot_names)
        if (seen.insert(n).second) {
            out += n;
            out.push_back('\n');
        }
    for (const auto &n : rest_names)
        if (seen.insert(n).second) {
            out += n;
            out.push_back('\n');
        }
    std::ifstream existing(out_path, std::ios::binary | std::ios::ate);
    if (existing && size_t(existing.tellg()) == out.size()) {
        std::string cur(out.size(), '\0');
        existing.seekg(0, std::ios::beg);
        if (existing.read(cur.data(), std::streamsize(cur.size())) && cur == out) {
            std::printf("unchanged\n");
            return 0;
        }
    }
    std::ofstream of(out_path, std::ios::binary);
    if (!of) {
        std::fprintf(stderr, "cannot write %s\n", out_path);
        return 1;
    }
    of.write(out.data(), std::streamsize(out.size()));
    std::printf("changed\n");
    return of ? 0 : 1;
}

int cmd_profile_ranges(const char *map_path, const char *profile_path, uint32_t code_rva,
                       uint32_t code_virtual) {
    const auto prof_bytes = read_file(profile_path);
    std::string prof_text(reinterpret_cast<const char *>(prof_bytes.data()), prof_bytes.size());
    std::unordered_map<uint32_t, std::vector<std::pair<uint32_t, uint32_t>>> listed;
    std::unordered_set<uint32_t> by_name;
    size_t pos = 0;
    while (pos < prof_text.size()) {
        size_t nl = prof_text.find('\n', pos);
        if (nl == std::string::npos)
            nl = prof_text.size();
        size_t end = nl;
        if (end > pos && prof_text[end - 1] == '\r')
            --end;
        if (end > pos) {
            if (prof_text[pos] == '=') {
                by_name.insert(uint32_t(std::strtoul(prof_text.c_str() + pos + 1, nullptr, 16)));
            } else {
                size_t p = pos;
                while (p < end && is_ws(prof_text[p]))
                    ++p;
                if (p < end) {
                    char *sp = nullptr;
                    uint32_t h = uint32_t(std::strtoul(prof_text.c_str() + p, &sp, 16));
                    std::vector<std::pair<uint32_t, uint32_t>> spans;
                    if (sp && size_t(sp - prof_text.c_str()) < end) {
                        while (size_t(sp - prof_text.c_str()) < end && *sp == ' ')
                            ++sp;
                        const char *s = sp;
                        const char *se = prof_text.c_str() + end;
                        while (s < se) {
                            char *col = nullptr;
                            uint32_t lo = uint32_t(std::strtoul(s, &col, 16));
                            if (!col || col >= se || *col != ':')
                                break;
                            char *nxt = nullptr;
                            uint32_t hi = uint32_t(std::strtoul(col + 1, &nxt, 16));
                            spans.emplace_back(lo, hi);
                            if (!nxt || nxt >= se || *nxt != ',')
                                break;
                            s = nxt + 1;
                        }
                    }
                    listed[h] = std::move(spans);
                }
            }
        }
        pos = nl + 1;
    }

    const auto map_bytes = read_file(map_path);
    const char *mdata = reinterpret_cast<const char *>(map_bytes.data());
    const size_t mlen = map_bytes.size();
    std::map<uint32_t, std::vector<std::pair<std::string, std::string>>> by_addr;
    size_t lp = 0;
    std::string obj, name;
    while (lp < mlen) {
        const char *nl = static_cast<const char *>(std::memchr(mdata + lp, '\n', mlen - lp));
        const size_t end = nl ? size_t(nl - mdata) : mlen;
        uint32_t off = 0;
        if (parse_map_func_line(mdata + lp, end - lp, off, obj, name))
            by_addr[off].emplace_back(std::move(obj), std::move(name));
        lp = nl ? (end + 1) : mlen;
    }

    std::vector<std::pair<uint32_t, uint32_t>> ranges;
    std::unordered_set<uint32_t> found_exact, found_named;
    for (auto it = by_addr.begin(); it != by_addr.end(); ++it) {
        const uint32_t offset = it->first;
        auto nit = std::next(it);
        const uint32_t next_off = (nit != by_addr.end()) ? nit->first : code_virtual;
        const uint32_t end_off = (next_off > offset + 1) ? next_off : (offset + 1);
        const uint32_t fn_len = end_off - offset;
        bool matched = false;
        bool has_exact = false;
        uint32_t first_exact = 0;
        for (const auto &al : it->second) {
            const uint32_t h = code_profile_hash_str(al.first, al.second);
            if (listed.count(h)) {
                found_exact.insert(h);
                if (!has_exact) {
                    first_exact = h;
                    has_exact = true;
                }
                matched = true;
            }
            const uint32_t nk = name_key_str(al.second);
            if (by_name.count(nk)) {
                found_named.insert(nk);
                matched = true;
            }
        }
        if (!matched)
            continue;
        if (has_exact && !listed[first_exact].empty()) {
            for (const auto &sp : listed[first_exact]) {
                const uint32_t hi = sp.second < fn_len ? sp.second : fn_len;
                if (sp.first >= hi || uint64_t(code_rva) + offset + hi > UINT32_MAX)
                    continue;
                ranges.emplace_back(code_rva + offset + sp.first, code_rva + offset + hi);
            }
        } else {
            ranges.emplace_back(code_rva + offset, code_rva + offset + fn_len);
        }
    }
    const size_t found = found_exact.size() + found_named.size();
    const size_t total = listed.size() + by_name.size();
    std::printf("FOUND %zu %zu\n", found, total);
    for (const auto &r : ranges)
        std::printf("%u %u\n", r.first, r.second);
    return 0;
}
} // namespace

int main(int argc, char **argv) try {
    if (argc == 5 && std::string(argv[1]) == "--write-order")
        return cmd_write_order(argv[2], argv[3], argv[4]);
    if (argc == 6 && std::string(argv[1]) == "--profile-ranges")
        return cmd_profile_ranges(argv[2], argv[3], uint32_t(std::stoul(argv[4])),
                                  uint32_t(std::stoul(argv[5])));
    if (argc >= 4 && std::string(argv[1]) == "--encode") {
        const auto data = read_file(argv[2]);
        const int kind = argc >= 5 ? std::stoi(argv[4]) : 2;
        const auto comp = encode_cdx_stream(data.data(), data.size(), kind, 131072);
        auto ws = std::make_unique<cdp::Models>();
        std::vector<uint8_t> dec(data.size());
        if (cdp::decode_stream(comp.data(), comp.size(), dec.data(), dec.size(), ws.get(),
                               sizeof(cdp::Models)) != cdp::DecodeStatus::ok ||
            dec != data) {
            std::fprintf(stderr, "encode self-verify failed\n");
            return 1;
        }
        write_file(argv[3], comp);
        return 0;
    }
    if (argc == 3 && std::string(argv[1]) == "--pack-chunks") {
        std::ifstream mf(argv[2]);
        if (!mf) {
            std::fprintf(stderr, "cannot open manifest %s\n", argv[2]);
            return 2;
        }
        std::vector<ChunkJob> jobs;
        std::string line;
        while (std::getline(mf, line)) {
            if (line.empty())
                continue;
            std::istringstream iss(line);
            std::string tag;
            iss >> tag;
            if (tag == "chunk") {
                ChunkJob job;
                iss >> job.index >> job.raw_path >> job.out_path;
                jobs.push_back(std::move(job));
            } else if (tag == "ext" && !jobs.empty()) {
                ExtentDesc ex{};
                iss >> ex.offset >> ex.rva >> ex.size >> ex.kind;
                jobs.back().extents.push_back(ex);
            }
        }
        const unsigned hw = std::max(1u, std::thread::hardware_concurrency());
        // Phase 1: prepare (read + x64/.pdata transform) all chunks in parallel.
        {
            const unsigned nt = std::min<unsigned>(hw, unsigned(jobs.size()));
            std::atomic<size_t> next{0};
            std::vector<std::thread> workers;
            for (unsigned t = 0; t < nt; ++t) {
                workers.emplace_back([&] {
                    for (;;) {
                        const size_t k = next.fetch_add(1);
                        if (k >= jobs.size())
                            return;
                        prep_chunk_job(jobs[k]);
                    }
                });
            }
            for (auto &th : workers)
                th.join();
        }
        // Phase 2: encode every non-empty sub-stream across all chunks in one flat size-sorted pool.
        // Keeps all cores busy even when an image has only 4 large chunks (e.g. cordinal-test.exe).
        std::vector<StreamTask> tasks;
        tasks.reserve(jobs.size() * 5);
        for (size_t ji = 0; ji < jobs.size(); ++ji) {
            const auto &job = jobs[ji];
            if (!job.ok)
                continue;
            if (job.has_code) {
                const int kinds[5] = {0, 1, job.use_jmp_var ? 2 : 1, 1, 2};
                const size_t bsizes[5] = {262144, 262144, 262144, 262144, 131072};
                for (int s = 0; s < 5; ++s) {
                    if (!job.streams[s].empty())
                        tasks.push_back({ji, s, kinds[s], bsizes[s], job.streams[s].size()});
                }
            } else if (!job.streams[4].empty()) {
                tasks.push_back({ji, 4, 2, 131072, job.streams[4].size()});
            }
        }
        std::sort(tasks.begin(), tasks.end(),
                  [](const StreamTask &a, const StreamTask &b) { return a.bytes > b.bytes; });
        if (!tasks.empty()) {
            const unsigned nt = std::min<unsigned>(hw, unsigned(tasks.size()));
            std::atomic<size_t> next{0};
            std::vector<std::thread> workers;
            for (unsigned t = 0; t < nt; ++t) {
                workers.emplace_back([&] {
                    for (;;) {
                        const size_t k = next.fetch_add(1);
                        if (k >= tasks.size())
                            return;
                        const auto &tk = tasks[k];
                        auto &job = jobs[tk.job_idx];
                        try {
                            job.encoded[tk.sidx] = encode_cdx_stream(
                                job.streams[tk.sidx].data(), job.streams[tk.sidx].size(),
                                tk.stream_kind, tk.block_size);
                        } catch (const std::string &e) {
                            job.err = e;
                        } catch (const std::exception &e) {
                            job.err = e.what();
                        }
                    }
                });
            }
            for (auto &th : workers)
                th.join();
        }
        // Phase 3: assemble, self-verify with freestanding decoder, and write chunks in parallel.
        {
            const unsigned nt = std::min<unsigned>(hw, unsigned(jobs.size()));
            std::atomic<size_t> next{0};
            std::vector<std::thread> workers;
            for (unsigned t = 0; t < nt; ++t) {
                workers.emplace_back([&] {
                    for (;;) {
                        const size_t k = next.fetch_add(1);
                        if (k >= jobs.size())
                            return;
                        finalize_chunk_job(jobs[k]);
                    }
                });
            }
            for (auto &th : workers)
                th.join();
        }
        for (const auto &job : jobs) {
            if (!job.ok) {
                std::fprintf(stderr, "chunk %d failed: %s\n", job.index, job.err.c_str());
                return 1;
            }
            std::printf("chunk %d %zu %u\n", job.index, job.comp_bytes, job.tr_adler);
        }
        return 0;
    }
    std::fprintf(stderr, "encode --encode <in> <out> [kind] | --pack-chunks <manifest> | "
                         "--write-order <map> <profile> <out> | "
                         "--profile-ranges <map> <profile> <rva> <virtual>\n");
    return 2;
} catch (const std::string &e) {
    std::fprintf(stderr, "%s\n", e.c_str());
    return 1;
} catch (const std::exception &e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 1;
}
