// Auto-playlist engine: reading a playlist's serialized rules, matching them against the library,
// and writing the rules back. See autoplaylist.h for the type and rule description.
//
// The saved format ("cordinal-auto 1") is a "limit" line followed by a nested "group"/"rule"/"end"
// tree mirroring RuleGroup. The k*Keys tables are the stable on-disk identifiers; the k*Names
// tables are UI-only and may change freely. Parsing is lenient: an unknown rule is skipped so a
// file from a newer version still loads.
#include "sort.h"
#include "album_editions.h"
#include "autoplaylist.h"
#include "playlog.h"
#include "textcase.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <limits>
#include <random>
#include <unordered_map>

namespace {

// Stable identifiers used in the saved text (never change them; append new ones).
const char* const kFieldKeys[] = {"any", "title", "artist", "albumartist", "album", "genre", "composer", "comment", "grouping",
                                  "label", "path", "codec", "year", "rating", "plays", "skips", "length", "bitrate", "track",
                                  "disc", "bpm", "lastplayed", "added", "plays30", "plays365", "samplerate",
                                  "channels", "size", "gain", "firstplayed", "favorite", "dr", "edition", "lyrics"};
const wchar_t* const kFieldNames[] = {L"Any text", L"Title", L"Artist", L"Album artist", L"Album", L"Genre", L"Composer",
                                      L"Comment", L"Grouping", L"Label", L"Path", L"Codec", L"Year", L"Rating", L"Play count",
                                      L"Skip count", L"Length (seconds)", L"Bitrate (kbps)", L"Track number", L"Disc number",
                                      L"BPM", L"Last played", L"Date added", L"Plays in the last 30 days",
                                      L"Plays in the last 365 days", L"Sample rate (kHz)", L"Channels",
                                      L"File size (MB)", L"Track gain (dB)", L"First played", L"Favorite (0 or 1)",
                                      L"Dynamic range (LU)", L"Edition", L"Lyrics"};
const char* const kOpKeys[] = {"contains", "notcontains", "is", "isnot", "starts", "ends", "empty", "notempty",
                               "eq", "ne", "atleast", "atmost", "between", "inlast", "notinlast", "never",
                               "before", "after"};
const wchar_t* const kOpNames[] = {L"contains", L"doesn't contain", L"is", L"is not", L"starts with", L"ends with",
                                   L"is empty", L"isn't empty", L"is", L"is not", L"is at least", L"is at most", L"is between",
                                   L"in the last (days)", L"not in the last (days)", L"never",
                                   L"before (YYYY-MM-DD)", L"on or after (YYYY-MM-DD)"};
const char* const kPickKeys[] = {"random", "mostplayed", "leastplayed", "highestrated", "lowestrated", "recentlyadded",
                                 "recentlyplayed", "leastrecentlyplayed"};
const wchar_t* const kPickNames[] = {L"random", L"most played", L"least played", L"highest rated", L"lowest rated",
                                     L"most recently added", L"most recently played", L"least recently played"};
static_assert(std::size(kFieldKeys) == (size_t)RuleField::Count && std::size(kFieldNames) == (size_t)RuleField::Count);
static_assert(std::size(kOpKeys) == (size_t)RuleOp::Count && std::size(kOpNames) == (size_t)RuleOp::Count);
static_assert(std::size(kPickKeys) == (size_t)PickBy::Count && std::size(kPickNames) == (size_t)PickBy::Count);
const char* const kUnitKeys[] = {"tracks", "minutes", "mb", "gb"};
const wchar_t* const kUnitNames[] = {L"tracks", L"minutes", L"MB", L"GB"};
static_assert(std::size(kUnitKeys) == (size_t)LimitUnit::Count && std::size(kUnitNames) == (size_t)LimitUnit::Count);

template <size_t N>
int IndexOf(const char* const (&keys)[N], const std::string& k) {
    for (size_t i = 0; i < N; ++i)
        if (k == keys[i]) return (int)i;
    return -1;
}

double ParseNumber(const std::string& s) {
    // "3:30" (minutes:seconds) or a plain number.
    size_t colon = s.find(':');
    if (colon != std::string::npos) return atof(s.c_str()) * 60 + atof(s.c_str() + colon + 1);
    return atof(s.c_str());
}

// Matches a track against rules, caching lowercased strings per handle.
class Matcher {
public:
    Matcher(const Library& library = g_lib, const std::vector<PlayEvent>& log = PlayLog())
        : library_(library), log_(log), now_(UnixNow()) {}

