// Portable real-time lyrics parser and playback evaluator (lyrics.h).
#include "lyrics.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace lyrics {

namespace {

constexpr double kLeadSec = 0.08;
constexpr double kSimultaneousSec = 0.05;
constexpr double kIntroBreakMinSec = 2.0;
constexpr double kGapBreakMinSec = 4.0;
constexpr double kMaxLineSpanSec = 8.0;
constexpr double kLastLineSpanSec = 5.0;

static double Clamp01(double v) { return v < 0.0 ? 0.0 : (v > 1.0 ? 1.0 : v); }

static bool IsOffsetTag(const char* s, size_t n) {
    if (n < 7) return false;
    static const char kPref[] = "offset:";
    for (size_t i = 0; i < 7; ++i) {
        char c = s[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        if (c != kPref[i]) return false;
    }
    return true;
}

static const char* FindCh(const char* s, size_t n, char ch) {
    return static_cast<const char*>(std::memchr(s, (unsigned char)ch, n));
}

static size_t BomLen(const char* s, size_t n) {
    return (n >= 3 && (unsigned char)s[0] == 0xEF && (unsigned char)s[1] == 0xBB && (unsigned char)s[2] == 0xBF) ? 3 : 0;
}

static long ParseInt(const char* s, size_t n) {
    size_t i = 0;
    while (i < n && (s[i] == ' ' || s[i] == '\t')) ++i;
    bool neg = false;
    if (i < n && (s[i] == '+' || s[i] == '-')) neg = (s[i++] == '-');
    long long val = 0;
    while (i < n && s[i] >= '0' && s[i] <= '9') {
        if (val < 1000000000LL) val = val * 10 + (s[i] - '0');
        ++i;
    }
    return (long)(neg ? -val : val);
}

static uint32_t ParseEnhancedWords(const char* raw, size_t rawLen, double lineStart, std::string& pool,
                                   std::vector<Word>& arena) {
    while (rawLen > 0 && (raw[rawLen - 1] == ' ' || raw[rawLen - 1] == '\t')) --rawLen;
    const size_t poolBase = pool.size();
    if (!FindCh(raw, rawLen, '<')) {
        pool.append(raw, rawLen);
        return 0;
    }
    const size_t base = arena.size();
    bool foundStamp = false, hasPending = false;
    double curTime = lineStart;
    size_t pos = 0;

    while (pos < rawLen) {
        const char* op = FindCh(raw + pos, rawLen - pos, '<');
        size_t open = op ? (size_t)(op - raw) : rawLen;
        const char* cl = op ? FindCh(op + 1, rawLen - open - 1, '>') : nullptr;
        size_t close = cl ? (size_t)(cl - raw) : rawLen;
        double stamp = cl ? ParseStamp({raw + open + 1, close - open - 1}) : -1.0;
        size_t segEnd = stamp >= 0.0 ? open : (op ? open + 1 : rawLen);
        if (segEnd > pos) {
            size_t tLen = segEnd - pos;
            if (!hasPending && arena.size() > base) {
                pool.append(raw + pos, tLen);
                arena.back().length += (uint32_t)tLen;
            } else {
                Word w{curTime, curTime, (uint32_t)(pool.size() - poolBase), (uint32_t)tLen};
                pool.append(raw + pos, tLen);
                arena.push_back(w);
                hasPending = false;
            }
        }
        if (stamp >= 0.0) {
            curTime = stamp;
            hasPending = foundStamp = true;
            pos = close + 1;
        } else {
            pos = segEnd;
        }
    }
    if (!foundStamp) {
        arena.resize(base);
        pool.resize(poolBase);
        pool.append(raw, rawLen);
        return 0;
    }

    const double trailingEnd = hasPending ? curTime : -1.0;
    size_t lead = 0;
    while (poolBase + lead < pool.size() && (pool[poolBase + lead] == ' ' || pool[poolBase + lead] == '\t')) ++lead;
    if (lead > 0) {
        pool.erase(poolBase, lead);
        size_t dst = base;
        for (size_t i = base; i < arena.size(); ++i) {
            Word w = arena[i];
            if (w.offset + w.length <= lead) continue;
            if (w.offset < lead) { w.length -= (uint32_t)(lead - w.offset); w.offset = 0; }
            else w.offset -= (uint32_t)lead;
            if (w.length > 0) arena[dst++] = w;
        }
        arena.resize(dst);
    }
    while (pool.size() > poolBase && (pool.back() == ' ' || pool.back() == '\t')) pool.pop_back();
    const uint32_t cleanLen = (uint32_t)(pool.size() - poolBase);
    while (arena.size() > base && arena.back().offset >= cleanLen) arena.pop_back();
    if (arena.size() > base && arena.back().offset + arena.back().length > cleanLen)
        arena.back().length = cleanLen - arena.back().offset;

    const size_t count = arena.size() - base;
    for (size_t i = 0; i < count; ++i) {
        Word& w = arena[base + i];
        if (i + 1 < count) w.end = arena[base + i + 1].start > w.start ? arena[base + i + 1].start : w.start;
        else if (trailingEnd >= w.start) w.end = trailingEnd;
    }
    return (uint32_t)count;
}

}  // namespace

double ParseStamp(std::string_view tag) {
    const char* s = tag.data();
    const size_t n = tag.size();
    if (n < 4 || n > 16 || s[0] < '0' || s[0] > '9') return -1.0;
    size_t i = 0;
    int mm = 0;
    while (i < n && s[i] >= '0' && s[i] <= '9') {
        mm = mm * 10 + (s[i++] - '0');
        if (mm > 9999) return -1.0;
    }
    if (i >= n || s[i++] != ':' || i >= n || s[i] < '0' || s[i] > '9') return -1.0;
    int sec = 0, secDigits = 0;
    while (i < n && s[i] >= '0' && s[i] <= '9') {
        sec = sec * 10 + (s[i++] - '0');
        if (++secDigits > 2) return -1.0;
    }
    if (sec >= 60) return -1.0;
    double frac = 0.0;
    if (i < n) {
        char sep = s[i++];
        if ((sep != '.' && sep != ':') || i >= n || s[i] < '0' || s[i] > '9') return -1.0;
        double scale = 0.1;
        int digits = 0, val = 0;
        while (i < n && s[i] >= '0' && s[i] <= '9') {
            int d = s[i++] - '0';
            val = val * 10 + d;
            frac += d * scale;
            scale *= 0.1;
            if (++digits > 6) return -1.0;
        }
        if (i != n) return -1.0;
        if (sep == ':') frac = val / 100.0;
    }
    return mm * 60.0 + sec + frac;
}

Document Parse(std::string_view utf8) {
    Document doc;
    const char* data = utf8.data();
    size_t totalLen = utf8.size();
    const size_t bom = BomLen(data, totalLen);
    data += bom;
    totalLen -= bom;

    doc.textPool.reserve(totalLen);
    std::vector<Line> timed, plain;
    double offset = 0.0, stampsBuf[16];
    for (size_t start = 0; start <= totalLen;) {
        const char* nl = FindCh(data + start, totalLen - start, '\n');
        size_t end = nl ? (size_t)(nl - data) : totalLen;
        const char* lp = data + start;
        size_t lLen = end - start;
        if (lLen > 0 && lp[lLen - 1] == '\r') --lLen;

        int stampCount = 0;
        size_t pos = 0;
        while (pos < lLen && lp[pos] == '[') {
            const char* cl = FindCh(lp + pos, lLen - pos, ']');
            if (!cl) break;
            size_t close = (size_t)(cl - lp);
            const char* tp = lp + pos + 1;
            size_t tLen = close - pos - 1;
            double t = ParseStamp({tp, tLen});
            if (t >= 0.0) {
                if (stampCount < 16) stampsBuf[stampCount++] = t;
            } else if (IsOffsetTag(tp, tLen)) {
                offset = ParseInt(tp + 7, tLen - 7) / 1000.0;
            } else if (!FindCh(tp, tLen, ':')) {
                break;
            }
            pos = close + 1;
        }
        const char* rp = lp + pos;
        size_t rLen = lLen - pos;
        while (rLen > 0 && (*rp == ' ' || *rp == '\t')) { ++rp; --rLen; }
        if (stampCount > 0) {
            const double primary = stampsBuf[0];
            const uint32_t textOff = (uint32_t)doc.textPool.size();
            const uint32_t baseW = (uint32_t)doc.words.size();
            const uint32_t countW = ParseEnhancedWords(rp, rLen, primary, doc.textPool, doc.words);
            const uint32_t textLen = (uint32_t)doc.textPool.size() - textOff;
            for (int s = 0; s < stampCount; ++s) {
                Line out{stampsBuf[s], -1.0, textOff, textLen, 0, 0, textLen == 0};
                if (countW > 0) {
                    if (s == 0) {
                        out.wordStart = baseW;
                        out.wordCount = countW;
                    } else {
                        const double shift = stampsBuf[s] - primary;
                        out.wordStart = (uint32_t)doc.words.size();
                        out.wordCount = countW;
                        for (uint32_t k = 0; k < countW; ++k) {
                            Word w = doc.words[baseW + k];
                            w.start += shift;
                            w.end += shift;
                            doc.words.push_back(w);
                        }
                    }
                }
                timed.push_back(out);
            }
        } else if (pos == 0) {
            uint32_t textOff = (uint32_t)doc.textPool.size();
            doc.textPool.append(lp, lLen);
            Line pl{-1.0, -1.0, textOff, (uint32_t)lLen, 0, 0, false};
            plain.push_back(pl);
        }
        if (end == totalLen) break;
        start = end + 1;
    }

    doc.synced = timed.size() >= 3;
    doc.lrcOffset = offset;
    if (!doc.synced) {
        doc.words.clear();
        while (!plain.empty() && plain.back().textLen == 0) plain.pop_back();
        doc.lines = std::move(plain);
        return doc;
    }

    for (Line& l : timed) l.time = l.time > offset ? l.time - offset : 0.0;
    for (Word& w : doc.words) {
        w.start = w.start > offset ? w.start - offset : 0.0;
        double e = w.end > offset ? w.end - offset : 0.0;
        w.end = e > w.start ? e : w.start;
    }

    for (size_t i = 1; i < timed.size(); ++i) {
        if (timed[i].time >= timed[i - 1].time) continue;
        Line key = timed[i];
        size_t j = i;
        while (j > 0 && timed[j - 1].time > key.time) { timed[j] = timed[j - 1]; --j; }
        timed[j] = key;
    }

    size_t nextIdx = 0;
    for (size_t i = 0; i < timed.size(); ++i) {
        if (nextIdx <= i) nextIdx = i + 1;
        while (nextIdx < timed.size() && timed[nextIdx].time <= timed[i].time + kSimultaneousSec) ++nextIdx;
        if (nextIdx < timed.size()) {
            timed[i].endTime = timed[nextIdx].time;
        } else {
            double endT = timed[i].time + kLastLineSpanSec;
            if (timed[i].wordCount > 0) {
                double we = doc.words[timed[i].wordStart + timed[i].wordCount - 1].end + 0.5;
                if (we > endT) endT = we;
            }
            timed[i].endTime = endT;
        }
        if (timed[i].wordCount > 0) {
            doc.wordSynced = true;
            Word& last = doc.words[timed[i].wordStart + timed[i].wordCount - 1];
            if (last.end <= last.start) {
                double cap = timed[i].endTime < last.start + 1.5 ? timed[i].endTime : last.start + 1.5;
                last.end = cap > last.start + 0.25 ? cap : last.start + 0.25;
            }
        }
    }

    doc.lines = std::move(timed);
    return doc;
}

bool LooksSynced(std::string_view utf8) {
    const char* data = utf8.data();
    size_t total = utf8.size();
    const size_t bom = BomLen(data, total);
    data += bom;
    total -= bom;
    int count = 0;
    for (size_t start = 0; start < total;) {
        const char* nl = FindCh(data + start, total - start, '\n');
        size_t end = nl ? (size_t)(nl - data) : total;
        const char* lp = data + start;
        size_t lLen = end - start;
        for (size_t pos = 0; pos < lLen && lp[pos] == '[';) {
            const char* cl = FindCh(lp + pos, lLen - pos, ']');
            if (!cl) break;
            size_t close = (size_t)(cl - lp);
            if (ParseStamp({lp + pos + 1, close - pos - 1}) >= 0.0 && ++count >= 3) return true;
            pos = close + 1;
        }
        if (end == total) break;
        start = end + 1;
    }
    return false;
}

LiveState Evaluate(const Document& doc, double positionSec, double userOffsetSec, double trackDurationSec) {
    LiveState st;
    if (!doc.synced || doc.lines.empty()) return st;

    const double pos = positionSec + userOffsetSec + kLeadSec;
    const int n = (int)doc.lines.size();

    int firstVocal = -1;
    for (int i = 0; i < n; ++i)
        if (!doc.lines[i].instrumental) { firstVocal = i; break; }
    if (firstVocal < 0) return st;

    if (pos < doc.lines[firstVocal].time) {
        st.focusLine = firstVocal;
        double startT = firstVocal > 0 ? doc.lines[0].time : 0.0;
        double span = doc.lines[firstVocal].time - startT;
        if (span >= kIntroBreakMinSec && pos >= 0.0) {
            st.inBreak = true;
            st.breakAnchor = firstVocal;
            st.breakProgress = Clamp01((pos - startT) / span);
        }
        return st;
    }

    // Binary search for the last line with time <= pos (doc.lines is sorted by time).
    int lo = 0, hi = n;
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        if (doc.lines[mid].time <= pos) lo = mid + 1;
        else hi = mid;
    }
    int cur = lo - 1;
    if (cur < 0) return st;

