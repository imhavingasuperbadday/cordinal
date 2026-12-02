// User-pasted mix chapter parser and INI serializer (chapters_user.h).
#include "chapters_user.h"
#include "library.h"
#include "sort.h"

#include <algorithm>
#include <cmath>
#include <cwctype>

namespace userchapters {

namespace {

bool IsDigit(wchar_t c) { return c >= L'0' && c <= L'9'; }

// Parses M:SS or H:MM:SS (optional fractional seconds) starting at `s[at]`. Returns length consumed.
size_t ParseTimestampAt(std::wstring_view s, size_t at, double& seconds) {
    size_t p = at;
    unsigned parts[3] = {};
    int count = 0;
    while (count < 3) {
        size_t d0 = p;
        unsigned val = 0;
        while (p < s.size() && IsDigit(s[p]) && p - d0 < 4) {
            val = val * 10 + (unsigned)(s[p] - L'0');
            ++p;
        }
        if (p == d0) return 0;
        if (count > 0 && p - d0 != 2) return 0;
        parts[count++] = val;
        if (p < s.size() && s[p] == L':') {
            ++p;
            continue;
        }
        break;
    }
    if (count < 2) return 0;
    if (count == 2 && parts[1] >= 60) return 0;
    if (count == 3 && (parts[1] >= 60 || parts[2] >= 60)) return 0;
    double frac = 0;
    if (p < s.size() && s[p] == L'.') {
        size_t f0 = ++p;
        double scale = 0.1;
        while (p < s.size() && IsDigit(s[p])) {
            frac += (s[p] - L'0') * scale;
            scale *= 0.1;
            ++p;
        }
        if (p == f0) return 0;
    }
    // Don't match the middle of a longer number or word (e.g. "2026:01").
    if (at > 0 && iswalnum(s[at - 1])) return 0;
    if (p < s.size() && iswalnum(s[p])) return 0;
    seconds = count == 2 ? parts[0] * 60.0 + parts[1] + frac
                         : parts[0] * 3600.0 + parts[1] * 60.0 + parts[2] + frac;
    return p - at;
}

std::wstring CleanTitle(std::wstring_view s) {
    size_t a = 0, b = s.size();
    auto trimLead = [](wchar_t c) {
        return iswspace(c) || c == L'-' || c == L'\x2013' || c == L'\x2014' || c == L'|' || c == L':' ||
               c == L'\x2022' || c == L'\x00B7';
    };
    auto trimTrail = [](wchar_t c) {
        return iswspace(c) || c == L'-' || c == L'\x2013' || c == L'\x2014' || c == L'|' || c == L':' ||
               c == L'\x2022' || c == L'\x00B7';
    };
    while (a < b && trimLead(s[a])) ++a;
    while (b > a && trimTrail(s[b - 1])) --b;
    // Strip a matched outer pair of [...] or (...) around the whole chapter title.
    while (b - a >= 2 && ((s[a] == L'[' && s[b - 1] == L']') || (s[a] == L'(' && s[b - 1] == L')'))) {
        ++a;
        --b;
        while (a < b && iswspace(s[a])) ++a;
        while (b > a && iswspace(s[b - 1])) --b;
    }
    std::wstring out;
    out.reserve(b - a);
    for (size_t i = a; i < b; ++i) {
        wchar_t c = s[i];
        if (c == L'\t' || c == L'\r' || c == L'\n') c = L' ';
        out.push_back(c);
    }
    return out;
}

}  // namespace

std::vector<Chapter> ParseTracklist(std::wstring_view text, double maxDuration) {
    std::vector<Chapter> out;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t end = text.find_first_of(L"\r\n", pos);
        if (end == std::wstring_view::npos) end = text.size();
        std::wstring_view line = text.substr(pos, end - pos);
        pos = end;
        while (pos < text.size() && (text[pos] == L'\r' || text[pos] == L'\n')) ++pos;

        // Look for a timestamp near the start (allowing "[0:00]" or "1. 0:00") or at the end.
        double sec = -1;
        size_t tsStart = 0, tsLen = 0;
        for (size_t i = 0; i < line.size(); ++i) {
            if (!IsDigit(line[i])) continue;
            double s = 0;
            if (size_t len = ParseTimestampAt(line, i, s)) {
                sec = s;
                tsStart = i;
                tsLen = len;
                break;
            }
        }
        if (sec < 0 || (maxDuration > 0 && sec >= maxDuration)) continue;
        std::wstring title = CleanTitle(line.substr(tsStart + tsLen));
        if (title.empty()) title = CleanTitle(line.substr(0, tsStart));
        out.push_back({sec, ToUtf8(title)});
    }
    SortObjects(out.begin(), out.end(), [](const Chapter& a, const Chapter& b) { return a.start < b.start; });
    out.erase(std::unique(out.begin(), out.end(), [](const Chapter& a, const Chapter& b) {
                  return std::fabs(a.start - b.start) < 0.25;
              }),
              out.end());
    return out;
}

std::wstring Encode(const std::vector<Chapter>& chapters) {
    std::wstring out;
    for (const Chapter& ch : chapters) {
        if (!out.empty()) out += L'\t';
        long long ms = std::llround(std::max(0.0, ch.start) * 1000.0);
        out += std::to_wstring(ms);
        out += L'=';
        std::wstring title = FromUtf8(ch.title);
        for (wchar_t c : title) out += (c == L'\t' || c == L'\r' || c == L'\n') ? L' ' : c;
    }
    return out;
}

std::vector<Chapter> Decode(std::wstring_view encoded) {
    std::vector<Chapter> out;
    size_t pos = 0;
    while (pos < encoded.size()) {
        size_t tab = encoded.find(L'\t', pos);
        if (tab == std::wstring_view::npos) tab = encoded.size();
        std::wstring_view item = encoded.substr(pos, tab - pos);
        pos = tab < encoded.size() ? tab + 1 : encoded.size();
        size_t eq = item.find(L'=');
        if (eq == std::wstring_view::npos || eq == 0) continue;
        std::wstring num(item.substr(0, eq));
        wchar_t* end = nullptr;
        long long ms = wcstoll(num.c_str(), &end, 10);
        if (!end || *end != L'\0' || ms < 0) continue;
        out.push_back({ms / 1000.0, ToUtf8(item.substr(eq + 1))});
    }
    SortObjects(out.begin(), out.end(), [](const Chapter& a, const Chapter& b) { return a.start < b.start; });
    return out;
}

}  // namespace userchapters
