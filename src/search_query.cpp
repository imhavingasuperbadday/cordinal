// Inline search query helpers: autocomplete suggestions and one-click conversion to an
// auto-playlist.
#include "search_query.h"
#include "sort.h"

#include "album_editions.h"
#include "textcase.h"

#include <cmath>
#include <cstdlib>
#include <cwchar>
#include <unordered_map>

namespace {

struct FilterSpec {
    const wchar_t* key;
    const wchar_t* hint;
};

constexpr FilterSpec kFilters[] = {
    {L"year:", L"1990..1999, >=2020"},
    {L"format:", L"flac, mp3, opus, lossless"},
    {L"rating:", L">=4, 5, unrated"},
    {L"played:", L"never, 30d, >90d"},
    {L"added:", L"30d, 2025"},
    {L"bpm:", L"115..125, >=120"},
    {L"edition:", L"remaster, deluxe"},
    {L"dr:", L"<7, >=10"},
    {L"lyrics:", L"word or \"phrase\""},
    {L"artist:", L"name"},
    {L"album:", L"title"},
    {L"title:", L"song title"},
    {L"genre:", L"rock, jazz"},
    {L"plays:", L">=10, 0"},
    {L"length:", L">5:00, 180..300"},
    {L"bitrate:", L">=320"},
    {L"favorite:", L"yes, no"},
    {L"mix:", L"yes, no (1h+ mixes)"},
    {L"person:", L"artist or credit"},
    {L"missing:", L"genre, year, any"},
    {L"shelf:", L"custom shelf name"},
};

// Finds the start offset of the trailing token in `query`, respecting double quotes.
size_t TrailingTokenStart(std::wstring_view query) {
    bool quoted = false;
    size_t start = 0;
    for (size_t i = 0; i < query.size(); ++i) {
        if (query[i] == L'"') quoted = !quoted;
        else if (!quoted && (query[i] == L' ' || query[i] == L'\t')) start = i + 1;
    }
    return start;
}

std::wstring QuoteIfNeeded(std::wstring_view prefix, std::wstring_view value) {
    const bool quote = value.find(L' ') != std::wstring_view::npos;
    std::wstring out;
    out.reserve(prefix.size() + value.size() + (quote ? 2 : 0));
    out.append(prefix);
    if (quote) out.push_back(L'"');
    out.append(value);
    if (quote) out.push_back(L'"');
    return out;
}

void SuggestFromLibrary(const Library& library, std::wstring_view prefix, std::wstring_view partial,
                        int which, size_t maxItems, std::vector<SearchSuggestion>& out) {
    const std::wstring foldedPartial = textcase::SearchFold(partial);
    struct Entry {
        std::wstring text;
        uint32_t count = 0;
        bool isPrefix = false;
    };
    std::unordered_map<std::wstring, size_t> seen;
    std::vector<Entry> items;
    auto add = [&](std::wstring_view raw, uint32_t weight = 1) -> size_t {
        if (raw.empty()) return ~size_t(0);
        std::wstring folded = textcase::SearchFold(raw);
        if (!foldedPartial.empty() && folded.find(foldedPartial) == std::wstring::npos) return ~size_t(0);
        const bool isPref = !foldedPartial.empty() && folded.starts_with(foldedPartial);
        auto [it, inserted] = seen.emplace(std::move(folded), items.size());
        if (inserted) items.push_back({std::wstring(raw), weight, isPref});
        else items[it->second].count += weight;
        return it->second;
    };

    const TrackId n = (TrackId)library.Count();
    // Cap scan for huge libraries so autocomplete stays sub-millisecond.
    const TrackId step = n > 10000 ? n / 10000 : 1;

    if (which == 4) {
        // Codecs are a small dense enum; count them in one pass before formatting names.
        uint32_t counts[64]{};
        for (TrackId id = 0; id < n; id += step) {
            const Track& t = library[id];
            if (!t.InLibrary() || t.codec == Codec::Unknown) continue;
            const size_t c = (size_t)t.codec;
            if (c < std::size(counts)) ++counts[c];
        }
        for (size_t c = 0; c < std::size(counts); ++c)
            if (counts[c]) add(CodecName((Codec)c), counts[c]);
    } else if (which <= 2 || which == 5) {
        // Interned StringPool handles repeat across every track on an album/artist/genre/shelf;
        // open-addressing cache resolves each handle once without std::unordered_map bloat.
        constexpr uint32_t kRejected = ~uint32_t(0);
        struct Slot { uint32_t key = 0; uint32_t val = 0; };
        std::vector<Slot> cache(256);
        size_t used = 0;
        auto grow = [&]() {
            std::vector<Slot> next(cache.size() * 2);
            const size_t mask = next.size() - 1;
            for (const Slot& s : cache) {
                if (!s.key) continue;
                size_t p = (s.key * 2654435761u) & mask;
                while (next[p].key) p = (p + 1) & mask;
                next[p] = s;
            }
            cache.swap(next);
        };
        for (TrackId id = 0; id < n; id += step) {
            const Track& t = library[id];
            if (!t.InLibrary()) continue;
            const uint32_t h = which == 0 ? t.genre : (which == 1 ? t.artist : (which == 2 ? t.album : t.grouping));
            if (!h) continue;
            if ((used + 1) * 10 >= cache.size() * 7) grow();
            const size_t mask = cache.size() - 1;
            size_t p = (h * 2654435761u) & mask;
            while (cache[p].key && cache[p].key != h) p = (p + 1) & mask;
            if (cache[p].key == h) {
                if (cache[p].val != kRejected) ++items[cache[p].val].count;
            } else {
                const size_t idx = add(library.Str(h));
                cache[p] = {h, idx == ~size_t(0) ? kRejected : (uint32_t)idx};
                ++used;
            }
        }
    } else {
        for (TrackId id = 0; id < n; id += step) {
            const Track& t = library[id];
            if (!t.InLibrary()) continue;
            std::wstring ed = AlbumEditionSearchText(id);
            if (!ed.empty()) add(ed);
        }
    }

    SortObjects(items.begin(), items.end(), [](const Entry& a, const Entry& b) {
        if (a.isPrefix != b.isPrefix) return a.isPrefix;
        if (a.count != b.count) return a.count > b.count;
        return a.text < b.text;
    });
    for (size_t i = 0; i < items.size() && out.size() < maxItems; ++i) {
        out.push_back({QuoteIfNeeded(prefix, items[i].text), items[i].text,
                       std::to_wstring(items[i].count) + (items[i].count == 1 ? L" track" : L" tracks")});
    }
}

bool ParseNum(std::wstring_view s, double& out) {
    if (s.empty() || s.size() >= 48) return false;
    wchar_t buf[48];
    for (size_t i = 0; i < s.size(); ++i) buf[i] = s[i];
    buf[s.size()] = L'\0';
    wchar_t* end = nullptr;
    out = std::wcstod(buf, &end);
    return end != buf && *end == L'\0';
}

bool ParseDurationSec(std::wstring_view s, std::string& out) {
    if (s.empty()) return false;
    auto whole = [&](double v) {
        if (!std::isfinite(v) || v < 0 || v > 1e9) return false;
        out = std::to_string((int)std::lround(v));
        return true;
    };
    if (s.back() == L's' || s.back() == L'S') {
        s.remove_suffix(1);
        double v = 0;
        return ParseNum(s, v) && whole(v);
    }
    if (s.back() == L'm' || s.back() == L'M') {
        s.remove_suffix(1);
        double v = 0;
        return ParseNum(s, v) && whole(v * 60.0);
    }
    if (size_t first = s.find(L':'); first != std::wstring_view::npos) {
        double a = 0, b = 0, c = 0;
        const size_t second = s.find(L':', first + 1);
        if (second == std::wstring_view::npos)
            return ParseNum(s.substr(0, first), a) && ParseNum(s.substr(first + 1), b) &&
                   whole(a * 60.0 + b);
        return ParseNum(s.substr(0, first), a) && ParseNum(s.substr(first + 1, second - first - 1), b) &&
               ParseNum(s.substr(second + 1), c) && whole(a * 3600.0 + b * 60.0 + c);
    }
    double v = 0;
    if (!ParseNum(s, v) || !std::isfinite(v)) return false;
    out = ToUtf8(s);
    return true;
}

bool AddNumericRule(RuleField f, std::wstring_view expr, bool isInt, bool isDuration, std::vector<Rule>& rules) {
    if (expr.empty()) return false;
    auto fmt = [&](std::wstring_view s, double delta) -> std::string {
        if (isDuration) {
            std::string sec;
            if (ParseDurationSec(s, sec)) {
                if (delta == 0) return sec;
                double v = std::atof(sec.c_str()) + delta;
                return std::to_string((int)std::lround(v));
            }
        }
        if (delta == 0) return ToUtf8(s);
        double v = 0;
        if (!ParseNum(s, v)) return ToUtf8(s);
        if (isInt) return std::to_string((long long)std::llround(v + (delta > 0 ? 1.0 : -1.0)));
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%.2f", v + delta);
        return buf;
    };
    if (size_t dots = expr.find(L".."); dots != std::wstring_view::npos) {
        std::wstring_view lo = expr.substr(0, dots), hi = expr.substr(dots + 2);
        if (!lo.empty() && !hi.empty()) {
            rules.push_back({f, RuleOp::Between, fmt(lo, 0), fmt(hi, 0)});
            return true;
        }
        if (!lo.empty()) { rules.push_back({f, RuleOp::AtLeast, fmt(lo, 0), ""}); return true; }
        if (!hi.empty()) { rules.push_back({f, RuleOp::AtMost, fmt(hi, 0), ""}); return true; }
        return false;
    }
    if (expr.starts_with(L">=")) { rules.push_back({f, RuleOp::AtLeast, fmt(expr.substr(2), 0), ""}); return true; }
    if (expr.starts_with(L"<=")) { rules.push_back({f, RuleOp::AtMost, fmt(expr.substr(2), 0), ""}); return true; }
    if (expr.starts_with(L"!=")) { rules.push_back({f, RuleOp::NotEquals, fmt(expr.substr(2), 0), ""}); return true; }
    if (expr.starts_with(L">")) { rules.push_back({f, RuleOp::AtLeast, fmt(expr.substr(1), isDuration ? 1.0 : 0.1), ""}); return true; }
    if (expr.starts_with(L"<")) { rules.push_back({f, RuleOp::AtMost, fmt(expr.substr(1), isDuration ? -1.0 : -0.1), ""}); return true; }
    if (expr.starts_with(L"=")) { rules.push_back({f, RuleOp::Equals, fmt(expr.substr(1), 0), ""}); return true; }
    rules.push_back({f, RuleOp::Equals, fmt(expr, 0), ""});
    return true;
}

bool ParseDays(std::wstring_view s, int& days) {
    if (s.empty()) return false;
    int mult = 1;
    wchar_t u = s.back();
    if (u == L'd' || u == L'D') s.remove_suffix(1);
    else if (u == L'w' || u == L'W') { mult = 7; s.remove_suffix(1); }
    else if (u == L'm' || u == L'M') { mult = 30; s.remove_suffix(1); }
    else if (u == L'y' || u == L'Y') { mult = 365; s.remove_suffix(1); }
    else return false;
    double n = 0;
    if (!ParseNum(s, n) || n < 0 || !std::isfinite(n * mult) || n * mult > 1e6) return false;
    days = (int)std::lround(n * mult);
    return true;
}

bool AddDateRule(RuleField f, std::wstring_view expr, bool allowNever, std::vector<Rule>& rules) {
    std::wstring folded = textcase::SearchFold(expr);
    if (allowNever && (folded == L"never" || folded == L"none" || folded == L"0")) {
        rules.push_back({f, RuleOp::Never, "", ""});
        return true;
    }
    std::wstring_view sv = folded;
    bool gt = false;
    if (sv.starts_with(L">=")) { gt = true; sv.remove_prefix(2); }
    else if (sv.starts_with(L"<=")) sv.remove_prefix(2);
    else if (sv.starts_with(L">")) { gt = true; sv.remove_prefix(1); }
    else if (sv.starts_with(L"<")) sv.remove_prefix(1);
    int days = 0;
    if (ParseDays(sv, days)) {
        rules.push_back({f, gt ? RuleOp::NotInLastDays : RuleOp::InLastDays, std::to_string(days), ""});
        return true;
    }
    if (size_t dots = expr.find(L".."); dots != std::wstring_view::npos) {
        std::wstring_view lo = expr.substr(0, dots), hi = expr.substr(dots + 2);
        if (!lo.empty()) rules.push_back({f, RuleOp::OnOrAfter, ToUtf8(lo), ""});
        if (!hi.empty()) rules.push_back({f, RuleOp::Before, ToUtf8(hi), ""});
        return !lo.empty() || !hi.empty();
    }
    if (expr.starts_with(L">=") || expr.starts_with(L">")) {
        size_t skip = expr.size() >= 2 && expr[1] == L'=' ? 2 : 1;
        if (skip >= expr.size()) return false;
        rules.push_back({f, RuleOp::OnOrAfter, ToUtf8(expr.substr(skip)), ""});
        return true;
    }
    if (expr.starts_with(L"<=") || expr.starts_with(L"<")) {
        size_t skip = expr.size() >= 2 && expr[1] == L'=' ? 2 : 1;
        if (skip >= expr.size()) return false;
        rules.push_back({f, RuleOp::Before, ToUtf8(expr.substr(skip)), ""});
        return true;
    }
    rules.push_back({f, RuleOp::OnOrAfter, ToUtf8(expr), ""});
    return true;
}

}  // namespace