    if (doc.lines[cur].instrumental) {
        int nextVocal = -1;
        for (int i = cur + 1; i < n; ++i)
            if (!doc.lines[i].instrumental) { nextVocal = i; break; }
        st.focusLine = nextVocal >= 0 ? nextVocal : cur;
        if (nextVocal >= 0) {
            double span = doc.lines[nextVocal].time - doc.lines[cur].time;
            if (span >= kIntroBreakMinSec) {
                st.inBreak = true;
                st.breakAnchor = nextVocal;
                st.breakProgress = Clamp01((pos - doc.lines[cur].time) / span);
            }
        }
        return st;
    }

    int first = cur, last = cur;
    while (first > 0 && !doc.lines[first - 1].instrumental &&
           std::abs(doc.lines[cur].time - doc.lines[first - 1].time) <= kSimultaneousSec)
        --first;
    while (last + 1 < n && !doc.lines[last + 1].instrumental &&
           std::abs(doc.lines[last + 1].time - doc.lines[cur].time) <= kSimultaneousSec)
        ++last;

    const Line& primary = doc.lines[first];
    double nextTime = primary.endTime;
    int nextVocal = -1;
    for (int i = last + 1; i < n; ++i)
        if (!doc.lines[i].instrumental) { nextVocal = i; break; }
    if (nextVocal < 0 && trackDurationSec > primary.time + 0.5 && trackDurationSec < primary.time + kLastLineSpanSec)
        nextTime = trackDurationSec;