    static constexpr size_t kMaxGroupDepth = 32;

    bool Match(const RuleGroup& g, TrackId id, size_t depth = 0) {
        if (depth > kMaxGroupDepth) return false;
        if (g.rules.empty() && g.groups.empty()) return true;
        for (const Rule& r : g.rules) {
            bool m = Match(r, id);
            if (g.all && !m) return false;
            if (!g.all && m) return true;
        }
        for (const RuleGroup& sub : g.groups) {
            bool m = Match(sub, id, depth + 1);
            if (g.all && !m) return false;
            if (!g.all && m) return true;
        }
        return g.all;
    }

    bool Match(const Rule& r, TrackId id) {
        const Track& t = library_[id];
        if (IsDateField(r.field)) {
            uint32_t when = r.field == RuleField::LastPlayed ? t.lastPlayed
                            : r.field == RuleField::FirstPlayed ? t.firstPlayed : t.added;
            if (r.op == RuleOp::Before || r.op == RuleOp::OnOrAfter) {
                // A track with no date is neither before nor after any day.
                uint32_t day;
                if (!when || !ParseRuleDate(r.value, day)) return false;
                return r.op == RuleOp::Before ? when < day : when >= day;
            }
            double days = ParseNumber(r.value);
            if ((r.op == RuleOp::InLastDays || r.op == RuleOp::NotInLastDays) &&
                (!std::isfinite(days) || days < 0)) return false;
            uint32_t cutoff = now_ - (uint32_t)std::clamp(std::isfinite(days) ? days * 86400.0 : 0.0, 0.0, (double)now_);
            switch (r.op) {
                case RuleOp::InLastDays: return when && when >= cutoff;
                case RuleOp::NotInLastDays: return !when || when < cutoff;
                case RuleOp::Never: return !when;
                case RuleOp::IsEmpty: return !when;
                case RuleOp::NotEmpty: return when != 0;
                default: return false;
            }
        }
        if (!IsTextField(r.field)) {
            double v = r.field == RuleField::Plays30 || r.field == RuleField::Plays365 ? RecentPlays(r.field, id)
                                                                                    : Number(r.field, t, id);
            double a = ParseNumber(r.value), b = ParseNumber(r.value2);
            // A small tolerance: the values are typed in as text and compared as doubles.
            switch (r.op) {
                case RuleOp::Equals: return std::fabs(v - a) < 1e-6;
                case RuleOp::NotEquals: return std::fabs(v - a) >= 1e-6;
                case RuleOp::AtLeast: return v >= a - 1e-6;
                case RuleOp::AtMost: return v <= a + 1e-6;
                case RuleOp::Between: return v >= std::min(a, b) - 1e-6 && v <= std::max(a, b) + 1e-6;
                // Unknown numbers are NaN; a gain of 0 dB is a measurement, other zeros are not.
                case RuleOp::IsEmpty: return std::isnan(v) || (r.field != RuleField::TrackGain && v == 0);
                case RuleOp::NotEmpty: return !std::isnan(v) && (r.field == RuleField::TrackGain || v != 0);
                default: return false;
            }
        }
        if (r.op == RuleOp::IsEmpty || r.op == RuleOp::NotEmpty) {
            bool empty = TextEmpty(r.field, id, t);
            return r.op == RuleOp::IsEmpty ? empty : !empty;
        }
        std::wstring hay = Text(r.field, id, t);
        const std::wstring& needle = Needle(r.value);
        switch (r.op) {
            case RuleOp::Contains: return hay.find(needle) != std::wstring::npos;
            case RuleOp::NotContains: return hay.find(needle) == std::wstring::npos;
            case RuleOp::Is: return hay == needle;
            case RuleOp::IsNot: return hay != needle;
            case RuleOp::StartsWith: return hay.compare(0, needle.size(), needle) == 0;
            case RuleOp::EndsWith: return hay.size() >= needle.size() && hay.compare(hay.size() - needle.size(), needle.size(), needle) == 0;
            default: return false;
        }
    }

private:
    const Library& library_;
    const std::vector<PlayEvent>& log_;
    std::unordered_map<StringPool::Handle, std::wstring> lower_;
    std::unordered_map<std::string, std::wstring> needles_;
    uint32_t now_;
    std::vector<uint32_t> plays30_, plays365_;  // counted plays per track, built on first use
    bool built30_ = false, built365_ = false;

