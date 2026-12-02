// Offline pattern-based tag parser (tag_parse.h).
#include "tag_parse.h"

#include "textcase.h"

#include <algorithm>
#include <cwctype>

namespace tagparse {

namespace {

std::wstring_view TrimWsView(std::wstring_view s) {
    size_t a = 0, b = s.size();
    while (a < b && iswspace(s[a])) ++a;
    while (b > a && iswspace(s[b - 1])) --b;
    return s.substr(a, b - a);
}

struct Token {
    bool isField = false;
    std::wstring text;  // lowercased field name or literal delimiter
};

struct Capture {
    std::wstring_view field;
    std::wstring_view value;
};

bool ParsePatternTokens(std::wstring_view pattern, std::vector<Token>& out) {
    out.clear();
    size_t i = 0;
    while (i < pattern.size()) {
        size_t p = pattern.find(L'%', i);
        if (p == std::wstring_view::npos) {
            out.push_back({false, std::wstring(pattern.substr(i))});
            break;
        }
        if (p > i) out.push_back({false, std::wstring(pattern.substr(i, p - i))});
        size_t q = pattern.find(L'%', p + 1);
        if (q == std::wstring_view::npos) return false;
        std::wstring field = textcase::SearchFold(pattern.substr(p + 1, q - p - 1));
        if (field.empty()) return false;
        out.push_back({true, std::move(field)});
        i = q + 1;
    }
    bool hasField = false;
    for (const Token& t : out)
        if (t.isField) hasField = true;
    return hasField;
}

// Finds `needle` in `hay` from `from`; treats " - " flexibly so en-dash / em-dash (" – " / " — ")
// also matches common real-world titles.
bool FindLiteral(std::wstring_view hay, std::wstring_view needle, size_t from, size_t& pos, size_t& len) {
    if (needle.empty()) {
        pos = from;
        len = 0;
        return true;
    }
    size_t p = hay.find(needle, from);
    if (needle == L" - ") {
        for (std::wstring_view alt : {std::wstring_view(L" \x2013 "), std::wstring_view(L" \x2014 "), std::wstring_view(L" -- ")}) {
            size_t q = hay.find(alt, from);
            if (q != std::wstring_view::npos && (p == std::wstring_view::npos || q < p)) {
                p = q;
                len = alt.size();
            }
        }
        if (p != std::wstring_view::npos) {
            if (hay.substr(p, needle.size()) == needle) len = needle.size();
            pos = p;
            return true;
        }
        return false;
    }
    if (p == std::wstring_view::npos) return false;
    pos = p;
    len = needle.size();
    return true;
}

bool MatchRecursive(std::wstring_view input, size_t pos, const std::vector<Token>& tokens, size_t ti,
                    std::vector<Capture>& captures) {
    if (ti >= tokens.size()) return pos == input.size();
    const Token& tok = tokens[ti];
    if (!tok.isField) {
        size_t found = 0, len = 0;
        if (!FindLiteral(input, tok.text, pos, found, len) || found != pos) return false;
        return MatchRecursive(input, pos + len, tokens, ti + 1, captures);
    }
    // Field at the end consumes the rest of the string.
    if (ti + 1 >= tokens.size()) {
        std::wstring_view val = TrimWsView(input.substr(pos));
        if (val.empty()) return false;
        captures.push_back({tok.text, val});
        return true;
    }
    // Next token must be a literal delimiter.
    if (tokens[ti + 1].isField) return false;
    const std::wstring& delim = tokens[ti + 1].text;
    size_t search = pos;
    while (search <= input.size()) {
        size_t found = 0, len = 0;
        if (!FindLiteral(input, delim, search, found, len)) break;
        std::wstring_view val = TrimWsView(input.substr(pos, found - pos));
        if (!val.empty()) {
            size_t mark = captures.size();
            captures.push_back({tok.text, val});
            if (MatchRecursive(input, found + len, tokens, ti + 2, captures)) return true;
            captures.resize(mark);
        }
        search = found + std::max<size_t>(1, len);
    }
    return false;
}

bool DigitsOnly(std::wstring_view s) {
    if (s.empty()) return false;
    for (wchar_t c : s)
        if (c < L'0' || c > L'9') return false;
    return true;
}

}  // namespace

bool MatchPattern(std::wstring_view input, std::wstring_view pattern, const Library& lib, TrackId id,
                  bool overwriteExisting, TagEdit& out, std::wstring& summary) {
    out = TagEdit{};
    summary.clear();
    if (!lib.Contains(id) || input.empty() || pattern.empty()) return false;
    std::vector<Token> tokens;
    if (!ParsePatternTokens(pattern, tokens)) return false;
    const std::wstring_view trimmedInput = TrimWsView(input);
    std::vector<Capture> captures;
    if (!MatchRecursive(trimmedInput, 0, tokens, 0, captures)) return false;

    const Track& t = lib[id];
    auto current = [&](StringPool::Handle h) -> std::wstring { return h ? lib.Str(h) : std::wstring{}; };
    auto appendSummary = [&](const wchar_t* label, std::wstring_view val) {
        if (!summary.empty()) summary += L", ";
        summary += label;
        summary += L" \x2192 ";
        summary.append(val);
    };

    struct TextField {
        const wchar_t* name;
        const wchar_t* label;
        StringPool::Handle Track::*src;
        std::optional<std::string> TagEdit::*dst;
    };
    static constexpr TextField kTextFields[] = {
        {L"artist", L"Artist", &Track::artist, &TagEdit::artist},
        {L"title", L"Title", &Track::title, &TagEdit::title},
        {L"album", L"Album", &Track::album, &TagEdit::album},
        {L"albumartist", L"Album artist", &Track::albumArtist, &TagEdit::albumArtist},
        {L"album artist", L"Album artist", &Track::albumArtist, &TagEdit::albumArtist},
        {L"genre", L"Genre", &Track::genre, &TagEdit::genre},
    };

    for (const auto& [field, val] : captures) {
        if (field == L"_" || field == L"ignore") continue;
        bool handled = false;
        for (const TextField& tf : kTextFields) {
            if (field != tf.name) continue;
            handled = true;
            auto cur = current(t.*tf.src);
            bool splitSelf = (tf.dst == &TagEdit::title && cur == trimmedInput);
            if ((overwriteExisting || cur.empty() || splitSelf) && cur != val) {
                out.*tf.dst = ToUtf8(val);
                appendSummary(tf.label, val);
            }
            break;
        }
        if (handled) continue;
        if (field == L"year" || field == L"date") {
            if (val.size() < 4 || !DigitsOnly(val.substr(0, 4))) return false;
            auto cur = current(t.date);
            if ((overwriteExisting || cur.empty()) && cur != val) {
                out.date = ToUtf8(val);
                appendSummary(L"Year", val);
            }
        } else if (field == L"track" || field == L"tracknumber") {
            if (!DigitsOnly(val)) return false;
            uint32_t num = 0;
            for (wchar_t c : val) num = std::min<uint32_t>(num * 10 + (uint32_t)(c - L'0'), 9999u);
            if (num == 0) return false;
            if ((overwriteExisting || t.trackNo == 0) && t.trackNo != num) {
                out.track = num;
                appendSummary(L"#", std::to_wstring(num));
            }
        } else {
            return false;
        }
    }
    return !out.Empty();
}

std::wstring SourceText(const Library& lib, TrackId id, Source source) {
    const Track& t = lib[id];
    if (source == Source::Title && t.title) return lib.Str(t.title);
    return StemOf(lib.Str(t.file));
}

std::vector<Row> Plan(const Library& lib, const std::vector<TrackId>& ids, std::wstring_view pattern,
                      Source source, bool overwriteExisting) {
    std::vector<Row> rows;
    rows.reserve(ids.size());
    TagEdit edit;
    for (TrackId id : ids) {
        if (!lib.Contains(id)) continue;
        Row r;
        r.id = id;
        r.writable = CanWriteTags(lib.Path(id));
        r.source = SourceText(lib, id, source);
        r.matched = MatchPattern(r.source, pattern, lib, id, overwriteExisting, edit, r.summary);
        rows.push_back(std::move(r));
    }
    return rows;
}

std::vector<std::pair<TrackId, TagEdit>> BuildEdits(const Library& lib, const std::vector<TrackId>& ids,
                                                    std::wstring_view pattern, Source source, bool overwriteExisting) {
    std::vector<std::pair<TrackId, TagEdit>> batch;
    std::wstring summary;
    for (TrackId id : ids) {
        if (!lib.Contains(id) || !CanWriteTags(lib.Path(id))) continue;
        TagEdit edit;
        if (MatchPattern(SourceText(lib, id, source), pattern, lib, id, overwriteExisting, edit, summary) && !edit.Empty())
            batch.emplace_back(id, std::move(edit));
    }
    return batch;
}

}  // namespace tagparse