    double gap = nextTime - primary.time;
    double vocalSpan = gap;
    if (primary.wordCount > 0) {
        double wordEnd = doc.words[primary.wordStart + primary.wordCount - 1].end;
        if (wordEnd > primary.time && wordEnd - primary.time + 0.35 < gap) vocalSpan = wordEnd - primary.time + 0.35;
    } else if (nextVocal >= 0 && gap >= kMaxLineSpanSec + kGapBreakMinSec) {
        vocalSpan = kMaxLineSpanSec;
    }

    if (nextVocal >= 0 && (nextTime - (primary.time + vocalSpan)) >= kGapBreakMinSec && pos >= primary.time + vocalSpan) {
        double bs = primary.time + vocalSpan, bspan = nextTime - bs;
        st.inBreak = true;
        st.breakAnchor = nextVocal;
        st.focusLine = nextVocal;
        st.breakProgress = Clamp01((pos - bs) / (bspan > 0.001 ? bspan : 0.001));
        return st;
    }

    st.activeFirst = first;
    st.activeLast = last;
    st.focusLine = first;
    st.lineProgress = Clamp01((pos - primary.time) / (vocalSpan > 0.15 ? vocalSpan : 0.15));
    return st;
}

WordSweep EvaluateWords(const Document& doc, size_t lineIdx, double effectivePosSec) {
    WordSweep sw;
    if (lineIdx >= doc.lines.size()) return sw;
    const Line& line = doc.lines[lineIdx];
    for (uint32_t k = 0; k < line.wordCount; ++k) {
        const Word& w = doc.words[line.wordStart + k];
        if (effectivePosSec >= w.end) {
            sw.completedBytes = (size_t)w.offset + w.length;
        } else if (effectivePosSec >= w.start) {
            sw.completedBytes = w.offset;
            sw.activeOffset = w.offset;
            sw.activeLength = w.length;
            double span = w.end - w.start;
            sw.activeFraction = Clamp01((effectivePosSec - w.start) / (span > 0.05 ? span : 0.05));
            return sw;
        } else {
            break;
        }
    }
    return sw;
}

