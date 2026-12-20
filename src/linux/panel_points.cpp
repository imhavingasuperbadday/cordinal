// The Points window (View > Games and stats > cordinal points, or a click on the chip) and Your year in
// music on Linux, as the Windows build's app_points.cpp and app_review.cpp. The rules and the ledger are
// points.cpp and playlog.cpp; these only show them.
#include "panels_internal.h"

#include "playlog.h"
#include "points.h"
#include "tags.h"

#include <cmath>
#include <ctime>

namespace lx::panel {
namespace {

struct PointsPanel {
    bool rules = false;  // showing "How points work"
    Rect panel, rulesLink, chart, close;
    int hoverDay = -1;   // index into the chart's days
} g_points;

std::string AgoText(uint32_t t, uint32_t now) {
    uint32_t s = now > t ? now - t : 0;
    if (s < 60) return "just now";
    if (s < 3600) return std::to_string(s / 60) + " min ago";
    if (s < 86400) return std::to_string(s / 3600) + " h ago";
    uint32_t days = s / 86400;
    return std::to_string(days) + (days == 1 ? " day ago" : " days ago");
}

// "Mar 4" for a local day number (days since 1970).
std::string DayText(int64_t day, const char* format = "%b %e") {
    time_t noon = (time_t)(day * 86400 + 43200);
    tm local{};
    gmtime_r(&noon, &local);  // the day is already local: its calendar date is read as is
    char buf[64];
    strftime(buf, sizeof(buf), format, &local);
    return buf;
}

// One recent-event line: the kind, plus the track (or album for album events) it was about.
std::wstring PointsEventText(const PointsEvent& e) {
    std::wstring what = PointsKindName(e.kind);
    if (e.id != UINT32_MAX && e.id < g_lib.Count()) {
        const Track& t = g_lib[e.id];
        std::wstring name = t.title ? g_lib.Str(t.title) : g_lib.Str(t.file);
        if (e.kind == PointsKind::AlbumRun || e.kind == PointsKind::FullAlbum || e.kind == PointsKind::NewAlbum)
            name = t.album ? g_lib.Str(t.album) : name;
        if (!name.empty()) what += L"  \x00B7  " + name;
    }
    return what;
}

// The "How points work" text; keep it in sync with the rules in points.cpp and app_points.cpp.
const char* const kPointsRules =
    "Listening: 2 points for every minute you actually listen (seeking doesn't count).\n"
    "Plays: 5 points for a play, more each time you come back to a song: the 16th play of a song is worth 21, "
    "the 100th 31. After ten plays of one song in a day, its play points are halved for the rest of the day.\n"
    "Discovery: +10 the first time a song counts as played.  Rediscovery: +15 for a song you hadn't played in a year.\n"
    "Milestones: +20 at a song's 10th play, +50 at 25, +100 at 50, +250 at 100, +500 at 250, +1,000 at 500, "
    "+2,500 at every 1,000.\n"
    "Album runs: four or more songs of one album in order, +30 and +5 per song after that; a whole album +50 more.\n"
    "Collecting: +2 for each song added to the library, +20 for each album new to it.\n"
    "Streak: a day with 10 minutes of listening keeps the streak going; each day adds 5% to listening and play "
    "points, up to +50%.\n\n"
    "Points are never taken away. Skips still earn their listening minutes. The games don't earn points.";

void FillBar(Rect r, uint32_t color) {
    if (r.w <= 0 || r.h <= 0) return;
    Fill(r, color);
}

void DrawPointsPanel(const Palette& p) {
    Rect panel = g_points.panel = DrawFrame(p, S(520), S(640), "cordinal points");
    const float pad = S(24), x0 = panel.x + pad, w = panel.w - 2 * pad;
    const uint32_t now = UnixNow();
    PointsLevelInfo l = CurrentPointsLevel();
    float y = panel.y + S(52);
    // Hero: the total, then the rank.
    std::string total = Utf8(GroupedNumber(l.total));
    float tw = DrawText(Font::Title, total, x0, y, p.text);
    DrawText(Font::Normal, "points", x0 + tw + S(8), y + S(6), p.sub);
    DrawText(Font::Bold, Utf8(PointsRank(l.level)), x0, y, p.accent, w, 2);
    DrawText(Font::Normal, "Level " + Utf8(GroupedNumber(l.level)), x0, y + S(22), p.sub, w, 2);
    y += S(52);
    // Progress to the next level.
    Rect track{x0, y, w, S(8)};
    Fill(track, p.surface2);
    double frac = l.next > l.start ? (double)(l.total - l.start) / (double)(l.next - l.start) : 0;
    FillBar({track.x, track.y, std::floor(track.w * (float)std::clamp(frac, 0.0, 1.0)), track.h}, p.accent);
    y += S(14);
    int nextRank = PointsNextRankLevel(l.level);
    DrawText(Font::Normal, Utf8(GroupedNumber(l.next - l.total) + L" to level " + GroupedNumber(l.level + 1)), x0, y, p.sub, w);
    DrawText(Font::Normal, nextRank ? Utf8(std::wstring(PointsRank(nextRank)) + L" at level " + std::to_wstring(nextRank)) : "The highest rank",
             x0, y, p.sub, w, 2);
    y += S(30);
    // Streak.
    int streak = PointsStreak(now);
    char streakText[160];
    if (streak > 0) snprintf(streakText, sizeof(streakText), "%d-day streak  \xC2\xB7  listening and plays earn \xC3\x97%.2f", streak, PointsMultiplier(now));
    else snprintf(streakText, sizeof(streakText), "No streak yet: 10 minutes of music a day starts one.");
    DrawText(Font::Bold, streakText, x0, y, p.text, w);
    y += S(34);

    const float bottom = panel.B() - S(46);
    if (g_points.rules) {
        DrawText(Font::Title, "How points work", x0, y, p.text);
        y += S(34);
        for (const std::string& line : Wrap(Font::Normal, kPointsRules, w)) {
            if (y + LineHeight(Font::Normal) > bottom) break;
            DrawText(Font::Normal, line, x0, y, p.text, w);
            y += LineHeight(Font::Normal);
        }
    } else {
        // The last 30 days, one bar per day; the best day is labeled, the rest on hover.
        DrawText(Font::Bold, "Last 30 days", x0, y, p.text);
        y += S(26);
        const int64_t today = LocalDay(now);
        uint64_t days[30] = {};
        for (auto& [day, centi] : PointsByDay())
            if ((int64_t)day <= today && today - (int64_t)day < 30) days[29 - (today - (int64_t)day)] = centi / 100;
        uint64_t maxv = std::max<uint64_t>(1, *std::max_element(std::begin(days), std::end(days)));
        const float chartH = S(90);
        g_points.chart = {x0, y, w, chartH};
        const float slot = std::floor(w / 30);
        int best = (int)(std::max_element(std::begin(days), std::end(days)) - days);
        Fill({x0, y + chartH, slot * 30, 1}, p.border);  // baseline
        for (int i = 0; i < 30; ++i) {
            float h = std::floor(chartH * (float)days[i] / (float)maxv);
            if (days[i] && h < S(2)) h = S(2);
            FillBar({x0 + i * slot + S(1), y + chartH - h, slot - S(2), h}, i == g_points.hoverDay ? p.accent2 : p.accent);
        }
        int label = g_points.hoverDay >= 0 ? g_points.hoverDay : days[best] ? best : -1;
        if (label >= 0) {
            std::string t = DayText(today - (29 - label)) + ": " + Utf8(GroupedNumber(days[label]));
            float lw = TextWidth(Font::Normal, t), cx = x0 + label * slot + slot / 2;
            DrawText(Font::Normal, t, std::clamp(cx - lw / 2, x0, x0 + w - lw), y + chartH + S(4), p.text);
        }
        y += chartH + S(34);
        DrawText(Font::Bold, "Recent", x0, y, p.text);
        y += S(26);
        const auto& recent = PointsRecent();
        const float rowH = S(22);
        for (auto it = recent.rbegin(); it != recent.rend() && y + rowH < bottom; ++it, y += rowH) {
            Rect row{x0, y, w, rowH};
            DrawText(Font::Bold, "+" + Utf8(GroupedNumber(std::max<uint64_t>(1, it->centi / 100))), x0, TextY(row, Font::Bold), p.accent, S(56), 2);
            std::string when = AgoText(it->time, now);
            float ww = TextWidth(Font::Normal, when);
            DrawText(Font::Normal, Utf8(PointsEventText(*it)), x0 + S(68), TextY(row), p.text, w - S(68) - ww - S(12));
            DrawText(Font::Normal, when, x0, TextY(row), p.sub, w, 2);
        }
        if (recent.empty()) DrawText(Font::Normal, "Play something: points arrive when a song ends.", x0, y, p.sub, w);
    }
    const float by = panel.B() - S(16) - S(28);
    std::string link = g_points.rules ? "\xE2\x86\x90 Back" : "How points work";
    g_points.rulesLink = {x0, by, TextWidth(Font::Normal, link) + S(8), S(28)};
    DrawText(Font::Normal, link, x0, TextY(g_points.rulesLink), g_points.rulesLink.In(g_mx, g_my) ? p.accent2 : p.accent);
    g_points.close = {panel.R() - S(16) - S(90), by, S(90), S(28)};
    DrawButton(g_points.close, "Close", p, true);
}

void PointsMouseDown(float x, float y) {
    if (!g_points.panel.In(x, y) || g_points.close.In(x, y)) return ClosePanel();
    if (g_points.rulesLink.In(x, y)) g_points.rules = !g_points.rules;
}

void PointsMouseMove(float x, float y) {
    int hover = -1;
    if (!g_points.rules && g_points.chart.In(x, y))
        hover = std::clamp((int)((x - g_points.chart.x) * 30 / std::max(1.0f, g_points.chart.w)), 0, 29);
    g_points.hoverDay = hover;
}

// Listening history (View > Listening history, Playback > Play history, View > Games and stats >
// Year in review): unified Overview (totals, listening stream, favorites, habits, on this day) and
// Recent plays timeline, with one-click Import and Lean back.
struct ReviewRecentRow {
    bool isDate = false;
    TrackId track = kNone;
    std::string primary, secondary, rightText;
};

struct ReviewPanel {
    int tab = 0;   // 0 = Overview, 1 = Recent plays
    int year = 0;  // 0 = all time
    PeriodStats stats;
    HistoryStream stream;
    std::vector<OnThisDayYear> onThisDay;
    std::vector<ReviewRecentRow> recent;
    float scroll = 0;
    Rect panel, tabOverview, tabRecent, importLink, leanLink, prev, next, allTime, listRect, close;
    std::vector<std::pair<Rect, std::string>> tips;  // hover readouts for bars & rows
    std::vector<std::pair<Rect, int>> yearLinks;     // clickable bars/rows that jump to a year
    std::vector<std::pair<Rect, TrackId>> playLinks; // clickable top songs & recent plays
    int hoverTip = -1;
} g_review;

int CurrentYear() {
    time_t now = time(nullptr);
    tm local{};
    localtime_r(&now, &local);
    return local.tm_year + 1900;
}

// Unix time of local midnight on January 1st of `year`.
uint32_t YearStart(int year) {
    tm local{};
    local.tm_year = year - 1900;
    local.tm_mday = 1;
    local.tm_isdst = -1;
    time_t t = mktime(&local);
    return t > 0 ? (uint32_t)t : 0;
}

// The year of the oldest play-log entry (the log is chronological).
int FirstYear() {
    const auto& log = PlayLog();
    if (log.empty()) return CurrentYear();
    time_t t = log.front().time;
    tm local{};
    localtime_r(&t, &local);
    return local.tm_year + 1900;
}

std::string ReviewLocalFmt(uint32_t unixTime, const char* fmt) {
    time_t t = (time_t)unixTime;
    tm local{};
    localtime_r(&t, &local);
    char buf[96] = "";
    strftime(buf, sizeof(buf), fmt, &local);
    return buf;
}

void ReviewRecompute() {
    uint32_t from = g_review.year ? YearStart(g_review.year) : 0, to = g_review.year ? YearStart(g_review.year + 1) : UINT32_MAX;
    g_review.stats = ComputeStats(from, to, 5);
    g_review.stream = ComputeHistoryStream(g_review.year);
    g_review.onThisDay = ComputeOnThisDay(UnixNow(), 4);
    g_review.recent.clear();
    const auto& log = PlayLog();
    std::string day;
    size_t count = 0;
    for (size_t i = log.size(); i-- > 0 && count < 400;) {
        const PlayEvent& e = log[i];
        if (!(e.flags & PlayEvent::kCounted) || e.id >= g_lib.Count()) continue;
        std::string d = ReviewLocalFmt(e.time, "%A, %B %e, %Y");
        if (d != day) g_review.recent.push_back({true, kNone, day = d, {}, {}});
        const Track& t = g_lib[e.id];
        std::string title = Utf8(t.title ? g_lib.Str(t.title) : g_lib.Str(t.file));
        std::string sub;
        StringPool::Handle artist = t.artist ? t.artist : t.albumArtist;
        if (artist) sub = Utf8(g_lib.Str(artist));
        if (t.album) {
            if (!sub.empty()) sub += "  \xE2\x80\x94  ";
            sub += Utf8(g_lib.Str(t.album));
        }
        std::string right = ReviewLocalFmt(e.time, "%H:%M");
        if (t.playCount > 1) right += "  \xC2\xB7  " + std::to_string(t.playCount) + " plays";
        g_review.recent.push_back({false, e.id, std::move(title), std::move(sub), std::move(right)});
        ++count;
    }
}

std::string HoursText(uint64_t seconds) {
    uint64_t minutes = seconds / 60;
    if (minutes < 120) return Utf8(GroupedNumber(minutes)) + " min";
    return Utf8(GroupedNumber(minutes / 60)) + " h " + std::to_string(minutes % 60) + " min";
}

std::string ReviewTrackName(TrackId id) {
    if (id >= g_lib.Count()) return {};
    const Track& t = g_lib[id];
    std::wstring s = t.title ? g_lib.Str(t.title) : g_lib.Str(t.file);
    StringPool::Handle artist = t.artist ? t.artist : t.albumArtist;
    if (artist) s += L" \x2014 " + g_lib.Str(artist);
    return Utf8(s);
}

Rgb ReviewMixRgb(Rgb a, Rgb b, double t) {
    auto ch = [&](int shift) {
        int va = (int)((a >> shift) & 0xFF), vb = (int)((b >> shift) & 0xFF);
        return (Rgb)std::clamp((int)std::lround(va + (vb - va) * t), 0, 255) << shift;
    };
    return ch(16) | ch(8) | ch(0);
}

Rgb ReviewCohortRgb(size_t idx, size_t count, bool singleYear, const Palette& p) {
    if (singleYear) return idx == 0 ? ReviewMixRgb(p.sub, p.accent, 0.35) : p.accent;
    const Rgb ramp[6] = {ReviewMixRgb(p.sub, p.surface2, 0.25), p.sub, p.ok, p.amber, p.accent, p.accent2};
    size_t offset = count < 6 ? 6 - count : 0;
    return ramp[std::min<size_t>(5, offset + idx)];
}

// Monthly listening stream layered by artist discovery year (square-root scaled so quieter eras stay legible).
float ReviewStream(float x, float y, float width, const Palette& p) {
    const auto& st = g_review.stream;
    if (st.months.empty() || !st.maxMonthPlays) return y;
    const bool singleYear = g_review.year != 0;
    DrawText(Font::Bold, singleYear ? "Listening by month" : "Listening stream (by year artist was first heard)", x, y, p.text);

    float lx = x + width;
    for (int i = (int)st.cohorts.size() - 1; i >= 0; --i) {
        std::string label;
        if (singleYear) label = i == 0 ? "Returning" : "New in " + std::to_string(g_review.year);
        else label = (i == 0 && st.collapsedOldest ? "\xE2\x89\xA4" : "") + std::to_string(st.cohorts[(size_t)i]);
        float tw = TextWidth(Font::Normal, label);
        lx -= tw;
        DrawText(Font::Normal, label, lx, y + S(1), p.sub);
        lx -= S(12);
        Fill({lx, y + S(5), S(8), S(8)}, ReviewCohortRgb((size_t)i, st.cohorts.size(), singleYear, p));
        lx -= S(10);
    }
    y += S(24);

    static const char* const months[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                           "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    const float h = S(68);
    const size_t n = st.months.size();
    const double maxRoot = std::sqrt((double)std::max<uint32_t>(1, st.maxMonthPlays));
    Fill({x, y + h, width, 1}, p.border);
    float lastYearLabelX = -1000.0f;
    for (size_t i = 0; i < n; ++i) {
        const auto& m = st.months[i];
        float bx0 = std::floor(x + width * (float)i / (float)n);
        float bx1 = std::floor(x + width * (float)(i + 1) / (float)n);
        float gap = (bx1 - bx0) >= S(6) ? S(1) : 0.0f;
        float draw0 = bx0 + gap, drawW = std::max(1.0f, bx1 - gap - draw0);
        int tipIdx = (int)g_review.tips.size();
        bool hovered = tipIdx == g_review.hoverTip;
        if (m.total) {
            float totalH = std::max(S(3), std::floor(h * (float)(std::sqrt((double)m.total) / maxRoot)));
            float curBottom = y + h;
            uint32_t accum = 0;
            for (size_t c = 0; c < m.byCohort.size(); ++c) {
                if (!m.byCohort[c]) continue;
                accum += m.byCohort[c];
                float nextTop = y + h - std::floor(totalH * (float)accum / (float)m.total);
                if (nextTop < curBottom) {
                    Rgb col = ReviewCohortRgb(c, st.cohorts.size(), singleYear, p);
                    if (hovered) col = ReviewMixRgb(col, p.text, 0.25);
                    Fill({draw0, nextTop, drawW, curBottom - nextTop}, col);
                    curBottom = nextTop;
                }
            }
        }
        Rect hit{bx0, y, std::max(1.0f, bx1 - bx0), h};
        std::string tip = std::string(months[std::clamp(m.month - 1, 0, 11)]) + " " + std::to_string(m.year) + ": " +
                          Utf8(GroupedNumber(m.total)) + (m.total == 1 ? " play" : " plays");
        if (m.newArtistPlays) tip += " (" + Utf8(GroupedNumber(m.newArtistPlays)) + " new)";
        if (m.topArtist) tip += " \xC2\xB7 Top: " + Utf8(g_lib.Str(m.topArtist));
        if (!singleYear) tip += " (click for " + std::to_string(m.year) + ")";
        g_review.tips.push_back({hit, std::move(tip)});
        if (!singleYear && m.total) g_review.yearLinks.push_back({hit, m.year});

        if (singleYear) {
            DrawText(Font::Normal, months[i], bx0 - S(4), y + h + S(3), p.sub, (bx1 - bx0) + S(8), 1);
        } else if ((i == 0 || m.month == 1) && bx0 - lastYearLabelX >= S(36)) {
            DrawText(Font::Normal, std::to_string(m.year), bx0, y + h + S(3), p.sub);
            lastYearLabelX = bx0;
        }
    }
    return y + h + S(28);
}

// A ranked list: name, then a thin bar for plays with the count and personal history note after it.
float ReviewTop(float x, float y, float width, const char* heading, const std::vector<TopEntry>& entries, bool tracks, const Palette& p) {
    DrawText(Font::Bold, heading, x, y, p.text);
    y += S(24);
    if (entries.empty()) {
        DrawText(Font::Normal, "Nothing yet", x, y, p.sub);
        return y + S(28);
    }
    uint32_t maxPlays = std::max<uint32_t>(1, entries[0].plays);
    for (size_t i = 0; i < entries.size(); ++i) {
        const TopEntry& e = entries[i];
        std::string name = tracks ? ReviewTrackName(e.track) : Utf8(g_lib.Str(e.key));
        if (name.empty()) name = "(unknown)";
        DrawText(Font::Normal, std::to_string(i + 1), x, y, p.sub);
        DrawText(Font::Normal, name, x + S(18), y, p.text, width - S(18));
        std::string count = Utf8(GroupedNumber(e.plays));
        if (!tracks && e.firstYear) {
            if (g_review.year && e.firstYear == g_review.year) count += " \xC2\xB7 new";
            else count += " \xC2\xB7 since " + std::to_string(e.firstYear);
        }
        float cw = TextWidth(Font::Normal, count), barMax = std::max(S(16), width - S(18) - cw - S(8));
        float bw = std::max(S(3), std::floor(barMax * e.plays / maxPlays));
        int tipIdx = (int)g_review.tips.size();
        Fill({x + S(18), y + S(21), bw, S(4)}, tipIdx == g_review.hoverTip ? p.accent2 : p.accent);
        DrawText(Font::Normal, count, x + S(18) + bw + S(6), y + S(15), p.sub, std::max(0.0f, width - S(18) - bw - S(6)));
        std::string tip = name + ": " + Utf8(GroupedNumber(e.plays)) + (e.plays == 1 ? " play" : " plays") + " (" +
                          HoursText(e.seconds) + ")";
        if (e.firstYear) {
            tip += " \xC2\xB7 First heard " + std::to_string(e.firstYear);
            if (e.peakYear && e.peakYear != e.firstYear) tip += ", peak " + std::to_string(e.peakYear);
        }
        g_review.tips.push_back({{x, y, width, S(32)}, std::move(tip)});
        if (tracks && e.track < g_lib.Count()) g_review.playLinks.push_back({{x, y, width, S(32)}, e.track});
        y += S(34);
    }
    return y + S(6);
}

// Vertical bars for a habit (hours or weekdays): magnitude in one hue, the peak labeled.
float ReviewHabit(float x, float y, float width, const char* heading, const uint32_t* values, int count, const char* const* labels,
                  int labelEvery, const Palette& p) {
    DrawText(Font::Bold, heading, x, y, p.text);
    y += S(26);
    const float h = S(64), slot = std::floor(width / count);
    uint32_t maxv = std::max<uint32_t>(1, *std::max_element(values, values + count));
    int peak = (int)(std::max_element(values, values + count) - values);
    Fill({x, y + h, slot * count, 1}, p.border);
    for (int i = 0; i < count; ++i) {
        float bh = std::floor(h * values[i] / maxv);
        if (values[i] && bh < S(2)) bh = S(2);
        int tipIndex = (int)g_review.tips.size();
        Fill({x + i * slot + S(1), y + h - bh, slot - S(2), bh}, tipIndex == g_review.hoverTip ? p.accent2 : p.accent);
        g_review.tips.push_back({{x + i * slot, y, slot, h}, std::string(labels[i]) + ": " + Utf8(GroupedNumber(values[i])) + " plays"});
        if (i % labelEvery == 0) DrawText(Font::Normal, labels[i], x + i * slot - S(10), y + h + S(3), p.sub, slot + S(20), 1);
    }
    if (values[peak] && g_review.hoverTip < 0)
        DrawText(Font::Normal, std::string("Most: ") + labels[peak], x, y - S(22), p.sub, slot * count, 2);
    return y + h + S(30);
}

void DrawReview(const Palette& p) {
    Rect panel = g_review.panel = DrawFrame(p, OutputRect().w, OutputRect().h, "Listening history");
    g_review.tips.clear();
    g_review.yearLinks.clear();
    g_review.playLinks.clear();
    g_review.prev = g_review.next = g_review.allTime = g_review.listRect = {};
    const float pad = S(24), x0 = panel.x + pad, w = panel.w - 2 * pad;
    const PeriodStats& s = g_review.stats;
    float y = panel.y + S(48);

    std::string heading = g_review.tab == 1 ? "Listening history"
                        : (g_review.year ? std::to_string(g_review.year) + " in music" : "Listening history");
    DrawText(Font::Title, heading, x0, y, p.text);

    float tx = x0 + TextWidth(Font::Title, heading) + S(20);
    auto tabBtn = [&](const char* label, Rect& r, bool active) {
        Font f = active ? Font::Bold : Font::Normal;
        float tw = TextWidth(f, label) + S(18);
        r = {tx, y + S(3), tw, S(24)};
        Fill(r, active ? p.accent : p.surface2);
        DrawText(f, label, r.x, TextY(r, f), active ? TextOn(p.accent) : p.text, r.w, 1);
        tx += tw + S(8);
    };
    tabBtn("Overview", g_review.tabOverview, g_review.tab == 0);
    tabBtn("Recent plays", g_review.tabRecent, g_review.tab == 1);

    float ax = x0 + w;
    auto link = [&](const char* text, Rect& r, bool enabled, float rowY) {
        float lw = TextWidth(Font::Normal, text);
        r = enabled ? Rect{ax - lw, rowY, lw, S(20)} : Rect{};
        DrawText(Font::Normal, text, ax - lw, rowY, enabled ? (r.In(g_mx, g_my) ? p.accent2 : p.accent) : p.faint);
        ax -= lw + S(16);
    };
    g_review.leanLink = {};
    link("Import history...", g_review.importLink, true, y + S(6));
    y += S(40);

    const float by = panel.B() - S(16) - S(28);
    g_review.close = {panel.R() - S(16) - S(90), by, S(90), S(28)};
    DrawButton(g_review.close, "Close", p, true);

    if (g_review.tab == 0) {
        ax = x0 + w;
        link("All time", g_review.allTime, g_review.year != 0, y);
        link("Next \xE2\x80\xBA", g_review.next, g_review.year && g_review.year < CurrentYear(), y);
        link("\xE2\x80\xB9 Previous", g_review.prev, g_review.year == 0 || g_review.year > FirstYear(), y);
        DrawText(Font::Normal, g_review.year ? ("Showing " + std::to_string(g_review.year)) : "All time", x0, y, p.sub);
        y += S(24);
    }

    if (PlayLog().empty()) {
        for (const std::string& line : Wrap(Font::Normal,
                                            "cordinal records every finished listen and skip here. Play something, or click Import history... "
                                            "to bring in Spotify streaming history, iTunes, MusicBee, or cordinal history.csv.",
                                            w)) {
            DrawText(Font::Normal, line, x0, y, p.sub, w);
            y += LineHeight(Font::Normal);
        }
        return;
    }

    if (g_review.tab == 1) {
        g_review.listRect = {x0, y, w, std::max(S(120), by - S(12) - y)};
        SDL_Rect clip{(int)g_review.listRect.x, (int)g_review.listRect.y, (int)g_review.listRect.w, (int)g_review.listRect.h};
        SDL_SetRenderClipRect(g.renderer, &clip);
        float rowY = g_review.listRect.y - g_review.scroll;
        for (size_t i = 0; i < g_review.recent.size(); ++i) {
            const auto& r = g_review.recent[i];
            float rh = r.isDate ? S(28) : S(44);
            Rect box{g_review.listRect.x, rowY, g_review.listRect.w, rh};
            rowY += rh;
            if (box.B() < g_review.listRect.y || box.y > g_review.listRect.B()) continue;
            if (r.isDate) {
                DrawText(Font::Bold, r.primary, box.x, box.y + S(6), p.sub, box.w);
                Fill({box.x, box.B() - 1, box.w, 1}, p.border);
                continue;
            }
            bool lit = box.In(g_mx, g_my);
            if (lit) Fill(box, p.surface2);
            float rw = TextWidth(Font::Normal, r.rightText) + S(12);
            DrawText(Font::Bold, r.primary, box.x + S(8), box.y + S(4), lit ? p.accent : p.text, std::max(0.0f, box.w - rw - S(8)));
            DrawText(Font::Normal, r.secondary, box.x + S(8), box.y + S(23), p.sub, std::max(0.0f, box.w - rw - S(8)));
            DrawText(Font::Normal, r.rightText, box.R() - rw, box.y + S(12), p.sub, rw - S(8), 2);
            g_review.playLinks.push_back({box, r.track});
        }
        SDL_SetRenderClipRect(g.renderer, nullptr);
        return;
    }
    // Four stat tiles with accent top stripe.
    struct Tile { std::string value, label; } tiles[] = {
        {HoursText(s.seconds), "listened"},
        {Utf8(GroupedNumber(s.plays)), s.plays == 1 ? "play" : "plays"},
        {Utf8(GroupedNumber(s.distinctTracks)), s.distinctTracks == 1 ? "song" : "different songs"},
        {Utf8(GroupedNumber(s.discoveries)), "heard for the first time"},
    };
    const float tileW = std::floor((w - S(12) * 3) / 4);
    for (int i = 0; i < 4; ++i) {
        Rect tile{x0 + i * (tileW + S(12)), y, tileW, S(76)};
        Fill(tile, p.surface2);
        Frame(tile, p.border);
        Fill({tile.x + S(10), tile.y, tile.w - S(20), S(3)}, p.accent);
        DrawText(Font::Title, tiles[i].value, tile.x + S(12), tile.y + S(14), p.text, tile.w - S(20));
        DrawText(Font::Normal, tiles[i].label, tile.x + S(12), tile.y + S(48), p.sub, tile.w - S(20));
    }
    y += S(90);
    y = ReviewStream(x0, y, w, p);
    // Left: favorites. Right: habits and facts.
    const float colW = std::floor((w - pad) / 2), lx = x0, rx = x0 + colW + pad;
    float ly = ReviewTop(lx, y, colW, "Top songs", s.topTracks, true, p);
    ly = ReviewTop(lx, ly, colW, "Top artists", s.topArtists, false, p);
    ReviewTop(lx, ly, colW, "Top albums", s.topAlbums, false, p);
    static const char* const hours[24] = {"12 am", "1 am", "2 am", "3 am", "4 am", "5 am", "6 am", "7 am", "8 am", "9 am", "10 am", "11 am",
                                          "12 pm", "1 pm", "2 pm", "3 pm", "4 pm", "5 pm", "6 pm", "7 pm", "8 pm", "9 pm", "10 pm", "11 pm"};
    static const char* const days[7] = {"Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"};
    float ry = ReviewHabit(rx, y, colW, "Time of day", s.byHour, 24, hours, 6, p);
    ry = ReviewHabit(rx, ry, colW, "Day of the week", s.byWeekday, 7, days, 1, p);
    if (s.longestStreak)
        DrawText(Font::Normal, "Longest streak: " + Utf8(GroupedNumber(s.longestStreak)) + (s.longestStreak == 1 ? " day" : " days in a row"), rx, ry, p.text, colW);
    ry += S(22);
    if (s.busiestDaySeconds)
        DrawText(Font::Normal, "Busiest day: " + DayText(s.busiestDay, "%A, %B %e, %Y") + " (" + HoursText(s.busiestDaySeconds) + ")", rx, ry, p.text, colW);
    ry += S(28);
    if (!g_review.onThisDay.empty()) {
        DrawText(Font::Bold, "On this day, in earlier years", rx, ry, p.text);
        ry += S(24);
        for (const OnThisDayYear& item : g_review.onThisDay) {
            DrawText(Font::Bold, std::to_string(item.year), rx, ry, p.accent);
            std::string line = Utf8(GroupedNumber(item.plays)) + (item.plays == 1 ? " play" : " plays");
            if (item.topArtist) {
                line += " \xC2\xB7 " + Utf8(g_lib.Str(item.topArtist));
                if (item.topArtistPlays > 1) line += " (" + Utf8(GroupedNumber(item.topArtistPlays)) + ")";
            }
            DrawText(Font::Normal, line, rx + S(44), ry, p.text, colW - S(44));
            if (item.topTrack != UINT32_MAX) {
                DrawText(Font::Normal, ReviewTrackName(item.topTrack), rx + S(44), ry + S(18), p.sub, colW - S(44));
                g_review.yearLinks.push_back({{rx, ry, colW, S(36)}, item.year});
                ry += S(40);
            } else {
                g_review.yearLinks.push_back({{rx, ry, colW, S(20)}, item.year});
                ry += S(22);
            }
        }
    }
    if (g_review.hoverTip >= 0 && g_review.hoverTip < (int)g_review.tips.size()) {
        auto& [r, t] = g_review.tips[g_review.hoverTip];
        float tw = TextWidth(Font::Normal, t) + S(12);
        float maxX = std::max(x0, x0 + w - tw);
        float x = std::clamp(r.x + r.w / 2 - tw / 2, x0, maxX);
        float boxW = std::min(tw, std::max(S(24), w));
        Rect box{x, r.y - S(26), boxW, S(22)};
        Fill(box, p.text);
        DrawText(Font::Normal, t, box.x, TextY(box), p.bg, box.w, 1);
    }
}

float ReviewMaxScroll() {
    float h = 0;
    for (const auto& r : g_review.recent) h += r.isDate ? S(28) : S(44);
    return std::max(0.0f, h - g_review.listRect.h);
}

void ReviewMouseDown(float x, float y) {
    if (!g_review.panel.In(x, y) || g_review.close.In(x, y)) return ClosePanel();
    if (g_review.tabOverview.In(x, y)) { g_review.tab = 0; return; }
    if (g_review.tabRecent.In(x, y)) { g_review.tab = 1; g_review.scroll = 0; return; }
    if (g_review.importLink.In(x, y)) { ClosePanel(); ChooseMigration(3); return; }
    if (g_review.leanLink.In(x, y)) { OpenLeanBack(); return; }
    for (const auto& pl : g_review.playLinks) {
        if (pl.first.In(x, y) && g_lib.Contains(pl.second)) {
            PlayTracks({pl.second}, 0);
            return;
        }
    }
    int year = g_review.year;
    if (g_review.prev.w > 0 && g_review.prev.In(x, y)) year = g_review.year ? g_review.year - 1 : CurrentYear();
    else if (g_review.next.w > 0 && g_review.next.In(x, y)) year = g_review.year + 1;
    else if (g_review.allTime.w > 0 && g_review.allTime.In(x, y)) year = 0;
    else {
        for (const auto& yl : g_review.yearLinks)
            if (yl.first.In(x, y)) { year = yl.second; break; }
    }
    if (year != g_review.year) {
        g_review.year = year;
        ReviewRecompute();
    }
}

void ReviewWheel(float, float, float dy) {
    if (g_review.tab == 1)
        g_review.scroll = std::clamp(g_review.scroll - dy * S(44) * 3, 0.0f, ReviewMaxScroll());
}

void ReviewMouseMove(float x, float y) {
    g_review.hoverTip = -1;
    for (size_t i = 0; i < g_review.tips.size(); ++i)
        if (g_review.tips[i].first.In(x, y)) g_review.hoverTip = (int)i;
}

void ReviewKey(const SDL_KeyboardEvent& e) {
    if (e.key == SDLK_ESCAPE) return ClosePanel();
    if (e.key == SDLK_TAB) { g_review.tab = 1 - g_review.tab; g_review.scroll = 0; return; }
    if (g_review.tab == 1) {
        float maxS = ReviewMaxScroll(), page = std::max(S(88), g_review.listRect.h - S(44));
        if (e.key == SDLK_UP) g_review.scroll = std::max(0.0f, g_review.scroll - S(44));
        else if (e.key == SDLK_DOWN) g_review.scroll = std::min(maxS, g_review.scroll + S(44));
        else if (e.key == SDLK_PAGEUP) g_review.scroll = std::max(0.0f, g_review.scroll - page);
        else if (e.key == SDLK_PAGEDOWN) g_review.scroll = std::min(maxS, g_review.scroll + page);
        else if (e.key == SDLK_HOME) g_review.scroll = 0;
        else if (e.key == SDLK_END) g_review.scroll = maxS;
        return;
    }
    int year = g_review.year;
    if (e.key == SDLK_LEFT) year = g_review.year ? (g_review.year > FirstYear() ? g_review.year - 1 : g_review.year) : CurrentYear();
    else if (e.key == SDLK_RIGHT) year = g_review.year && g_review.year < CurrentYear() ? g_review.year + 1 : g_review.year;
    else if (e.key == SDLK_HOME) year = 0;
    if (year != g_review.year) {
        g_review.year = year;
        ReviewRecompute();
    }
}

// ---------------------------------------------------------------------------
// Lean back (View > Lean back, Ctrl+Shift+F): full-window cover-tinted Now Playing view cycling
// personal listening history facts with seek, transport, heart, 5-star rating, and History jump.
struct LeanPanel {
    TrackId cachedTrack = kNone;
    std::vector<std::string> facts;
    size_t factIndex = 0;
    uint64_t factTick = 0;
    uint64_t active = 0;
    int side = 0;
    Rect drawer, queue, menu, fullLink, searchLink, lyricsLink, btnShufflePlay, coverBox, volBar, btnMute;
    TrackId next = kNone;
    bool quiet = false, fullscreen = false;
    Rect seekBar, btnPrev, btnPlay, btnNext, btnHeart, stars[5], factRect, historyLink, closeLink;
} g_lean;

TrackId LeanTrack() { return g.playing != kNone ? g.playing : g.resumeTrack; }

size_t LeanLibCount() {
    return g.playlists.empty() ? 0 : g.playlists[0].items.size();
}

void PlayFromLibrary() {
    if (g.playing != kNone || g.resumeTrack != kNone) { TogglePause(); return; }
    int pl = -1;
    if (g.active >= 0 && g.active < (int)g.playlists.size() && !g.playlists[g.active].items.empty())
        pl = g.active;
    else if (!g.playlists.empty() && !g.playlists[0].items.empty())
        pl = 0;
    if (pl < 0) return;
    const size_t n = g.playlists[pl].items.size();
    PlayTracks(g.playlists[pl].items, (int)(SDL_GetTicks() % n));
}

void DrawLeanPill(const Rect& r, const char* label, const Palette& p, bool active, bool hot) {
    uint32_t bg = active ? p.accent : (hot ? p.surface2 : p.surface);
    uint32_t bd = active ? p.accent : (hot ? p.accent2 : p.border);
    uint32_t fg = active ? TextOn(p.accent) : (hot ? p.text : p.sub);
    Fill(r, bg);
    Frame(r, bd);
    DrawText(Font::Normal, label, r.x, TextY(r, Font::Normal), fg, r.w, 1);
}

std::string LeanMmSs(double sec) {
    if (sec < 0 || !std::isfinite(sec)) sec = 0;
    uint64_t s = (uint64_t)sec, h = s / 3600, m = (s / 60) % 60, rem = s % 60;
    char buf[32];
    if (h) snprintf(buf, sizeof(buf), "%llu:%02llu:%02llu", (unsigned long long)h, (unsigned long long)m, (unsigned long long)rem);
    else snprintf(buf, sizeof(buf), "%llu:%02llu", (unsigned long long)m, (unsigned long long)rem);
    return buf;
}

std::string LeanBadge(const Track& t) {
    std::string s = Utf8(CodecName(t.codec));
    if (t.sampleRate) {
        char sr[32];
        if (t.sampleRate % 1000 == 0) snprintf(sr, sizeof(sr), "%u kHz", t.sampleRate / 1000);
        else snprintf(sr, sizeof(sr), "%.1f kHz", t.sampleRate / 1000.0);
        if (!s.empty()) s += " \xC2\xB7 ";
        s += sr;
    }
    if (t.bitrate) {
        if (!s.empty()) s += " \xC2\xB7 ";
        s += std::to_string(t.bitrate) + " kbps";
    }
    return s;
}

void RebuildLeanFacts(TrackId id) {
    g_lean.cachedTrack = id;
    g_lean.facts.clear();
    g_lean.factIndex = 0;
    g_lean.factTick = SDL_GetTicks();
    if (id == kNone || !g_lib.Contains(id)) {
        g_lean.facts.push_back("Play a song to see its personal listening history here.");
        return;
    }
    const uint32_t now = UnixNow();
    const Track& t = g_lib[id];
    const HistoryFacts tf = TrackHistoryFacts(id, now);
    if (tf.plays > 0) {
        std::string line = "This song: first heard " + std::to_string(tf.firstYear) + " \xC2\xB7 " +
                           Utf8(GroupedNumber(tf.plays)) + (tf.plays == 1 ? " play" : " plays");
        if (tf.peakYear && tf.peakYear != tf.firstYear) line += " (peak " + std::to_string(tf.peakYear) + ")";
        if (tf.seconds >= 60) line += " \xC2\xB7 " + HoursText(tf.seconds) + " listened";
        g_lean.facts.push_back(std::move(line));
    } else if (t.playCount > 0) {
        g_lean.facts.push_back("This song: " + Utf8(GroupedNumber(t.playCount)) + (t.playCount == 1 ? " play" : " plays"));
    } else {
        g_lean.facts.push_back("First listen \xE2\x80\x94 brand new to your play log");
    }
    StringPool::Handle artist = t.artist ? t.artist : t.albumArtist;
    if (artist) {
        const HistoryFacts af = ArtistHistoryFacts(artist, now);
        if (af.plays > 0) {
            std::string line = Utf8(g_lib.Str(artist)) + ": " + Utf8(GroupedNumber(af.plays)) +
                               (af.plays == 1 ? " play" : " plays") + " since " + std::to_string(af.firstYear);
            if (af.peakYear && af.peakYear != af.firstYear) line += " (peak " + std::to_string(af.peakYear) + ")";
            if (af.seconds >= 60) line += " \xC2\xB7 " + HoursText(af.seconds);
            g_lean.facts.push_back(std::move(line));
        }
    }
    if (t.album) {
        StringPool::Handle aa = t.albumArtist ? t.albumArtist : t.artist;
        const HistoryFacts al = AlbumHistoryFacts(t.album, aa, now);
        if (al.plays > 0) {
            std::string line = Utf8(g_lib.Str(t.album)) + ": " + Utf8(GroupedNumber(al.plays)) +
                               (al.plays == 1 ? " play" : " plays") + " since " + std::to_string(al.firstYear);
            if (al.seconds >= 60) line += " \xC2\xB7 " + HoursText(al.seconds);
            g_lean.facts.push_back(std::move(line));
        }
    }
    g_lean.next = kNone;
}

// The queue editor reads the active layout. Borrow its bounds only while routing the drawer.
struct LeanQueueBounds {
    Rect saved = L.upNext;
    LeanQueueBounds() { L.upNext = g_lean.drawer; }
    ~LeanQueueBounds() { L.upNext = saved; }
};

SDL_Texture* backdrop = nullptr;
TrackId backdropFor = kNone;

void DrawLeanBack(const Palette& p) {
    Rect full = OutputRect();
    Fill(full, p.bg);
    const TrackId id = LeanTrack();
    if (id != g_lean.cachedTrack || g_lean.facts.empty()) RebuildLeanFacts(id);
    TrackId next = FollowUpNext();
    if (next == kNone && !g.queue.empty()) next = g.queue.front();
    if (next == kNone && g.playing != kNone && !g.queuePicks) {
        auto up = UpcomingTracks();
        if (!up.empty()) next = up.front();
    }
    if (!g_lib.Contains(next)) next = kNone;
    if (next != g_lean.next) {
        if (g_lean.next != kNone) g_lean.facts.pop_back();
        if (next != kNone) g_lean.facts.push_back("Up next: " + ReviewTrackName(next));
        g_lean.next = next;
    }
    const uint64_t ticks = SDL_GetTicks();
    if (g_lean.facts.size() > 1 && ticks - g_lean.factTick >= 12000) {
        g_lean.factIndex = (g_lean.factIndex + 1) % g_lean.facts.size();
        g_lean.factTick = ticks;
    }
    if (g_lean.side) {
        float width = std::min(S(ui::kPanelWidth), std::floor(full.w / 2));
        full.w -= width;
        g_lean.drawer = {full.w, 0, width, full.h};
        if (g_lean.side == kQueuePanel) {
            LeanQueueBounds bounds;
            DrawUpNext(p);
        } else DrawLyrics(g_lean.drawer, p, g_mx, g_my);
    }
    const bool cover = g_cover && id != kNone && g_coverFor == id;
    if (cover && backdropFor != id && CoverPixels() && g_coverWidth && g_coverHeight) {
        // A small grid of average colours, linearly interpolated by SDL.
        constexpr int n = 10;
        uint32_t grid[n * n];
        for (int y = 0; y < n; ++y) for (int x = 0; x < n; ++x) {
            unsigned r = 0, green = 0, b = 0;
            for (int i = 0; i < 16; ++i) {
                int sx = (4 * x + i % 4) * g_coverWidth / (4 * n);
                int sy = (4 * y + i / 4) * g_coverHeight / (4 * n);
                uint32_t c = CoverPixels()[sy * g_coverWidth + sx];
                r += (c >> 16) & 255;
                green += (c >> 8) & 255;
                b += c & 255;
            }
            grid[y * n + x] = (r / 16 << 16) | (green / 16 << 8) | b / 16;
        }
        if (!backdrop) backdrop = SDL_CreateTexture(g.renderer, SDL_PIXELFORMAT_XRGB8888, SDL_TEXTUREACCESS_STATIC, n, n);
        if (backdrop && SDL_UpdateTexture(backdrop, nullptr, grid, n * sizeof(uint32_t))) {
            SDL_SetTextureScaleMode(backdrop, SDL_SCALEMODE_LINEAR);
            backdropFor = id;
        }
    }
    if (cover && backdropFor == id) {
        SDL_FRect dst{0, 0, full.w, full.h};
        SDL_RenderTexture(g.renderer, backdrop, nullptr, &dst);
        Fill(full, p.bg, p.dark ? 170 : 200);
    }
    g_lean.seekBar = g_lean.volBar = g_lean.btnMute = g_lean.btnPrev = g_lean.btnPlay = g_lean.btnNext = g_lean.btnHeart =
        g_lean.factRect = g_lean.btnShufflePlay = g_lean.coverBox = g_lean.queue =
            g_lean.menu = g_lean.fullLink = g_lean.searchLink = g_lean.lyricsLink =
                g_lean.historyLink = g_lean.closeLink = {};
    for (Rect& s : g_lean.stars) s = {};
    const auto layout = ui::ListeningLayout((int)(full.w / g.scale), (int)(full.h / g.scale));
    const float pad = S(18), cx = S(layout.center);
    g_lean.quiet = id != kNone && !g_lean.side && ticks - g_lean.active >= ui::kLeanIdleMs;
    const float pillH = std::max(S(28), LineHeight(Font::Normal) + S(10));
    float rx = full.w - pad;
    auto topLink = [&](const char* label, Rect& out, bool active = false) {
        float lw = TextWidth(Font::Normal, label) + S(20);
        out = {rx - lw, S(14), lw, pillH};
        DrawLeanPill(out, label, p, active, out.In(g_mx, g_my));
        rx -= lw + S(8);
    };
    if (!g_lean.quiet || id == kNone) {
        topLink("Back", g_lean.closeLink);
        if (full.w > S(640)) topLink(g_lean.fullscreen ? "Exit fullscreen" : "Fullscreen", g_lean.fullLink, g_lean.fullscreen);
        topLink("History", g_lean.historyLink);
        topLink("Lyrics", g_lean.lyricsLink, g_lean.side == kLyrics);
        topLink("Up next", g_lean.queue, g_lean.side == kQueuePanel);
        topLink("Search", g_lean.searchLink);
        topLink("Menu", g_lean.menu);
    }
    if (id == kNone) {
        const size_t libCount = LeanLibCount();
        const float emb = S(96), actH = std::max(S(38), LineHeight(Font::Normal) + S(16));
        const float titleH = LineHeight(Font::Title) + S(8), subH = LineHeight(Font::Bold) + S(6);
        const float totalH = emb + S(20) + titleH + S(4) + subH + S(22) + actH;
        const float mid = full.w / 2;
        float ey = std::max(S(14) + pillH + S(20), (full.h - totalH) / 2);
        Rect box{mid - emb / 2, ey, emb, emb};
        Fill(box, p.surface2);
        Frame(box, p.border);
        DrawText(Font::Title, "\xE2\x99\xAB", box.x, TextY(box, Font::Title), p.accent, box.w, 1);
        ey += emb + S(20);
        DrawText(Font::Title, libCount ? "Ready to listen" : "No music yet", S(24), ey, p.text, full.w - S(48), 1);
        ey += titleH + S(4);
        std::string note = libCount
            ? (std::to_string(libCount) + (libCount == 1 ? " track ready to play" : " tracks ready to play"))
            : "Add a folder of music to start listening.";
        DrawText(Font::Bold, note, S(24), ey, p.sub, full.w - S(48), 1);
        ey += subH + S(22);
        if (libCount) {
            const char* playLbl = "\xE2\x96\xB6  Shuffle & play";
            const char* searchLbl = "Search music";
            float pw = TextWidth(Font::Normal, playLbl) + S(36);
            float sw = TextWidth(Font::Normal, searchLbl) + S(32);
            float bx = mid - (pw + S(12) + sw) / 2;
            g_lean.btnShufflePlay = {bx, ey, pw, actH};
            DrawLeanPill(g_lean.btnShufflePlay, playLbl, p, true, g_lean.btnShufflePlay.In(g_mx, g_my));
            g_lean.searchLink = {bx + pw + S(12), ey, sw, actH};
            DrawLeanPill(g_lean.searchLink, searchLbl, p, false, g_lean.searchLink.In(g_mx, g_my));
        }
        return;
    }
    Rect coverBox{S(layout.x), S(layout.y), S(layout.side), S(layout.side)};
    g_lean.coverBox = coverBox;
    if (cover) {
        SDL_FRect dst{coverBox.x, coverBox.y, coverBox.w, coverBox.h};
        SDL_RenderTexture(g.renderer, g_cover, nullptr, &dst);
        Frame(coverBox, coverBox.In(g_mx, g_my) ? p.accent2 : p.border);
    } else {
        Fill(coverBox, p.surface2);
        Frame(coverBox, coverBox.In(g_mx, g_my) ? p.accent2 : p.border);
        DrawText(Font::Title, "\xE2\x99\xAB", coverBox.x, TextY(coverBox, Font::Title), p.sub, coverBox.w, 1);
    }
    float y = S(layout.titleY);

    std::string title = "Nothing playing", sub, badge;
    bool fav = false;
    uint8_t rating = 0;
    double dur = 0;
    if (g_lib.Contains(id)) {
        const Track& t = g_lib[id];
        title = Utf8(t.title ? g_lib.Str(t.title) : g_lib.Str(t.file));
        StringPool::Handle artist = t.artist ? t.artist : t.albumArtist;
        if (artist) sub = Utf8(g_lib.Str(artist));
        if (t.album) {
            if (!sub.empty()) sub += "  \xE2\x80\x94  ";
            sub += Utf8(g_lib.Str(t.album));
        }
        if (t.date) sub += " (" + Utf8(g_lib.Str(t.date)).substr(0, 4) + ")";
        badge = LeanBadge(t);
        fav = g_lib.Favorite(id);
        rating = t.rating;
        dur = t.Duration();
    }
    const float textW = std::max(1.f, S(layout.textWidth));
    DrawText(Font::Title, title, cx - textW / 2, y, p.text, textW, 1);
    y += LineHeight(Font::Title) + S(10);
    if (!sub.empty()) {
        DrawText(Font::Bold, sub, cx - textW / 2, y, p.sub, textW, 1);
        y += LineHeight(Font::Bold) + S(8);
    }
    if (!layout.compact && !badge.empty()) {
        if (!g_lean.quiet) DrawText(Font::Small, badge, cx - textW / 2, y, p.faint, textW, 1);
        y += LineHeight(Font::Small) + S(8);
    }

    if (!g_lean.facts.empty() && (full.h >= S(320) || g_lean.quiet)) {
        const auto& fact = g_lean.facts[g_lean.factIndex % g_lean.facts.size()];
        g_lean.factRect = {cx - textW / 2, y, textW, LineHeight(Font::Normal) + S(8)};
        DrawText(Font::Normal, fact, g_lean.factRect.x, TextY(g_lean.factRect), p.sub, textW, 1);
        y += g_lean.factRect.h + S(8);
    } else g_lean.factRect = {};
    if (g_lean.quiet) return;
    const float barW = std::min(textW, S(540)), barL = cx - barW / 2;
    const double pos = g.playing != kNone ? g.engine.Position() : 0.0;
    const double frac = (dur > 0 && g.playing != kNone) ? std::clamp(pos / dur, 0.0, 1.0) : 0.0;
    g_lean.seekBar = {barL, y, barW, S(20)};
    Fill({barL, y + S(7), barW, S(6)}, p.border);
    if (frac > 0) Fill({barL, y + S(7), std::floor(barW * (float)frac), S(6)}, p.accent);
    DrawText(Font::Normal, LeanMmSs(pos), barL, y + S(18), p.sub);
    DrawText(Font::Normal, LeanMmSs(dur), barL, y + S(18), p.sub, barW, 2);
    y += S(44);

    const float btnSz = S(40), playSz = S(48);
    const bool playing = g.playing != kNone && !IsPaused();
    g_lean.btnPlay = {cx - playSz / 2, y, playSz, playSz};
    g_lean.btnPrev = {g_lean.btnPlay.x - S(16) - btnSz, y + S(4), btnSz, btnSz};
    g_lean.btnNext = {g_lean.btnPlay.R() + S(16), y + S(4), btnSz, btnSz};
    g_lean.btnHeart = {g_lean.btnNext.R() + S(14), y + S(4), btnSz, btnSz};
    Fill(g_lean.btnPlay, g_lean.btnPlay.In(g_mx, g_my) ? p.accent2 : p.accent);
    DrawText(Font::Bold, playing ? "||" : "\xE2\x96\xB6", g_lean.btnPlay.x, TextY(g_lean.btnPlay, Font::Bold), TextOn(p.accent), g_lean.btnPlay.w, 1);
    if (g_lean.btnPrev.In(g_mx, g_my)) Fill(g_lean.btnPrev, p.surface2);
    DrawText(Font::Bold, "\xC2\xAB", g_lean.btnPrev.x, TextY(g_lean.btnPrev, Font::Bold), p.text, g_lean.btnPrev.w, 1);
    if (g_lean.btnNext.In(g_mx, g_my)) Fill(g_lean.btnNext, p.surface2);
    DrawText(Font::Bold, "\xC2\xBB", g_lean.btnNext.x, TextY(g_lean.btnNext, Font::Bold), p.text, g_lean.btnNext.w, 1);
    if (g_lean.btnHeart.In(g_mx, g_my)) Fill(g_lean.btnHeart, p.surface2);
    DrawText(Font::Bold, fav ? "\xE2\x99\xA5" : "\xE2\x99\xA1", g_lean.btnHeart.x, TextY(g_lean.btnHeart, Font::Bold), fav ? p.accent : p.sub, g_lean.btnHeart.w, 1);

    y += S(46);
    const float starW = S(20), starX = cx - starW * 5 / 2;
    const int filledStars = (rating + 1) / 2;
    for (int i = 0; i < 5; ++i) {
        g_lean.stars[i] = {starX + i * starW, y + S(8), starW, S(28)};
        bool lit = i < filledStars;
        DrawText(Font::Bold, lit ? "\xE2\x98\x85" : "\xE2\x98\x86", g_lean.stars[i].x, TextY(g_lean.stars[i], Font::Bold),
                 lit ? p.amber : p.sub, g_lean.stars[i].w, 1);
    }

    // Volume control row (mute button + clickable bar + percentage).
    y += S(44);
    const float volPct = std::clamp(g.settings.volume * 100.f, 0.f, 100.f);
    const float muteSz = S(28), vbarW = std::min(S(180), std::max(S(100), barW / 2)), pctW = S(42);
    const float vx = cx - (muteSz + S(8) + vbarW + S(8) + pctW) / 2;
    g_lean.btnMute = {vx, y, muteSz, muteSz};
    if (g_lean.btnMute.In(g_mx, g_my)) { Fill(g_lean.btnMute, p.surface2); Frame(g_lean.btnMute, p.border); }
    DrawText(Font::Normal, volPct <= 0.f ? "\xF0\x9F\x94\x87" : "\xF0\x9F\x94\x8A",
             g_lean.btnMute.x, TextY(g_lean.btnMute, Font::Normal), volPct <= 0.f ? p.accent : p.sub, muteSz, 1);
    const float vl = vx + muteSz + S(8), vy = y + muteSz / 2;
    g_lean.volBar = {vl, y, vbarW, muteSz};
    Fill({vl, vy - S(2), vbarW, S(4)}, p.border);
    if (volPct > 0.f) Fill({vl, vy - S(2), std::floor(vbarW * volPct / 100.f), S(4)}, p.accent);
    DrawText(Font::Normal, std::to_string((int)std::lround(volPct)) + "%", vl + vbarW + S(8), TextY(g_lean.volBar, Font::Normal), p.sub);
}

void ToggleLeanFullscreen() {
    if (SDL_SetWindowFullscreen(g.window, !g_lean.fullscreen)) g_lean.fullscreen = !g_lean.fullscreen;
}

void LeanMouseDown(float x, float y, int clicks) {
    g_lean.active = SDL_GetTicks();
    if (g_lean.quiet && LeanTrack() != kNone) return;
    if (g_lean.side && g_lean.drawer.In(x, y)) {
        LeanQueueBounds bounds;
        if (g_lean.side == kQueuePanel) QueueMouseDown(x, y, SDL_BUTTON_LEFT, clicks, SDL_GetModState());
        else LyricsMouseDown(x, y, clicks);
        return;
    }
    if (g_lean.fullLink.In(x, y)) return ToggleLeanFullscreen();
    if (g_lean.menu.In(x, y) || g_lean.searchLink.In(x, y)) return OpenPalette();
    if (g_lean.queue.In(x, y)) return ToggleQueue();
    if (g_lean.lyricsLink.In(x, y)) { LeanSide(kLyrics); return; }
    if (g_lean.side) { LeanSide(g_lean.side); return; }
    if (g_lean.closeLink.In(x, y)) return ClosePanel();
    if (g_lean.historyLink.In(x, y)) return OpenReview(false);
    if (g_lean.factRect.In(x, y) && !g_lean.facts.empty()) {
        g_lean.factIndex = (g_lean.factIndex + 1) % g_lean.facts.size();
        g_lean.factTick = SDL_GetTicks();
        return;
    }
    TrackId id = LeanTrack();
    if (id == kNone) {
        if (g_lean.btnShufflePlay.In(x, y)) PlayFromLibrary();
        return;
    }
    if (g_lean.coverBox.In(x, y)) { TogglePause(); return; }
    if (g_lean.seekBar.In(x, y) && g.playing != kNone && g_lib.Contains(g.playing) && g_lean.seekBar.w > 0) {
        double dur = g_lib[g.playing].Duration();
        if (dur > 0) SeekTo(std::clamp((double)(x - g_lean.seekBar.x) / g_lean.seekBar.w, 0.0, 1.0) * dur);
        return;
    }
    if (g_lean.btnMute.In(x, y)) { ToggleMute(); return; }
    if (g_lean.volBar.In(x, y) && g_lean.volBar.w > 0) {
        SetVolume(std::clamp((x - g_lean.volBar.x) / g_lean.volBar.w, 0.0f, 1.0f));
        return;
    }
    if (g_lean.btnPrev.In(x, y)) { Previous(); return; }
    if (g_lean.btnPlay.In(x, y)) { TogglePause(); return; }
    if (g_lean.btnNext.In(x, y)) { Next(); return; }
    if (g_lean.btnHeart.In(x, y) && id != kNone && g_lib.Contains(id)) {
        ToggleFavorites({id});
        return;
    }
    for (int i = 0; i < 5; ++i) {
        if (g_lean.stars[i].In(x, y) && id != kNone && g_lib.Contains(id)) {
            uint8_t want = (uint8_t)((i + 1) * 2);
            SetRating({id}, g_lib[id].rating == want ? 0 : want);
            return;
        }
    }
}

void LeanKey(const SDL_KeyboardEvent& e) {
    const bool ctrl = (e.mod & SDL_KMOD_CTRL) != 0, shift = (e.mod & SDL_KMOD_SHIFT) != 0;
    g_lean.active = SDL_GetTicks();
    if (e.key == SDLK_ESCAPE && g_lean.side) {
        if (g_lean.side == kQueuePanel) {
            LeanQueueBounds bounds;
            if (QueueKey(e)) {
                // If a drag was active, QueueKey cancelled it; leave the drawer open for this Esc press.
                if (g_lean.side == kQueuePanel) return;
            }
        }
        LeanSide(g_lean.side);
        return;
    }
    if (e.key == SDLK_TAB) return OpenPalette();
    if (e.key == SDLK_F11 && !e.repeat) return ToggleLeanFullscreen();
    if (!ctrl && e.key >= SDLK_0 && e.key <= SDLK_5 && g_lib.Contains(LeanTrack()))
        return SetRating({LeanTrack()}, (uint8_t)((e.key - SDLK_0) * 2));
    if (ctrl && shift && e.key == SDLK_Q) return ToggleQueue();
    if (ctrl && shift && e.key == SDLK_H) return OpenReview(false);
    if (ctrl && shift && e.key == SDLK_P) return OpenPalette();
    if (ctrl && e.key == SDLK_L) return ToggleLyrics();
    if (ctrl && e.key == SDLK_E) return OpenEqualizer();
    if (g_lean.side == kQueuePanel) {
        LeanQueueBounds bounds;
        if (QueueKey(e)) return;
    }
    if (e.key == SDLK_ESCAPE || (ctrl && shift && e.key == SDLK_F)) return ClosePanel();
    if (e.key == SDLK_SPACE) { PlayFromLibrary(); return; }
    if (e.key == SDLK_L && !ctrl && !shift) { LeanSide(kLyrics); return; }
    if ((e.key == SDLK_Q || e.key == 'u') && !ctrl && !shift) return ToggleQueue();
    if (e.key == 'k' && ctrl) return OpenPalette();
    if (e.key == SDLK_LEFT) {
        if (ctrl) Previous();
        else if (g.playing != kNone) SeekTo(std::max(0.0, g.engine.Position() - 5.0));
        return;
    }
    if (e.key == SDLK_RIGHT) {
        if (ctrl) Next();
        else if (g.playing != kNone && g_lib.Contains(g.playing))
            SeekTo(std::min(g_lib[g.playing].Duration(), g.engine.Position() + 5.0));
        return;
    }
    if (e.key == SDLK_UP && !g_lean.facts.empty()) {
        g_lean.factIndex = (g_lean.factIndex + g_lean.facts.size() - 1) % g_lean.facts.size();
        g_lean.factTick = SDL_GetTicks();
    } else if (e.key == SDLK_DOWN && !g_lean.facts.empty()) {
        g_lean.factIndex = (g_lean.factIndex + 1) % g_lean.facts.size();
        g_lean.factTick = SDL_GetTicks();
    } else if (e.key == SDLK_H) {
        if (TrackId id = LeanTrack(); id != kNone && g_lib.Contains(id)) {
            ToggleFavorites({id});
        }
    }
}

}  // namespace

const Ops kPointsOps{
    .draw = DrawPointsPanel,
    .mouseDown = [](float x, float y, int) { PointsMouseDown(x, y); },
    .mouseMove = PointsMouseMove,
    .key = [](const SDL_KeyboardEvent& e) { if (e.key == SDLK_ESCAPE) ClosePanel(); },
};

const Ops kReviewOps{
    .draw = DrawReview,
    .mouseDown = [](float x, float y, int) { ReviewMouseDown(x, y); },
    .mouseMove = ReviewMouseMove,
    .wheel = ReviewWheel,
    .key = ReviewKey,
};

void ReleaseLeanCover() {
    if (backdrop) SDL_DestroyTexture(backdrop);
    backdrop = nullptr;
    backdropFor = kNone;
}

const Ops kLeanBackOps{
    .draw = DrawLeanBack,
    .mouseDown = LeanMouseDown,
    .mouseMove = [](float x, float y) {
        g_lean.active = SDL_GetTicks();
        if (g_lean.side == kQueuePanel) { LeanQueueBounds bounds; QueueMouseMove(x, y); }
    },
    .mouseUp = [] { if (g_lean.side == kQueuePanel) { LeanQueueBounds bounds; QueueMouseUp(); } },
    .wheel = [](float x, float y, float dy) {
        if (!g_lean.drawer.In(x, y)) return;
        if (g_lean.side == kQueuePanel) { LeanQueueBounds bounds; QueueWheel(x, y, dy); }
        else if (g_lean.side == kLyrics) LyricsWheel(dy);
    },
    .key = LeanKey,
    .close = [] {
        if (g_lean.side == kQueuePanel) FocusLeanQueue(false);
        if (g_lean.fullscreen) ToggleLeanFullscreen();
        leanActive = false;
        ReleaseLeanCover();
    },
};

}  // namespace lx::panel

namespace lx {
using namespace panel;

void OpenPoints() {
    g_points = PointsPanel{};
    g_kind = Kind::Points;
    g.redraw = true;
}
void OpenReview(bool recentTab) {
    g_review = ReviewPanel{};
    g_review.tab = recentTab ? 1 : 0;
    g_review.year = CurrentYear();
    ReviewRecompute();
    if (!PlayLog().empty() && g_review.stats.plays == 0) {
        g_review.year = 0;
        ReviewRecompute();
    }
    g_kind = Kind::Review;
    g.redraw = true;
}
void LeanTick() {
    if (leanActive && LeanTrack() != kNone && !g_lean.quiet && !g_lean.side && SDL_GetTicks() - g_lean.active >= ui::kLeanIdleMs)
        g.redraw = true;
}

bool LeanLyrics() { return leanActive && g_lean.side == kLyrics; }

bool LeanSide(int action) {
    if (g_kind != Kind::LeanBack) return false;
    g_lean.side = g_lean.side == action ? 0 : action;
    FocusLeanQueue(g_lean.side == kQueuePanel);
    g_lean.active = SDL_GetTicks();
    if (LeanLyrics()) LyricsTick();
    g.redraw = true;
    return true;
}

bool LeanBackOpen() { return leanActive; }

void OpenLeanBack() {
    if (g_kind == Kind::LeanBack) return ClosePanel();
    if (leanActive) return ClosePanel();
    leanActive = true;
    g_lean = LeanPanel{};
    g_lean.active = SDL_GetTicks();
    g_kind = Kind::LeanBack;
    g.redraw = true;
}

}  // namespace lx
