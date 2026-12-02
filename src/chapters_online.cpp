// Chapters from YouTube for long tracks without any (chapters_online.h).
#include "chapters_online.h"

#include "chapters_user.h"
#include "library.h"
#include "metadata_fetch.h"
#include "ytaudio.h"

#include <algorithm>
#include <cmath>

namespace onlinechapters {
namespace {

bool IdChar(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
}

// The code point at `s[i]`, advancing `i`; a stray byte reads as itself so nothing loops.
uint32_t NextCodePoint(std::string_view s, size_t& i) {
    const uint8_t b0 = (uint8_t)s[i++];
    auto cont = [&](size_t at) { return at < s.size() && ((uint8_t)s[at] & 0xC0) == 0x80; };
    if (b0 >= 0xF0 && cont(i) && cont(i + 1) && cont(i + 2)) {
        uint32_t cp = (b0 & 0x07u) << 18 | ((uint8_t)s[i] & 0x3Fu) << 12 | ((uint8_t)s[i + 1] & 0x3Fu) << 6 |
                      ((uint8_t)s[i + 2] & 0x3Fu);
        i += 3;
        return cp;
    }
    if (b0 >= 0xE0 && cont(i) && cont(i + 1)) {
        uint32_t cp = (b0 & 0x0Fu) << 12 | ((uint8_t)s[i] & 0x3Fu) << 6 | ((uint8_t)s[i + 1] & 0x3Fu);
        i += 2;
        return cp;
    }
    if (b0 >= 0xC0 && cont(i)) return (b0 & 0x1Fu) << 6 | ((uint8_t)s[i++] & 0x3Fu);
    return b0;
}

// Characters a title and its file name may disagree on: yt-dlp's stand-ins for what a file name
// can't hold, the spaces it may put around them, and the emoji variation selector.
bool Ignored(uint32_t cp) {
    if (cp < 0x80) return !((cp >= '0' && cp <= '9') || (cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z'));
    return cp == 0x29F8 || cp == 0x29F9 || cp == 0xFF02 || cp == 0xFF0A || cp == 0xFF0F || cp == 0xFF1A ||
           cp == 0xFF1C || cp == 0xFF1E || cp == 0xFF1F || cp == 0xFF5C || cp == 0x00A0 || cp == 0x3000 ||
           (cp >= 0x2000 && cp <= 0x200B) || cp == 0xFE0F;
}

void AppendUtf8(std::string& out, uint32_t cp) {
    if (cp < 0x80) {
        out += (char)cp;
    } else if (cp < 0x800) {
        out += (char)(0xC0 | cp >> 6);
        out += (char)(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += (char)(0xE0 | cp >> 12);
        out += (char)(0x80 | (cp >> 6 & 0x3F));
        out += (char)(0x80 | (cp & 0x3F));
    } else {
        out += (char)(0xF0 | cp >> 18);
        out += (char)(0x80 | (cp >> 12 & 0x3F));
        out += (char)(0x80 | (cp >> 6 & 0x3F));
        out += (char)(0x80 | (cp & 0x3F));
    }
}

// The title without the " [id]" yt-dlp ends a file name with, when the stem stands in for a title.
std::string WithoutId(std::string title) {
    const size_t open = title.rfind('[');
    if (open != std::string::npos && title.size() - open == 13 && title.back() == ']' &&
        std::all_of(title.begin() + (ptrdiff_t)open + 1, title.end() - 1, IdChar)) {
        title.erase(open);
        while (!title.empty() && title.back() == ' ') title.pop_back();
    }
    return title;
}

std::string CacheKey(const Query& query) {
    if (std::string id = VideoIdInName(query.fileName); !id.empty()) return "yt-chapters:" + id;
    return "yt-chapters:t:" + TitleKey(WithoutId(query.title)) + ":" + std::to_string(std::llround(query.seconds));
}

}  // namespace

std::string VideoIdInName(std::wstring_view fileName) {
    if (size_t slash = fileName.find_last_of(L"\\/"); slash != std::wstring_view::npos) fileName.remove_prefix(slash + 1);
    const size_t close = fileName.rfind(L']');
    if (close == std::wstring_view::npos || close < 12 || fileName[close - 12] != L'[') return {};
    std::string id;
    for (size_t i = close - 11; i < close; ++i) {
        const wchar_t c = fileName[i];
        if (c > 0x7F || !IdChar((char)c)) return {};
        id += (char)c;
    }
    return id;
}

std::string TitleKey(std::string_view title) {
    std::string out;
    for (size_t i = 0; i < title.size();) {
        uint32_t cp = NextCodePoint(title, i);
        if (Ignored(cp)) continue;
        if (cp >= 'A' && cp <= 'Z') cp += 32;
        AppendUtf8(out, cp);
    }
    return out;
}

bool SameTitle(std::string_view fileTitle, std::string_view videoTitle, double lengthDifference) {
    const std::string a = TitleKey(WithoutId(std::string(fileTitle))), b = TitleKey(videoTitle);
    if (a.empty() || b.empty()) return false;
    if (a == b) return true;
    if (!(std::fabs(lengthDifference) <= 2)) return false;
    const std::string& shorter = a.size() < b.size() ? a : b;
    const std::string& longer = a.size() < b.size() ? b : a;
    return shorter.size() >= 12 && longer.find(shorter) != std::string::npos;
}

std::vector<Chapter> FromDescription(std::string_view description, double seconds) {
    std::vector<Chapter> chapters = userchapters::ParseTracklist(FromUtf8(description), seconds);
    if (chapters.size() < 3 || chapters[0].start > 0.5) return {};
    return chapters;
}

bool Lookup(const Query& query, const std::atomic<bool>& cancel, Found& out) {
    out = Found{};
    if (!(query.seconds >= kMinSeconds)) return false;
    const std::string key = CacheKey(query);
    if (!query.fresh) {
        std::string value;
        bool found = false;
        if (online::CacheGet(key, value, found)) {
            if (found) out.chapters = userchapters::Decode(FromUtf8(value));
            return !out.chapters.empty();
        }
    }
    auto miss = [&] {
        online::CachePut(key, {}, false);
        return false;
    };
    std::string id = VideoIdInName(query.fileName), error;
    const std::string title = WithoutId(query.title);
    if (id.empty()) {
        if (TitleKey(title).size() < 4) return false;
        std::vector<yt::Candidate> candidates;
        if (!yt::Search(title, cancel, candidates, error)) {
            out.error = cancel ? std::string() : error;
            return false;
        }
        for (const yt::Candidate& candidate : candidates) {
            const double difference = (double)candidate.durationSec - query.seconds;
            if (candidate.durationSec && std::fabs(difference) <= kLengthSlack &&
                SameTitle(title, candidate.title, difference)) {
                id = candidate.id;
                break;
            }
        }
        if (id.empty()) return miss();
    }
    std::string description;
    unsigned length = 0;
    if (!yt::FetchDescription(id, cancel, description, length, error)) {
        out.error = cancel ? std::string() : error;
        return false;
    }
    out.videoId = id;
    // A file named for a video but cut, looped or slowed down isn't that video's timeline.
    if (length && std::fabs((double)length - query.seconds) > kLengthSlack) return miss();
    out.chapters = FromDescription(description, query.seconds);
    if (out.chapters.empty()) return miss();
    online::CachePut(key, ToUtf8(userchapters::Encode(out.chapters)), true);
    return true;
}

void Dismiss(const Query& query) {
    // A found entry with nothing in it: Lookup answers "none" without asking, for 30 days.
    online::CachePut(CacheKey(query), {}, true);
}

}  // namespace onlinechapters