std::vector<SearchSuggestion> SearchSuggestions(const Library& library, std::wstring_view query, size_t maxItems) {
    std::vector<SearchSuggestion> out;
    if (query.empty() || maxItems == 0) return out;
    const size_t start = TrailingTokenStart(query);
    std::wstring_view token = query.substr(start);
    if (token.empty()) return out;
    if (token.front() == L'"') token.remove_prefix(1);
    if (token.empty()) return out;

    size_t colon = token.find(L':');
    if (colon == std::wstring_view::npos) {
        std::wstring folded = textcase::SearchFold(token);
        for (const auto& f : kFilters) {
            if (std::wstring_view(f.key).starts_with(folded)) {
                out.push_back({f.key, f.key, f.hint});
                if (out.size() >= maxItems) break;
            }
        }
        return out;
    }

    std::wstring key = textcase::SearchFold(token.substr(0, colon));
    std::wstring_view val = token.substr(colon + 1);
    if (!val.empty() && val.front() == L'"') val.remove_prefix(1);
    std::wstring foldedVal = textcase::SearchFold(val);
    std::wstring prefix = std::wstring(token.substr(0, colon + 1));

    auto addFixed = [&](std::initializer_list<std::pair<const wchar_t*, const wchar_t*>> items) {
        for (auto [v, hint] : items) {
            if (!foldedVal.empty() && std::wstring_view(v).find(foldedVal) == std::wstring_view::npos) continue;
            out.push_back({prefix + v, v, hint});
            if (out.size() >= maxItems) break;
        }
    };

    if (key == L"format" || key == L"codec") {
        SuggestFromLibrary(library, prefix, val, 4, maxItems, out);
        if (out.size() < maxItems) addFixed({{L"lossless", L"FLAC, ALAC, WAV..."}, {L"lossy", L"MP3, Opus, AAC..."}});
    } else if (key == L"played") {
        addFixed({{L"never", L"unplayed tracks"}, {L"7d", L"last 7 days"}, {L"30d", L"last 30 days"},
                  {L"90d", L"last 90 days"}, {L">90d", L"not played recently"}});
    } else if (key == L"added") {
        addFixed({{L"7d", L"last 7 days"}, {L"30d", L"last 30 days"}, {L"90d", L"last 90 days"}, {L"365d", L"last year"}});
    } else if (key == L"rating") {
        addFixed({{L">=4", L"4 stars and up"}, {L">=4.5", L"4.5 stars and up"}, {L"5", L"5 stars"}, {L"unrated", L"no rating"}});
    } else if (key == L"dr") {
        addFixed({{L"<7", L"compressed / loud"}, {L">=10", L"dynamic"}, {L"8..14", L"range in LU"}});
    } else if (key == L"favorite" || key == L"fav") {
        addFixed({{L"yes", L"favorites only"}, {L"no", L"non-favorites"}});
    } else if (key == L"mix") {
        addFixed({{L"yes", L"mixes (1 hour+)"}, {L"no", L"regular tracks"}});
    } else if (key == L"missing") {
        addFixed({{L"genre", L"empty genre"}, {L"year", L"empty date"}, {L"album", L"empty album"},
                  {L"artist", L"empty artist"}, {L"albumartist", L"empty album artist"},
                  {L"composer", L"empty composer"}, {L"track", L"no track number"}, {L"any", L"any core tag"}});
    } else if (key == L"genre") {
        SuggestFromLibrary(library, prefix, val, 0, maxItems, out);
    } else if (key == L"artist" || key == L"albumartist" || key == L"person") {
        SuggestFromLibrary(library, prefix, val, 1, maxItems, out);
    } else if (key == L"album") {
        SuggestFromLibrary(library, prefix, val, 2, maxItems, out);
    } else if (key == L"edition") {
        SuggestFromLibrary(library, prefix, val, 3, maxItems, out);
    } else if (key == L"shelf" || key == L"grouping") {
        SuggestFromLibrary(library, prefix, val, 5, maxItems, out);
    }
    return out;
}