    // Counted plays of a track in the last 30 or 365 days. The counts for every track are built
    // in one pass over the log, once per matcher (so once per evaluation).
    uint32_t RecentPlays(RuleField f, TrackId id) {
        bool thirty = f == RuleField::Plays30;
        std::vector<uint32_t>& counts = thirty ? plays30_ : plays365_;
        bool& built = thirty ? built30_ : built365_;
        if (!built) {
            uint32_t days = thirty ? 30 : 365;
            uint32_t since = now_ - (uint32_t)std::min<uint64_t>((uint64_t)days * 86400, now_);
            counts.assign(library_.Count(), 0);
            for (const PlayEvent& e : log_)
                if ((e.flags & PlayEvent::kCounted) && e.time >= since && e.id < counts.size()) ++counts[e.id];
            built = true;
        }
        return id < counts.size() ? counts[id] : 0;
    }

    const std::wstring& Needle(const std::string& s) {
        auto [it, added] = needles_.emplace(s, std::wstring());
        if (added) it->second = textcase::SearchFold(FromUtf8(s));
        return it->second;
    }

    const std::wstring& Str(StringPool::Handle h) {
        auto [it, added] = lower_.emplace(h, std::wstring());
        if (added) it->second = textcase::SearchFold(library_.Str(h));
        return it->second;
    }

    bool TextEmpty(RuleField f, TrackId id, const Track& t) {
        switch (f) {
            case RuleField::Title: return !t.title && !t.file;
            case RuleField::Artist: return !t.artist;
            case RuleField::AlbumArtist: return !t.albumArtist && !t.artist;
            case RuleField::Album: return !t.album;
            case RuleField::Genre: return !t.genre;
            case RuleField::Composer: return !t.composer;
            case RuleField::Comment: return !t.comment;
            case RuleField::Grouping: return !t.grouping;
            case RuleField::Label: return !t.label;
            case RuleField::Path: return !t.dir && !t.file;
            case RuleField::Codec: return *CodecName(t.codec) == 0;
            case RuleField::Edition: return AlbumEditionSearchText(id).empty();
            case RuleField::Lyrics: return !library_.Lyrics(id);
            case RuleField::Any:
                return TextEmpty(RuleField::Title, id, t) && !t.artist && !t.albumArtist && !t.album && !t.genre &&
                       !t.composer && !t.comment && !t.grouping && !t.label && !library_.Lyrics(id);
            default: return true;
        }
    }

    std::wstring Text(RuleField f, TrackId id, const Track& t) {
        switch (f) {
            case RuleField::Title: {
                std::wstring title = t.title ? library_.Str(t.title) : StemOf(library_.Path(id));
                return textcase::SearchFold(title);
            }
            case RuleField::Artist: return Str(t.artist);
            case RuleField::AlbumArtist: return Str(t.albumArtist ? t.albumArtist : t.artist);
            case RuleField::Album: return Str(t.album);
            case RuleField::Genre: return Str(t.genre);
            case RuleField::Composer: return Str(t.composer);
            case RuleField::Comment: return Str(t.comment);
            case RuleField::Grouping: return Str(t.grouping);
            case RuleField::Label: return Str(t.label);
            case RuleField::Path: return textcase::SearchFold(library_.Path(id));
            case RuleField::Codec: return textcase::SearchFold(CodecName(t.codec));
            case RuleField::Edition: return textcase::SearchFold(AlbumEditionSearchText(id));
            case RuleField::Lyrics: return Str(library_.Lyrics(id));
            case RuleField::Any: {
                std::wstring all = Text(RuleField::Title, id, t);
                for (auto h : {t.artist, t.albumArtist, t.album, t.genre, t.composer, t.comment, t.grouping, t.label}) all += L"\n" + Str(h);
                if (StringPool::Handle lh = library_.Lyrics(id)) all += L"\n" + Str(lh);
                return all;
            }
            default: return {};
        }
    }