std::string FormatTimestamp(double seconds) {
    int total = seconds > 0.0 ? (int)(seconds + 0.5) : 0;
    char buf[24];
    std::snprintf(buf, sizeof(buf), "%d:%02d", total / 60, total % 60);
    return buf;
}

std::string FormatOffset(double seconds) {
    if (std::abs(seconds) < 0.005) return "0.0s";
    char buf[24];
    std::snprintf(buf, sizeof(buf), "%+.2fs", seconds);
    std::string out(buf);
    if (out.size() > 3 && out[out.size() - 2] == '0' && out[out.size() - 3] != '.') out.erase(out.size() - 2, 1);
    return out;
}

std::string PlainText(const Document& doc) {
    std::string out;
    out.reserve(doc.textPool.size() + doc.lines.size());
    for (size_t i = 0; i < doc.lines.size(); ++i) {
        if (doc.lines[i].instrumental) {
            if (!out.empty() && out.back() != '\n') out += '\n';
            continue;
        }
        if (!out.empty()) out += '\n';
        out.append(doc.textPool, doc.lines[i].textOff, doc.lines[i].textLen);
    }
    return out;
}

std::string ApplyOffsetToLrc(std::string_view rawLrc, double deltaSec) {
    if (std::abs(deltaSec) < 0.005) return std::string(rawLrc);
    const char* data = rawLrc.data();
    const size_t total = rawLrc.size();
    const size_t bom = BomLen(data, total);
    double existingMs = 0.0;
    size_t tagStart = total, tagEnd = total;
    for (size_t pos = bom; pos < total;) {
        const char* nl = FindCh(data + pos, total - pos, '\n');
        size_t lineEnd = nl ? (size_t)(nl - data) : total;
        size_t len = lineEnd - pos;
        if (len > 0 && data[pos + len - 1] == '\r') --len;
        if (len > 9 && data[pos] == '[') {
            const char* cl = FindCh(data + pos, len, ']');
            if (cl && IsOffsetTag(data + pos + 1, (size_t)(cl - (data + pos)) - 1)) {
                size_t close = (size_t)(cl - (data + pos));
                existingMs = (double)ParseInt(data + pos + 8, close - 8);
                tagStart = pos;
                tagEnd = pos + close + 1;
                break;
            }
        }
        if (lineEnd == total) break;
        pos = lineEnd + 1;
    }
    char tag[36];
    std::snprintf(tag, sizeof(tag), "[offset:%+ld]", (long)std::llround(existingMs + deltaSec * 1000.0));
    std::string out;
    out.reserve(total + 40);
    if (tagStart < total) {
        out.append(data, tagStart);
        out.append(tag);
        out.append(data + tagEnd, total - tagEnd);
    } else {
        out.append(data, bom);
        out.append(tag);
        out += '\n';
        out.append(data + bom, total - bom);
    }
    return out;
}

}  // namespace lyrics