std::wstring ApplySearchSuggestion(std::wstring_view query, std::wstring_view insert) {
    size_t start = TrailingTokenStart(query);
    std::wstring out(query.substr(0, start));
    out.append(insert);
    if (!insert.empty() && insert.back() != L':') out += L' ';
    return out;
}

bool SearchToAutoPlaylist(std::wstring_view query, AutoPlaylist& out) {
    out = AutoPlaylist{};
    out.root.all = true;
    const auto words = FilterWords(query);
    if (words.empty()) return false;

    struct FieldMap {
        const wchar_t* key;
        RuleField field;
    };
    static constexpr FieldMap kMissingRules[] = {
        {L"title", RuleField::Title},         {L"artist", RuleField::Artist},
        {L"album", RuleField::Album},         {L"albumartist", RuleField::AlbumArtist},
        {L"year", RuleField::Year},           {L"date", RuleField::Year},
        {L"genre", RuleField::Genre},         {L"track", RuleField::TrackNo},
        {L"composer", RuleField::Composer},   {L"any", RuleField::Any},
    };
    static constexpr FieldMap kContainsRules[] = {
        {L"artist", RuleField::Artist},       {L"albumartist", RuleField::AlbumArtist},
        {L"title", RuleField::Title},         {L"album", RuleField::Album},
        {L"genre", RuleField::Genre},         {L"composer", RuleField::Composer},
        {L"comment", RuleField::Comment},     {L"grouping", RuleField::Grouping},
        {L"shelf", RuleField::Grouping},
        {L"label", RuleField::Label},         {L"path", RuleField::Path},
        {L"edition", RuleField::Edition},     {L"lyrics", RuleField::Lyrics},
        {L"format", RuleField::Codec},        {L"codec", RuleField::Codec},
        {L"person", RuleField::Any},
    };
    auto findField = [](const auto& table, std::wstring_view k, RuleField& outField) -> bool {
        for (const auto& e : table) {
            if (k == e.key) { outField = e.field; return true; }
        }
        return false;
    };
    auto isTruthy = [](std::wstring_view v) {
        return v == L"yes" || v == L"true" || v == L"1" || v == L"on";
    };

    for (const std::wstring& word : words) {
        size_t colon = word.find(L':');
        if (colon != std::wstring::npos && colon > 0 && colon + 1 < word.size()) {
            std::wstring key = textcase::SearchFold(std::wstring_view(word).substr(0, colon));
            std::wstring_view val = std::wstring_view(word).substr(colon + 1);
            std::wstring foldedVal = textcase::SearchFold(val);
            RuleField rf{};
            if (key == L"missing" && findField(kMissingRules, foldedVal, rf)) {
                out.root.rules.push_back({rf, RuleOp::IsEmpty, "", ""});
                continue;
            }
            if (findField(kContainsRules, key, rf)) {
                out.root.rules.push_back({rf, RuleOp::Contains, ToUtf8(val), ""});
                continue;
            }
            if ((key == L"year" || key == L"date") && AddNumericRule(RuleField::Year, val, true, false, out.root.rules)) continue;
            if (key == L"rating") {
                if (foldedVal == L"unrated" || foldedVal == L"none" || foldedVal == L"0") {
                    out.root.rules.push_back({RuleField::Rating, RuleOp::IsEmpty, "", ""});
                    continue;
                }
                if (AddNumericRule(RuleField::Rating, val, false, false, out.root.rules)) continue;
            }
            if (key == L"bpm" && AddNumericRule(RuleField::Bpm, val, true, false, out.root.rules)) continue;
            if (key == L"dr" && AddNumericRule(RuleField::Dr, val, false, false, out.root.rules)) continue;
            if ((key == L"plays" || key == L"playcount") && AddNumericRule(RuleField::PlayCount, val, true, false, out.root.rules)) continue;
            if (key == L"bitrate" && AddNumericRule(RuleField::Bitrate, val, true, false, out.root.rules)) continue;
            if ((key == L"length" || key == L"duration") && AddNumericRule(RuleField::Length, val, true, true, out.root.rules)) continue;
            if (key == L"favorite" || key == L"fav") {
                out.root.rules.push_back({RuleField::Favorite, RuleOp::Equals, isTruthy(foldedVal) ? "1" : "0", ""});
                continue;
            }
            if (key == L"mix") {
                bool yes = isTruthy(foldedVal);
                out.root.rules.push_back({RuleField::Length, yes ? RuleOp::AtLeast : RuleOp::AtMost, yes ? "3600" : "3599", ""});
                continue;
            }
            if (key == L"played" && AddDateRule(RuleField::LastPlayed, val, true, out.root.rules)) continue;
            if (key == L"added" && AddDateRule(RuleField::DateAdded, val, false, out.root.rules)) continue;
        }
        out.root.rules.push_back({RuleField::Any, RuleOp::Contains, ToUtf8(word), ""});
    }
    return !out.root.rules.empty();
}