    double Number(RuleField f, const Track& t, TrackId id) {
        switch (f) {
            case RuleField::Year: {
                std::string_view d = library_.View(t.date);
                while (!d.empty() && (unsigned char)d.front() <= ' ') d.remove_prefix(1);
                bool neg = !d.empty() && d.front() == '-';
                if (neg || (!d.empty() && d.front() == '+')) d.remove_prefix(1);
                long long v = 0;
                for (char c : d) {
                    if (c < '0' || c > '9') break;
                    constexpr auto max = std::numeric_limits<long long>::max();
                    if (v > (max - (c - '0')) / 10) {
                        v = max;
                        break;
                    }
                    v = v * 10 + (c - '0');
                }
                return (double)(neg ? -v : v);
            }
            case RuleField::Rating: return t.rating / 20.0;
            case RuleField::Favorite: return library_.Favorite(id) ? 1 : 0;
            case RuleField::PlayCount: return t.playCount;
            case RuleField::SkipCount: return t.skipCount;
            case RuleField::Length: return t.durationMs / 1000.0;
            case RuleField::Bitrate: return t.bitrate;
            case RuleField::TrackNo: return t.trackNo;
            case RuleField::Disc: return t.disc;
            case RuleField::Bpm: return t.bpm;
            case RuleField::SampleRate: return t.sampleRate / 1000.0;
            case RuleField::Channels: return t.channels;
            case RuleField::FileSize: return t.fileSize / 1e6;
            case RuleField::TrackGain:
                return t.rgTrackGain == kNoGain ? std::numeric_limits<double>::quiet_NaN() : t.rgTrackGain / 100.0;
            case RuleField::Dr:
                return t.rgHigh ? (t.rgHigh - 1) / 4.0 : std::numeric_limits<double>::quiet_NaN();
            default: return 0;
        }
    }
};

// Newlines and tabs would break the line-based format.
std::string Clean(const std::string& s) {
    std::string r = s;
    for (auto& c : r)
        if (c == '\t' || c == '\n' || c == '\r') c = ' ';
    return r;
}

// The saved format uses C-locale whitespace and decimal integers. Keep stream extraction's
// partial-number, overflow and failure behavior without linking the iostream/locale machinery.
class Fields {
    const char* p_;
    const char* end_;
    bool failed_ = false;
    static bool Space(char c) { return c == ' ' || (c >= '\t' && c <= '\r'); }
    bool Skip() {
        while (p_ != end_ && Space(*p_)) ++p_;
        return !failed_ && p_ != end_;
    }
public:
    explicit Fields(const std::string& line) : p_(line.c_str()), end_(p_ + line.size()) {}
    std::string Word() {
        if (!Skip()) return {};
        const char* first = p_;
        while (p_ != end_ && !Space(*p_)) ++p_;
        return {first, p_};
    }
    template <class T, class Parse>
    void Number(T& value, Parse parse) {
        if (!Skip()) return;
        char* end = nullptr;
        errno = 0;
        value = (T)parse(p_, &end, 10);
        failed_ = end == p_ || errno == ERANGE;
        p_ = end;
    }
    std::string Rest() const { return failed_ ? std::string() : std::string(p_, end_); }
};

bool NextLine(std::string_view& input, std::string& line) {
    if (input.empty()) return false;
    size_t end = input.find('\n');
    line = input.substr(0, end);
    input.remove_prefix(end == std::string_view::npos ? input.size() : end + 1);
    return true;
}

constexpr size_t kMaxGroupDepth = 32;

// One group and its nested groups, terminated by "end". A rule's value and value2 are tab-separated.
void WriteGroup(std::string& o, const RuleGroup& g, size_t depth = 0) {
    o += g.all ? "group all\n" : "group any\n";
    for (const Rule& r : g.rules)
        o += std::string("rule ") + kFieldKeys[(int)r.field] + " " + kOpKeys[(int)r.op] + " " + Clean(r.value) + "\t" + Clean(r.value2) + "\n";
    if (depth < kMaxGroupDepth)
        for (const RuleGroup& sub : g.groups) WriteGroup(o, sub, depth + 1);
    o += "end\n";
}

}  // namespace

const wchar_t* RuleFieldName(RuleField f) { return kFieldNames[(int)f]; }
const wchar_t* RuleOpName(RuleOp op) { return kOpNames[(int)op]; }
const wchar_t* PickByName(PickBy p) { return kPickNames[(int)p]; }
const wchar_t* LimitUnitName(LimitUnit u) { return kUnitNames[(int)u]; }
bool IsTextField(RuleField f) { return f <= RuleField::Codec || f == RuleField::Edition || f == RuleField::Lyrics; }
bool IsDateField(RuleField f) {
    return f == RuleField::LastPlayed || f == RuleField::DateAdded || f == RuleField::FirstPlayed;
}

std::vector<RuleOp> OpsFor(RuleField f) {
    if (IsDateField(f)) return {RuleOp::InLastDays, RuleOp::NotInLastDays, RuleOp::Before, RuleOp::OnOrAfter, RuleOp::Never};
    if (IsTextField(f))
        return {RuleOp::Contains, RuleOp::NotContains, RuleOp::Is, RuleOp::IsNot, RuleOp::StartsWith, RuleOp::EndsWith,
                RuleOp::IsEmpty, RuleOp::NotEmpty};
    return {RuleOp::Equals, RuleOp::NotEquals, RuleOp::AtLeast, RuleOp::AtMost, RuleOp::Between, RuleOp::IsEmpty, RuleOp::NotEmpty};
}

bool ParseRuleDate(const std::string& text, uint32_t& when) {
    // Digits separated by '-', '/' or '.': a year, then optionally a month and a day.
    int parts[3] = {0, 1, 1}, n = 0, digits = 0;
    size_t b = text.find_first_not_of(' '), e = text.find_last_not_of(' ');
    if (b == std::string::npos) return false;
    for (size_t i = b; i <= e; ++i) {
        char c = text[i];
        if (c >= '0' && c <= '9') {
            if (++digits > 4) return false;
            parts[n] = (digits == 1 ? 0 : parts[n] * 10) + (c - '0');
        } else if ((c == '-' || c == '/' || c == '.') && digits && n < 2) {
            ++n;
            digits = 0;
        } else {
            return false;
        }
    }
    if (!digits || parts[0] < 1970 || parts[0] > 2105 || parts[1] < 1 || parts[1] > 12 || parts[2] < 1 || parts[2] > 31)
        return false;
    std::tm tm{};
    tm.tm_year = parts[0] - 1900;
    tm.tm_mon = parts[1] - 1;
    tm.tm_mday = parts[2];
    tm.tm_isdst = -1;
    std::time_t t = std::mktime(&tm);
    // mktime normalizes 2026-02-31 into March; such a date is a typo, not a day.
    if (t == (std::time_t)-1 || tm.tm_mday != parts[2]) return false;
    when = (uint32_t)std::clamp<long long>(t, 0, UINT32_MAX);
    return true;
}

std::string SerializeAutoPlaylist(const AutoPlaylist& a) {
    std::string o = "cordinal-auto 1\nlimit " + std::to_string(a.limit) + " " +
                    kUnitKeys[(int)a.unit] + " " + kPickKeys[(int)a.pick] + (a.ordered ? " 1\n" : " 0\n");
    WriteGroup(o, a.root);
    return o;
}

bool ParseAutoPlaylist(const std::string& text, AutoPlaylist& out) {
    out = AutoPlaylist{};
    std::string_view in(text);
    std::string line;
    if (!NextLine(in, line) || line.rfind("cordinal-auto ", 0) != 0) return false;
    std::vector<RuleGroup*> stack;
    bool sawRoot = false;
    while (NextLine(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        Fields ls(line);
        std::string word = ls.Word();
        if (word == "limit") {
            std::string unit, pick;
            int ordered = 0;
            ls.Number(out.limit, strtoul);
            unit = ls.Word();
            pick = ls.Word();
            ls.Number(ordered, strtol);
            int u = IndexOf(kUnitKeys, unit);
            out.unit = u < 0 ? LimitUnit::Tracks : (LimitUnit)u;
            int p = IndexOf(kPickKeys, pick);
            out.pick = p < 0 ? PickBy::Random : (PickBy)p;
            out.ordered = ordered != 0;
        } else if (word == "group") {
            std::string mode = ls.Word();
            RuleGroup* g;
            if (stack.empty()) {
                if (sawRoot) return false;
                sawRoot = true;
                g = &out.root;
            } else {
                if (stack.size() > kMaxGroupDepth) return false;
                stack.back()->groups.emplace_back();
                g = &stack.back()->groups.back();
            }
            g->all = mode != "any";
            stack.push_back(g);
        } else if (word == "rule") {
            if (stack.empty()) return false;
            std::string field = ls.Word(), op = ls.Word();
            int f = IndexOf(kFieldKeys, field), o = IndexOf(kOpKeys, op);
            if (f < 0 || o < 0) continue;  // a newer version's rule: skip rather than fail
            std::string rest = ls.Rest();
            if (!rest.empty() && rest[0] == ' ') rest.erase(0, 1);
            size_t tab = rest.find('\t');
            Rule r{(RuleField)f, (RuleOp)o, rest.substr(0, tab), tab == std::string::npos ? "" : rest.substr(tab + 1)};
            stack.back()->rules.push_back(std::move(r));
        } else if (word == "end") {
            if (stack.empty()) return false;
            stack.pop_back();
        }
    }
    return sawRoot && stack.empty();
}

bool RuleMatches(const Rule& r, TrackId id) { return Matcher().Match(r, id); }

// Collects the library tracks matching the rules, then applies the pick order and the limit. A
// limit measured in minutes or bytes is filled in pick order until the budget runs out; a track
// that would pass it is left out and the next ones still get their chance.
void EvaluateAutoPlaylist(const AutoPlaylist& a, std::vector<TrackId>& out, uint32_t seed) {
    EvaluateAutoPlaylist(a, g_lib, PlayLog(), out, seed);
}

void EvaluateAutoPlaylist(const AutoPlaylist& a, const Library& library, const std::vector<PlayEvent>& log,
                          std::vector<TrackId>& out, uint32_t seed) {
    out.clear();
    Matcher m(library, log);
    for (TrackId id = 0; id < (TrackId)library.Count(); ++id)
        if (library[id].InLibrary() && m.Match(a.root, id)) out.push_back(id);
    if (!a.limit && !a.ordered) {
        out.shrink_to_fit();
        return;
    }
    // Pick order: the best candidates first (ties broken by id for stable results).
    struct PickOrder {
        uint32_t (*key)(const Track&);
        bool descending;
    };
    static const PickOrder orders[] = {
        {nullptr, false},
        {[](const Track& t) -> uint32_t { return t.playCount; }, true},
        {[](const Track& t) -> uint32_t { return t.playCount; }, false},
        {[](const Track& t) -> uint32_t { return t.rating; }, true},
        {[](const Track& t) -> uint32_t { return t.rating; }, false},
        {[](const Track& t) -> uint32_t { return t.added; }, true},
        {[](const Track& t) -> uint32_t { return t.lastPlayed; }, true},
        {[](const Track& t) -> uint32_t { return t.lastPlayed; }, false},
    };
    static_assert(std::size(orders) == (size_t)PickBy::Count);
    if (a.pick == PickBy::Random) {
        std::mt19937 rng(seed);
        std::shuffle(out.begin(), out.end(), rng);
    } else if (a.pick == PickBy::RecentlyAdded) {
        // Group album tracks by the album's newest added timestamp so Recently added still lists
        // the newest albums first while keeping each album's tracks in ascending disc/track order.
        std::vector<uint32_t> albumAdded(out.size());
        std::vector<uint32_t> slots;
        slots.reserve(out.size());
        for (uint32_t i = 0; i < (uint32_t)out.size(); ++i) {
            const Track& t = library[out[i]];
            albumAdded[i] = t.added;
            if (t.album) slots.push_back(i);
        }
        SortRecords(slots.begin(), slots.end(), [&](uint32_t i, uint32_t j) {
            const Track &tx = library[out[i]], &ty = library[out[j]];
            if (tx.album != ty.album) return tx.album < ty.album;
            const bool hx = tx.albumArtist != 0, hy = ty.albumArtist != 0;
            if (hx != hy) return hx < hy;
            return (hx ? tx.albumArtist : tx.dir) < (hy ? ty.albumArtist : ty.dir);
        });
        for (size_t i = 0; i < slots.size();) {
            const Track& first = library[out[slots[i]]];
            uint32_t newest = first.added;
            size_t j = i + 1;
            while (j < slots.size() && SameAlbum(first, library[out[slots[j]]])) {
                if (library[out[slots[j]]].added > newest) newest = library[out[slots[j]]].added;
                ++j;
            }
            for (size_t k = i; k < j; ++k) albumAdded[slots[k]] = newest;
            i = j;
        }
        std::vector<uint32_t> order(out.size());
        for (uint32_t i = 0; i < (uint32_t)out.size(); ++i) order[i] = i;
        auto cmp = [&](uint32_t i, uint32_t j) {
            if (albumAdded[i] != albumAdded[j]) return albumAdded[i] > albumAdded[j];
            const Track &tx = library[out[i]], &ty = library[out[j]];
            const bool ax = tx.album != 0, ay = ty.album != 0;
            if (ax != ay) return ax > ay;
            if (ax) {
                if (tx.album != ty.album) return tx.album < ty.album;
                const bool hx = tx.albumArtist != 0, hy = ty.albumArtist != 0;
                if (hx != hy) return hx < hy;
                const auto ox = hx ? tx.albumArtist : tx.dir, oy = hy ? ty.albumArtist : ty.dir;
                if (ox != oy) return ox < oy;
                const uint32_t kx = AlbumTrackOrderKey(tx), ky = AlbumTrackOrderKey(ty);
                if (kx != ky) return kx < ky;
            }
            return out[i] < out[j];
        };
        if (a.limit && a.unit == LimitUnit::Tracks && order.size() > a.limit)
            std::partial_sort(order.begin(), order.begin() + (ptrdiff_t)a.limit, order.end(), cmp);
        else
            SortRecords(order.begin(), order.end(), cmp);
        std::vector<TrackId> sorted;
        sorted.reserve(order.size());
        for (uint32_t i : order) sorted.push_back(out[i]);
        out.swap(sorted);
    } else if ((size_t)a.pick < std::size(orders)) {
        const PickOrder& order = orders[(size_t)a.pick];
        auto cmp = [&](TrackId x, TrackId y) {
            auto kx = order.key(library[x]), ky = order.key(library[y]);
            if (kx != ky) return order.descending ? kx > ky : kx < ky;
            return x < y;
        };
        if (a.limit && a.unit == LimitUnit::Tracks && out.size() > a.limit)
            std::partial_sort(out.begin(), out.begin() + (ptrdiff_t)a.limit, out.end(), cmp);
        else
            SortRecords(out.begin(), out.end(), cmp);
    }
    if (a.limit) {
        if (a.unit == LimitUnit::Minutes) {
            // Filling a card, like the byte limits: a track that would pass the budget is skipped so
            // shorter ones later still fill it. Stopping at the first long track left a list empty
            // when the first random pick happened to be an hour long.
            const double budget = a.limit * 60.0;
            double used = 0;
            size_t n = 0;
            for (TrackId id : out) {
                const double duration = library[id].Duration();
                if (used + duration <= budget) {
                    used += duration;
                    out[n++] = id;
                }
            }
            out.resize(n);
        } else if (a.unit != LimitUnit::Tracks) {
            // Filling a card: a big file that doesn't fit is skipped so smaller ones fill the rest.
            const uint64_t budget = (uint64_t)a.limit * (a.unit == LimitUnit::Gigabytes ? 1000000000ull : 1000000ull);
            uint64_t used = 0;
            size_t n = 0;
            for (TrackId id : out)
                if (library[id].fileSize <= budget - used) {
                    used += library[id].fileSize;
                    out[n++] = id;
                }
            out.resize(n);
        } else if (out.size() > a.limit) {
            out.resize(a.limit);
        }
    }
    out.shrink_to_fit();
}

std::vector<std::pair<std::wstring, AutoPlaylist>> DefaultAutoPlaylists() {
    std::vector<std::pair<std::wstring, AutoPlaylist>> r;
    AutoPlaylist favorites;
    favorites.root.rules.push_back({RuleField::Favorite, RuleOp::Equals, "1", ""});
    favorites.pick = PickBy::RecentlyAdded;
    r.emplace_back(L"Favorites", favorites);
    AutoPlaylist added;
    added.root.rules.push_back({RuleField::DateAdded, RuleOp::InLastDays, "30", ""});
    added.pick = PickBy::RecentlyAdded;
    added.ordered = true;
    r.emplace_back(L"Recently added", added);
    AutoPlaylist played;
    played.root.rules.push_back({RuleField::LastPlayed, RuleOp::InLastDays, "14", ""});
    played.pick = PickBy::RecentlyPlayed;
    played.ordered = true;
    r.emplace_back(L"Recently played", played);
    AutoPlaylist top;
    top.root.rules.push_back({RuleField::PlayCount, RuleOp::AtLeast, "1", ""});
    top.limit = 25;
    top.pick = PickBy::MostPlayed;
    top.ordered = true;
    r.emplace_back(L"Top 25 most played", top);
    AutoPlaylist rated;
    rated.root.rules.push_back({RuleField::Rating, RuleOp::AtLeast, "4", ""});
    rated.pick = PickBy::HighestRated;
    rated.ordered = true;
    r.emplace_back(L"Top rated", rated);
    return r;
}

const wchar_t* MixName(MixPreset mix) {
    switch (mix) {
    case MixPreset::Favorites: return L"Favorites";
    case MixPreset::OnRepeat: return L"On Repeat";
    case MixPreset::Forgotten: return L"Forgotten Favorites";
    case MixPreset::RecentlyAdded: return L"Recently Added";
    case MixPreset::LikeThis: return L"Mix like this song";
    case MixPreset::Count: break;
    }
    return L"";
}

bool MixNeedsSeed(MixPreset mix) { return mix == MixPreset::LikeThis; }

std::string MixRules(MixPreset mix, std::string_view genre, uint16_t bpm) {
    AutoPlaylist a;
    switch (mix) {
    case MixPreset::Favorites:
        // The heart is the rule: newest additions first, like Spotify's Liked Songs.
        a.root.rules.push_back({RuleField::Favorite, RuleOp::Equals, "1", ""});
        a.pick = PickBy::RecentlyAdded;
        a.ordered = true;
        break;
    case MixPreset::OnRepeat:
        // Played lately, most played first: what a listener keeps coming back to this month.
        a.root.rules.push_back({RuleField::Plays30, RuleOp::AtLeast, "1", ""});
        a.pick = PickBy::MostPlayed;
        a.limit = 50;
        a.ordered = true;
        break;
    case MixPreset::Forgotten:
        // A heart or a high rating, and nothing heard in three months.
        {
            RuleGroup liked;
            liked.all = false;
            liked.rules.push_back({RuleField::Favorite, RuleOp::Equals, "1", ""});
            liked.rules.push_back({RuleField::Rating, RuleOp::AtLeast, "4", ""});
            a.root.groups.push_back(std::move(liked));
        }
        a.root.rules.push_back({RuleField::LastPlayed, RuleOp::NotInLastDays, "90", ""});
        a.pick = PickBy::MostPlayed;
        a.limit = 50;
        a.ordered = true;
        break;
    case MixPreset::RecentlyAdded:
        a.root.rules.push_back({RuleField::DateAdded, RuleOp::InLastDays, "30", ""});
        a.pick = PickBy::RecentlyAdded;
        a.limit = 100;
        a.ordered = true;
        break;
    case MixPreset::LikeThis: {
        // Same genre, or a tempo within a sixth either way: enough like it to follow it, wide
        // enough to surprise. With only one of the two tags, that one carries the mix.
        if (!genre.empty()) a.root.rules.push_back({RuleField::Genre, RuleOp::Is, std::string(genre), ""});
        if (bpm) {
            const int low = std::max(1, (int)std::lround(bpm * 0.85)), high = std::max(low, (int)std::lround(bpm * 1.15));
            a.root.rules.push_back({RuleField::Bpm, RuleOp::Between, std::to_string(low), std::to_string(high)});
        }
        if (a.root.rules.empty()) return {};
        a.root.all = false;
        a.pick = PickBy::Random;
        a.limit = 50;
        break;
    }
    case MixPreset::Count: return {};
    }
    return SerializeAutoPlaylist(a);
}
