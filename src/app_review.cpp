// Your year in music (View ▸ Games and stats): totals, favorites and listening habits from the
// play log, for one calendar year or all time, plus what you played on this day in earlier years.
#include "app.h"
#include "playlog.h"
#include "tags.h"

#include <cmath>

namespace app {

namespace {

const wchar_t kReviewClass[] = L"CordinalReview";

struct RecentRow {
    bool isDate = false;
    TrackId track = kNone;
    std::wstring primary, secondary, rightText;
};

struct Review {
    HWND hwnd = nullptr;
    HFONT hero = nullptr, title = nullptr;
    int tab = 0;   // 0 = Overview, 1 = Recent plays
    int year = 0;  // 0 = all time
    PeriodStats stats;
    HistoryStream stream;
    std::vector<OnThisDayYear> onThisDay;
    std::vector<RecentRow> recent;
    int scroll = 0, hoverRecent = -1;
    RECT tabOverview{}, tabRecent{}, importLink{}, leanLink{};
    RECT prev{}, next{}, allTime{}, listRect{};
    std::vector<std::pair<RECT, std::wstring>> tips;  // hover readouts for bars & rows
    std::vector<std::pair<RECT, int>> yearLinks;      // clickable bars/rows that jump to a year
    std::vector<std::pair<RECT, TrackId>> playLinks;  // clickable top songs / recent plays
    int hoverTip = -1;
} v;

int CurrentYear() {
    SYSTEMTIME st;
    GetLocalTime(&st);
    return st.wYear;
}

// Unix time of local midnight on January 1st of `year`.
uint32_t YearStart(int year) {
    SYSTEMTIME local{(WORD)year, 1, 0, 1, 0, 0, 0, 0}, utc;
    TzSpecificLocalTimeToSystemTime(nullptr, &local, &utc);
    FILETIME ft;
    SystemTimeToFileTime(&utc, &ft);
    uint64_t t = ((uint64_t)ft.dwHighDateTime << 32 | ft.dwLowDateTime) / 10000000ull;
    return t > 11644473600ull ? (uint32_t)(t - 11644473600ull) : 0;
}

// The year of the oldest play-log entry (the log is chronological).
int FirstYear() {
    const auto& log = PlayLog();
    if (log.empty()) return CurrentYear();
    FILETIME ft, local;
    uint64_t t = ((uint64_t)log.front().time + 11644473600ull) * 10000000ull;
    ft = {(DWORD)t, (DWORD)(t >> 32)};
    FileTimeToLocalFileTime(&ft, &local);
    SYSTEMTIME st;
    FileTimeToSystemTime(&local, &st);
    return st.wYear;
}

std::wstring LocalFormat(uint32_t unix, bool date) {
    ULARGE_INTEGER u;
    u.QuadPart = (unix + 11644473600ULL) * 10000000ULL;
    FILETIME ft{u.LowPart, u.HighPart}, local;
    SYSTEMTIME st;
    FileTimeToLocalFileTime(&ft, &local);
    FileTimeToSystemTime(&local, &st);
    wchar_t buf[96] = L"";
    if (date) GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, 0, &st, L"dddd, MMMM d, yyyy", buf, 96, nullptr);
    else GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, &st, nullptr, buf, 96);
    return buf;
}

// Recomputes the period stats, listening stream, per-year "on this day" picks, and recent plays list.
void Recompute() {
    uint32_t from = v.year ? YearStart(v.year) : 0, to = v.year ? YearStart(v.year + 1) : UINT32_MAX;
    v.stats = ComputeStats(from, to, 5);
    v.stream = ComputeHistoryStream(v.year);
    v.onThisDay = ComputeOnThisDay(UnixNow(), 4);
    v.recent.clear();
    const auto& log = PlayLog();
    std::wstring day;
    size_t count = 0;
    for (size_t i = log.size(); i-- > 0 && count < 400;) {
        const PlayEvent& e = log[i];
        if (!(e.flags & PlayEvent::kCounted) || e.id >= g_lib.Count()) continue;
        std::wstring d = LocalFormat(e.time, true);
        if (d != day) v.recent.push_back({true, kNone, day = d, {}, {}});
        const Track& t = g_lib[e.id];
        std::wstring title = t.title ? g_lib.Str(t.title) : g_lib.Str(t.file);
        std::wstring sub;
        StringPool::Handle artist = t.artist ? t.artist : t.albumArtist;
        if (artist) sub = g_lib.Str(artist);
        if (t.album) {
            if (!sub.empty()) sub += L"  \x2014  ";
            sub += g_lib.Str(t.album);
        }
        std::wstring right = LocalFormat(e.time, false);
        if (t.playCount > 1) right += L"  \x00B7  " + std::to_wstring(t.playCount) + L" plays";
        v.recent.push_back({false, e.id, std::move(title), std::move(sub), std::move(right)});
        ++count;
    }
}

std::wstring Grouped(uint64_t n) {
    std::wstring digits = std::to_wstring(n), out;
    for (size_t i = 0; i < digits.size(); ++i) {
        if (i && (digits.size() - i) % 3 == 0) out += L',';
        out += digits[i];
    }
    return out;
}

std::wstring Hours(uint64_t seconds) {
    uint64_t minutes = seconds / 60;
    if (minutes < 120) return Grouped(minutes) + L" min";
    return Grouped(minutes / 60) + L" h " + std::to_wstring(minutes % 60) + L" min";
}

void Text(HDC dc, const std::wstring& s, RECT r, HFONT font, COLORREF color, UINT flags) {
    HGDIOBJ old = SelectObject(dc, font);
    SetTextColor(dc, color);
    DrawTextW(dc, s.c_str(), -1, &r, flags | DT_NOPREFIX);
    SelectObject(dc, old);
}

int TextWidth(HDC dc, const std::wstring& s, HFONT font) {
    HGDIOBJ old = SelectObject(dc, font);
    SIZE sz{};
    GetTextExtentPoint32W(dc, s.c_str(), (int)s.size(), &sz);
    SelectObject(dc, old);
    return sz.cx;
}

void Bar(HDC dc, RECT r, COLORREF color) {
    if (r.right <= r.left || r.bottom <= r.top) return;
    HBRUSH b = CreateSolidBrush(color);
    HGDIOBJ ob = SelectObject(dc, b), op = SelectObject(dc, GetStockObject(NULL_PEN));
    int rad = std::min<int>(S(4), std::min(r.right - r.left, r.bottom - r.top));
    RoundRect(dc, r.left, r.top, r.right + 1, r.bottom + 1, rad, rad);
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(b);
}

std::wstring TrackName(TrackId id) {
    if (id >= g_lib.Count()) return L"";
    const Track& t = g_lib[id];
    std::wstring s = t.title ? g_lib.Str(t.title) : g_lib.Str(t.file);
    StringPool::Handle artist = t.artist ? t.artist : t.albumArtist;
    if (artist) s += L" \x2014 " + g_lib.Str(artist);
    return s;
}

Rgb MixRgb(Rgb a, Rgb b, double t) {
    auto ch = [&](int shift) {
        int va = (int)((a >> shift) & 0xFF), vb = (int)((b >> shift) & 0xFF);
        return (Rgb)std::clamp((int)std::lround(va + (vb - va) * t), 0, 255) << shift;
    };
    return ch(16) | ch(8) | ch(0);
}

Rgb CohortRgb(size_t idx, size_t count, bool singleYear) {
    const Palette& p = P();
    if (singleYear) return idx == 0 ? MixRgb(p.sub, p.accent, 0.35) : p.accent;
    const Rgb ramp[6] = {MixRgb(p.sub, p.surface2, 0.25), p.sub, p.ok, p.amber, p.accent, p.accent2};
    size_t offset = count < 6 ? 6 - count : 0;
    return ramp[std::min<size_t>(5, offset + idx)];
}

// Monthly listening stream layered by artist discovery year (square-root scaled so quieter eras stay legible).
int PaintStream(HDC dc, int x, int y, int width) {
    const auto& st = v.stream;
    if (st.months.empty() || !st.maxMonthPlays) return y;
    const bool singleYear = v.year != 0;
    Text(dc, singleYear ? L"Listening by month" : L"Listening stream (by year artist was first heard)",
         {x, y, x + width, y + S(20)}, g.fontBold, TextColor(), DT_LEFT | DT_SINGLELINE);

    // Compact cohort legend on the right.
    int lx = x + width;
    for (int i = (int)st.cohorts.size() - 1; i >= 0; --i) {
        std::wstring label;
        if (singleYear) label = i == 0 ? L"Returning" : L"New in " + std::to_wstring(v.year);
        else label = (i == 0 && st.collapsedOldest ? L"\x2264" : L"") + std::to_wstring(st.cohorts[(size_t)i]);
        int tw = TextWidth(dc, label, g.font);
        lx -= tw;
        Text(dc, label, {lx, y + S(1), lx + tw, y + S(18)}, g.font, SubColor(), DT_LEFT | DT_SINGLELINE);
        lx -= S(12);
        FillSolid(dc, {lx, y + S(5), lx + S(8), y + S(13)}, Ref(CohortRgb((size_t)i, st.cohorts.size(), singleYear)));
        lx -= S(10);
    }
    y += S(24);

    static const wchar_t* const months[12] = {L"Jan", L"Feb", L"Mar", L"Apr", L"May", L"Jun",
                                              L"Jul", L"Aug", L"Sep", L"Oct", L"Nov", L"Dec"};
    const int h = S(68);
    const size_t n = st.months.size();
    const double maxRoot = std::sqrt((double)std::max<uint32_t>(1, st.maxMonthPlays));
    FillSolid(dc, {x, y + h, x + width, y + h + 1}, Ref(P().border));
    int lastYearLabelX = -1000;
    for (size_t i = 0; i < n; ++i) {
        const auto& m = st.months[i];
        int bx0 = x + (int)((int64_t)width * (int64_t)i / (int64_t)n);
        int bx1 = x + (int)((int64_t)width * (int64_t)(i + 1) / (int64_t)n);
        int gap = (bx1 - bx0) >= S(6) ? S(1) : 0;
        int draw0 = bx0 + gap, draw1 = std::max(draw0 + 1, bx1 - gap);
        int tipIdx = (int)v.tips.size();
        bool hovered = tipIdx == v.hoverTip;
        if (m.total) {
            int totalH = std::max(S(3), (int)std::lround((double)h * std::sqrt((double)m.total) / maxRoot));
            int curBottom = y + h;
            uint32_t accum = 0;
            for (size_t c = 0; c < m.byCohort.size(); ++c) {
                if (!m.byCohort[c]) continue;
                accum += m.byCohort[c];
                int nextTop = y + h - (int)std::lround((double)totalH * (double)accum / (double)m.total);
                if (nextTop < curBottom) {
                    Rgb col = CohortRgb(c, st.cohorts.size(), singleYear);
                    if (hovered) col = MixRgb(col, P().text, 0.25);
                    FillSolid(dc, {draw0, nextTop, draw1, curBottom}, Ref(col));
                    curBottom = nextTop;
                }
            }
        }
        RECT hit{bx0, y, bx1, y + h};
        std::wstring tip = std::wstring(months[std::clamp(m.month - 1, 0, 11)]) + L" " + std::to_wstring(m.year) +
                           L": " + Grouped(m.total) + (m.total == 1 ? L" play" : L" plays");
        if (m.newArtistPlays) tip += L" (" + Grouped(m.newArtistPlays) + L" new)";
        if (m.topArtist) tip += L" \x00B7 Top: " + g_lib.Str(m.topArtist);
        if (!singleYear) tip += L" (click for " + std::to_wstring(m.year) + L")";
        v.tips.push_back({hit, std::move(tip)});
        if (!singleYear && m.total) v.yearLinks.push_back({hit, m.year});

        if (singleYear) {
            Text(dc, months[i], {bx0 - S(4), y + h + S(3), bx1 + S(4), y + h + S(19)}, g.font, SubColor(),
                 DT_CENTER | DT_SINGLELINE);
        } else if ((i == 0 || m.month == 1) && bx0 - lastYearLabelX >= S(36)) {
            Text(dc, std::to_wstring(m.year), {bx0, y + h + S(3), bx0 + S(44), y + h + S(19)}, g.font, SubColor(),
                 DT_LEFT | DT_SINGLELINE);
            lastYearLabelX = bx0;
        }
    }
    return y + h + S(28);
}

// A ranked list: name, then a thin bar for plays with the count and personal history note after it.
int PaintTop(HDC dc, int x, int y, int width, const wchar_t* heading, const std::vector<TopEntry>& entries, bool tracks) {
    Text(dc, heading, {x, y, x + width, y + S(20)}, g.fontBold, TextColor(), DT_LEFT | DT_SINGLELINE);
    y += S(24);
    if (entries.empty()) {
        Text(dc, L"Nothing yet", {x, y, x + width, y + S(18)}, g.font, SubColor(), DT_LEFT | DT_SINGLELINE);
        return y + S(28);
    }
    uint32_t maxPlays = std::max<uint32_t>(1, entries[0].plays);
    for (size_t i = 0; i < entries.size(); ++i) {
        const TopEntry& e = entries[i];
        std::wstring name = tracks ? TrackName(e.track) : g_lib.Str(e.key);
        if (name.empty()) name = L"(unknown)";
        Text(dc, std::to_wstring(i + 1), {x, y, x + S(16), y + S(18)}, g.font, SubColor(), DT_LEFT | DT_SINGLELINE);
        Text(dc, name, {x + S(18), y, x + width, y + S(18)}, g.font, TextColor(), DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
        std::wstring count = Grouped(e.plays);
        if (!tracks && e.firstYear) {
            if (v.year && e.firstYear == v.year) count += L" \x00B7 new";
            else count += L" \x00B7 since " + std::to_wstring(e.firstYear);
        }
        int cw = TextWidth(dc, count, g.font), barMax = std::max(S(16), width - S(18) - cw - S(8));
        int bw = std::max(S(3), (int)((int64_t)barMax * e.plays / maxPlays));
        int tipIdx = (int)v.tips.size();
        Bar(dc, {x + S(18), y + S(21), x + S(18) + bw, y + S(25)}, Ref(tipIdx == v.hoverTip ? P().accent2 : P().accent));
        Text(dc, count, {x + S(18) + bw + S(6), y + S(15), x + width, y + S(31)}, g.font, SubColor(),
             DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
        std::wstring tip = name + L": " + Grouped(e.plays) + (e.plays == 1 ? L" play" : L" plays") + L" (" +
                           Hours(e.seconds) + L")";
        if (e.firstYear) {
            tip += L" \x00B7 First heard " + std::to_wstring(e.firstYear);
            if (e.peakYear && e.peakYear != e.firstYear) tip += L", peak " + std::to_wstring(e.peakYear);
        }
        v.tips.push_back({{x, y, x + width, y + S(32)}, std::move(tip)});
        if (tracks && e.track < g_lib.Count()) v.playLinks.push_back({{x, y, x + width, y + S(32)}, e.track});
        y += S(34);
    }
    return y + S(6);
}

// Vertical bars for a habit (hours or weekdays): magnitude in one hue, the peak labeled.
int PaintHabit(HDC dc, int x, int y, int width, const wchar_t* heading, const uint32_t* values, int count,
               const wchar_t* const* labels, int labelEvery) {
    Text(dc, heading, {x, y, x + width, y + S(20)}, g.fontBold, TextColor(), DT_LEFT | DT_SINGLELINE);
    y += S(26);
    int h = S(64), slot = width / count;
    uint32_t maxv = std::max<uint32_t>(1, *std::max_element(values, values + count));
    int peak = (int)(std::max_element(values, values + count) - values);
    FillSolid(dc, {x, y + h, x + slot * count, y + h + 1}, Ref(P().border));
    for (int i = 0; i < count; ++i) {
        int bh = (int)((int64_t)h * values[i] / maxv);
        if (values[i] && bh < S(2)) bh = S(2);
        RECT r{x + i * slot + S(1), y + h - bh, x + (i + 1) * slot - S(1), y + h};
        int tipIndex = (int)v.tips.size();
        Bar(dc, r, Ref(tipIndex == v.hoverTip ? P().accent2 : P().accent));
        v.tips.push_back({{x + i * slot, y, x + (i + 1) * slot, y + h}, std::wstring(labels[i]) + L": " + Grouped(values[i]) + L" plays"});
        if (i % labelEvery == 0)
            Text(dc, labels[i], {x + i * slot - S(10), y + h + S(3), x + i * slot + slot + S(10), y + h + S(19)}, g.font,
                 SubColor(), DT_CENTER | DT_SINGLELINE);
    }
    if (values[peak] && v.hoverTip < 0)
        Text(dc, L"Most: " + std::wstring(labels[peak]), {x, y - S(22), x + slot * count, y - S(4)}, g.font, SubColor(),
             DT_RIGHT | DT_SINGLELINE);
    return y + h + S(30);
}

void FillRounded(HDC dc, RECT r, COLORREF bg, COLORREF bd, int rad) {
    HBRUSH br = CreateSolidBrush(bg);
    HPEN pen = CreatePen(PS_SOLID, 1, bd);
    HGDIOBJ ob = SelectObject(dc, br);
    HGDIOBJ op = SelectObject(dc, pen);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, rad * 2, rad * 2);
    SelectObject(dc, op);
    SelectObject(dc, ob);
    DeleteObject(pen);
    DeleteObject(br);
}

void FillCircle(HDC dc, int cx, int cy, int rad, COLORREF bg, COLORREF bd) {
    HBRUSH br = CreateSolidBrush(bg);
    HPEN pen = CreatePen(PS_SOLID, 1, bd);
    HGDIOBJ ob = SelectObject(dc, br);
    HGDIOBJ op = SelectObject(dc, pen);
    Ellipse(dc, cx - rad, cy - rad, cx + rad, cy + rad);
    SelectObject(dc, op);
    SelectObject(dc, ob);
    DeleteObject(pen);
    DeleteObject(br);
}

void DrawPill(HDC dc, RECT r, const std::wstring& label, HFONT font, COLORREF bg, COLORREF bd, COLORREF fg, int rad = 0) {
    FillRounded(dc, r, bg, bd, rad ? rad : std::min<int>(S(7), (r.bottom - r.top) / 2));
    Text(dc, label, r, font, fg, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
}

// Paints the window: unified Listening history header (Overview / Recent plays tabs, Import)
// and the active tab's content.
void PaintReview(HDC dc, RECT rc) {
    FillSolid(dc, rc, WindowBg());
    SetBkMode(dc, TRANSPARENT);
    v.tips.clear();
    v.yearLinks.clear();
    v.playLinks.clear();
    v.prev = v.next = v.allTime = v.listRect = v.leanLink = {};
    const int pad = S(24);
    const int contentW = std::max(S(320), std::min<int>(rc.right - pad * 2, S(1040)));
    const int left = (rc.right - contentW) / 2;
    const int right = left + contentW;
    int y = S(20);
    const PeriodStats& s = v.stats;
    const Palette& p = P();

    auto pill = [&](RECT r, const std::wstring& label, HFONT font, COLORREF bg, COLORREF bd, COLORREF fg) {
        DrawPill(dc, r, label, font, bg, bd, fg);
    };

    // Top row: title + Overview / Recent plays pills + Import history button.
    std::wstring heading = v.tab == 1 ? L"Listening history" : (v.year ? std::to_wstring(v.year) + L" in music" : L"Listening history");
    Text(dc, heading, {left, y, right, y + S(36)}, v.title, TextColor(), DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    int tx = left + TextWidth(dc, heading, v.title) + S(22);
    auto tabBtn = [&](const wchar_t* label, RECT& r, bool active) {
        int tw = TextWidth(dc, label, active ? g.fontBold : g.font) + S(24);
        r = {tx, y + S(4), tx + tw, y + S(32)};
        pill(r, label, active ? g.fontBold : g.font,
             Ref(active ? p.accent : p.surface), Ref(active ? p.accent : p.border),
             active ? Ref(TextOn(p.accent)) : Ref(p.sub));
        tx += tw + S(8);
    };
    tabBtn(L"Overview", v.tabOverview, v.tab == 0);
    tabBtn(L"Recent plays", v.tabRecent, v.tab == 1);

    int ax = right;
    auto navPill = [&](const std::wstring& t, RECT& r, bool enabled, int rowY, int h) {
        int lw = TextWidth(dc, t, g.font) + S(20);
        r = {ax - lw, rowY, ax, rowY + h};
        pill(r, t, g.font, Ref(p.surface), Ref(enabled ? p.border : p.bg),
             enabled ? TextColor() : Ref(p.faint));
        if (!enabled) r = {};
        ax -= lw + S(8);
    };
    navPill(L"Import history...", v.importLink, true, y + S(4), S(28));
    y += S(48);

    if (v.tab == 0) {
        ax = right;
        navPill(L"All time", v.allTime, v.year != 0, y, S(26));
        navPill(L"Next \x203A", v.next, v.year && v.year < CurrentYear(), y, S(26));
        navPill(L"\x2039 Previous", v.prev, v.year == 0 || v.year > FirstYear(), y, S(26));
        std::wstring periodSub = v.year ? (L"Showing " + std::to_wstring(v.year)) : L"Showing all years";
        Text(dc, periodSub, {left, y, ax, y + S(26)}, g.font, SubColor(), DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        y += S(38);
    }

    if (PlayLog().empty()) {
        Text(dc, L"cordinal records every finished listen and skip here. Play something, or click Import history... "
                 L"to bring in Spotify streaming history, iTunes, MusicBee, or cordinal history.csv.",
             {left, y + S(8), right, y + S(90)}, g.font, SubColor(), DT_LEFT | DT_WORDBREAK);
        return;
    }

    if (v.tab == 1) {
        // Scrollable chronological play history grouped by local day; click any song to play it.
        v.listRect = {left, y, right, rc.bottom - S(16)};
        int rowY = v.listRect.top - v.scroll;
        int savedDc = SaveDC(dc);
        IntersectClipRect(dc, v.listRect.left, v.listRect.top, v.listRect.right, v.listRect.bottom);
        for (size_t i = 0; i < v.recent.size(); ++i) {
            const RecentRow& r = v.recent[i];
            int rh = r.isDate ? S(28) : S(44);
            RECT box{v.listRect.left, rowY, v.listRect.right, rowY + rh};
            rowY += rh;
            if (box.bottom < v.listRect.top || box.top > v.listRect.bottom) continue;
            if (r.isDate) {
                Text(dc, r.primary, {box.left, box.top + S(8), box.right, box.bottom}, g.fontBold, SubColor(),
                     DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
                FillSolid(dc, {box.left, box.bottom - 1, box.right, box.bottom}, Ref(p.border));
                continue;
            }
            bool lit = (int)i == v.hoverRecent;
            if (lit) FillSolid(dc, box, Ref(p.surface));
            int rw = TextWidth(dc, r.rightText, g.font) + S(12);
            Text(dc, r.primary, {box.left + S(10), box.top + S(5), box.right - rw, box.top + S(23)}, g.fontBold,
                 lit ? Ref(p.accent) : TextColor(), DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
            Text(dc, r.secondary, {box.left + S(10), box.top + S(24), box.right - rw, box.bottom - S(3)}, g.font,
                 SubColor(), DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
            Text(dc, r.rightText, {box.right - rw, box.top + S(13), box.right - S(10), box.bottom - S(11)}, g.font,
                 SubColor(), DT_RIGHT | DT_SINGLELINE);
            v.playLinks.push_back({box, r.track});
        }
        RestoreDC(dc, savedDc);
        return;
    }

    // Four rounded stat cards with a thin accent stripe at the top.
    struct Tile { std::wstring value, label; } tiles[] = {
        {Hours(s.seconds), L"listened"},
        {Grouped(s.plays), s.plays == 1 ? L"play" : L"plays"},
        {Grouped(s.distinctTracks), s.distinctTracks == 1 ? L"song" : L"different songs"},
        {Grouped(s.discoveries), L"heard for the first time"},
    };
    const int gap = S(14);
    const int tileW = (contentW - gap * 3) / 4;
    for (int i = 0; i < 4; ++i) {
        int x = left + i * (tileW + gap);
        RECT tile{x, y, x + tileW, y + S(82)};
        FillRounded(dc, tile, Ref(p.surface), Ref(p.border), S(6));
        Bar(dc, {tile.left + S(12), tile.top, tile.right - S(12), tile.top + S(3)}, Ref(p.accent));
        Text(dc, tiles[i].value, {x + S(16), y + S(14), tile.right - S(12), y + S(50)}, v.hero, TextColor(),
             DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        Text(dc, tiles[i].label, {x + S(16), y + S(52), tile.right - S(12), y + S(72)}, g.font, SubColor(),
             DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }
    y += S(102);
    y = PaintStream(dc, left, y, contentW);

    // Left: favorites. Right: habits and facts.
    const int colGap = S(28);
    int colW = (contentW - colGap) / 2, lx = left, rx = left + colW + colGap;
    int ly = PaintTop(dc, lx, y, colW, L"Top songs", s.topTracks, true);
    ly = PaintTop(dc, lx, ly, colW, L"Top artists", s.topArtists, false);
    PaintTop(dc, lx, ly, colW, L"Top albums", s.topAlbums, false);

    static const wchar_t* const hours[24] = {L"12 am", L"1 am", L"2 am", L"3 am", L"4 am", L"5 am", L"6 am", L"7 am",
                                             L"8 am", L"9 am", L"10 am", L"11 am", L"12 pm", L"1 pm", L"2 pm", L"3 pm",
                                             L"4 pm", L"5 pm", L"6 pm", L"7 pm", L"8 pm", L"9 pm", L"10 pm", L"11 pm"};
    static const wchar_t* const days[7] = {L"Mon", L"Tue", L"Wed", L"Thu", L"Fri", L"Sat", L"Sun"};
    int ry = PaintHabit(dc, rx, y, colW, L"Time of day", s.byHour, 24, hours, 6);
    ry = PaintHabit(dc, rx, ry, colW, L"Day of the week", s.byWeekday, 7, days, 1);
    if (s.longestStreak)
        Text(dc, L"Longest streak: " + Grouped(s.longestStreak) + (s.longestStreak == 1 ? L" day" : L" days in a row"),
             {rx, ry, rx + colW, ry + S(20)}, g.font, TextColor(), DT_LEFT | DT_SINGLELINE);
    ry += S(22);
    if (s.busiestDaySeconds) {
        uint64_t t = ((uint64_t)s.busiestDay + 134774ull) * 86400ull * 10000000ull;
        FILETIME ft{(DWORD)t, (DWORD)(t >> 32)};
        SYSTEMTIME st;
        FileTimeToSystemTime(&ft, &st);
        wchar_t date[64];
        GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_LONGDATE, &st, nullptr, date, 64, nullptr);
        Text(dc, L"Busiest day: " + std::wstring(date) + L" (" + Hours(s.busiestDaySeconds) + L")", {rx, ry, rx + colW, ry + S(20)},
             g.font, TextColor(), DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
    }
    ry += S(28);
    if (!v.onThisDay.empty()) {
        Text(dc, L"On this day, in earlier years", {rx, ry, rx + colW, ry + S(20)}, g.fontBold, TextColor(), DT_LEFT | DT_SINGLELINE);
        ry += S(24);
        for (const OnThisDayYear& item : v.onThisDay) {
            std::wstring yr = std::to_wstring(item.year);
            RECT yrRect{rx, ry, rx + S(42), ry + S(20)};
            Text(dc, yr, yrRect, g.fontBold, Ref(p.accent), DT_LEFT | DT_SINGLELINE);
            std::wstring line = Grouped(item.plays) + (item.plays == 1 ? L" play" : L" plays");
            if (item.topArtist) {
                line += L" \x00B7 " + g_lib.Str(item.topArtist);
                if (item.topArtistPlays > 1) line += L" (" + Grouped(item.topArtistPlays) + L")";
            }
            Text(dc, line, {rx + S(44), ry, rx + colW, ry + S(20)}, g.font, TextColor(), DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
            if (item.topTrack != UINT32_MAX) {
                Text(dc, TrackName(item.topTrack), {rx + S(44), ry + S(18), rx + colW, ry + S(36)}, g.font, SubColor(),
                     DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
                v.yearLinks.push_back({{rx, ry, rx + colW, ry + S(36)}, item.year});
                ry += S(40);
            } else {
                v.yearLinks.push_back({{rx, ry, rx + colW, ry + S(20)}, item.year});
                ry += S(22);
            }
        }
    }
    if (v.hoverTip >= 0 && v.hoverTip < (int)v.tips.size()) {
        auto& [r, t] = v.tips[v.hoverTip];
        int tw = TextWidth(dc, t, g.font) + S(12);
        int maxX = std::max(pad, (int)rc.right - pad - tw);
        int x = std::clamp((int)(r.left + r.right) / 2 - tw / 2, pad, maxX);
        int boxW = std::min(tw, std::max(S(24), (int)rc.right - pad * 2));
        RECT box{x, r.top - S(26), x + boxW, r.top - S(4)};
        FillSolid(dc, box, Ref(P().text));
        Text(dc, t, box, g.font, WindowBg(), DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }
}

LRESULT CALLBACK ReviewProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE: {
            v.hwnd = h;
            LOGFONTW lf{};
            GetObjectW(g.font, sizeof(lf), &lf);
            LONG base = lf.lfHeight;
            lf.lfWeight = FW_BOLD;
            lf.lfHeight = base * 22 / 9;
            v.hero = CreateFontIndirectW(&lf);
            lf.lfHeight = base * 20 / 9;
            v.title = CreateFontIndirectW(&lf);
            ApplyWindowTheme(h, P());
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT:
            DoubleBufferedPaint(h, PaintReview);
            return 0;
        case WM_SIZE:
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        case WM_GETMINMAXINFO:
            reinterpret_cast<MINMAXINFO*>(lp)->ptMinTrackSize = {S(740), S(780)};
            return 0;
        case WM_MOUSEMOVE: {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            int hover = -1, hoverRec = -1;
            for (size_t i = 0; i < v.tips.size(); ++i)
                if (PtInRect(&v.tips[i].first, pt)) hover = (int)i;
            if (v.tab == 1 && PtInRect(&v.listRect, pt)) {
                int yAt = v.listRect.top - v.scroll;
                for (size_t i = 0; i < v.recent.size(); ++i) {
                    int rh = v.recent[i].isDate ? S(28) : S(44);
                    if (!v.recent[i].isDate && pt.y >= yAt && pt.y < yAt + rh) { hoverRec = (int)i; break; }
                    yAt += rh;
                }
            }
            bool link = PtInRect(&v.prev, pt) || PtInRect(&v.next, pt) || PtInRect(&v.allTime, pt) ||
                        PtInRect(&v.tabOverview, pt) || PtInRect(&v.tabRecent, pt) ||
                        PtInRect(&v.importLink, pt) || PtInRect(&v.leanLink, pt) || hoverRec >= 0;
            if (!link) {
                for (const auto& yl : v.yearLinks)
                    if (PtInRect(&yl.first, pt)) { link = true; break; }
            }
            if (!link) {
                for (const auto& pl : v.playLinks)
                    if (PtInRect(&pl.first, pt)) { link = true; break; }
            }
            SetCursor(LoadCursorW(nullptr, link ? IDC_HAND : IDC_ARROW));
            if (hover != v.hoverTip || hoverRec != v.hoverRecent) {
                v.hoverTip = hover;
                v.hoverRecent = hoverRec;
                InvalidateRect(h, nullptr, FALSE);
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, h, 0};
                TrackMouseEvent(&tme);
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            v.hoverTip = -1;
            v.hoverRecent = -1;
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        case WM_MOUSEWHEEL:
            if (v.tab == 1) {
                int totalH = 0;
                for (const auto& r : v.recent) totalH += r.isDate ? S(28) : S(44);
                int maxScroll = std::max(0, totalH - (int)(v.listRect.bottom - v.listRect.top));
                v.scroll = std::clamp(v.scroll - GET_WHEEL_DELTA_WPARAM(wp) * S(44) * 3 / WHEEL_DELTA, 0, maxScroll);
                v.hoverRecent = -1;
                InvalidateRect(h, nullptr, FALSE);
            }
            return 0;
        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT) return TRUE;
            break;
        case WM_LBUTTONUP: {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            if (PtInRect(&v.tabOverview, pt)) { v.tab = 0; InvalidateRect(h, nullptr, FALSE); return 0; }
            if (PtInRect(&v.tabRecent, pt)) { v.tab = 1; v.scroll = 0; InvalidateRect(h, nullptr, FALSE); return 0; }
            if (PtInRect(&v.importLink, pt)) { ImportPlaybackStatistics(); return 0; }
            if (PtInRect(&v.leanLink, pt)) { ToggleLeanBack(); return 0; }
            for (const auto& pl : v.playLinks) {
                if (PtInRect(&pl.first, pt) && pl.second < g_lib.Count()) {
                    PlayList({pl.second}, 0);
                    return 0;
                }
            }
            int year = v.year;
            if (PtInRect(&v.prev, pt)) year = v.year ? v.year - 1 : CurrentYear();
            else if (PtInRect(&v.next, pt)) year = v.year + 1;
            else if (PtInRect(&v.allTime, pt)) year = 0;
            else {
                for (const auto& yl : v.yearLinks) {
                    if (PtInRect(&yl.first, pt)) { year = yl.second; break; }
                }
            }
            if (year != v.year) {
                v.year = year;
                Recompute();
                InvalidateRect(h, nullptr, FALSE);
            }
            return 0;
        }
        case WM_KEYDOWN: {
            if (wp == VK_ESCAPE) { DestroyWindow(h); return 0; }
            if (wp == VK_TAB) { v.tab = 1 - v.tab; v.scroll = 0; InvalidateRect(h, nullptr, FALSE); return 0; }
            if (v.tab == 1) {
                int totalH = 0;
                for (const auto& r : v.recent) totalH += r.isDate ? S(28) : S(44);
                int page = std::max(S(88), (int)(v.listRect.bottom - v.listRect.top) - S(44));
                int maxScroll = std::max(0, totalH - (int)(v.listRect.bottom - v.listRect.top));
                if (wp == VK_UP) v.scroll = std::max(0, v.scroll - S(44));
                else if (wp == VK_DOWN) v.scroll = std::min(maxScroll, v.scroll + S(44));
                else if (wp == VK_PRIOR) v.scroll = std::max(0, v.scroll - page);
                else if (wp == VK_NEXT) v.scroll = std::min(maxScroll, v.scroll + page);
                else if (wp == VK_HOME) v.scroll = 0;
                else if (wp == VK_END) v.scroll = maxScroll;
                InvalidateRect(h, nullptr, FALSE);
                return 0;
            }
            int year = v.year;
            if (wp == VK_LEFT) year = v.year ? (v.year > FirstYear() ? v.year - 1 : v.year) : CurrentYear();
            else if (wp == VK_RIGHT) year = v.year && v.year < CurrentYear() ? v.year + 1 : v.year;
            else if (wp == VK_HOME) year = 0;
            if (year != v.year) {
                v.year = year;
                Recompute();
                InvalidateRect(h, nullptr, FALSE);
            }
            return 0;
        }
        case WM_NCDESTROY:
            for (HFONT f : {v.hero, v.title})
                if (f) DeleteObject(f);
            v = Review{};
            return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

}  // namespace

void ShowReview(bool recentTab) {
    if (!v.hwnd) {
        RegisterAppClass(kReviewClass, ReviewProc);
        v.tab = recentTab ? 1 : 0;
        v.scroll = 0;
        v.year = CurrentYear();
        Recompute();
        if (!PlayLog().empty() && v.stats.plays == 0) {
            v.year = 0;
            Recompute();
        }
        if (!OpenPlayerView(kReviewClass, L"Listening history", 780, 780)) return;
    } else {
        v.tab = recentTab ? 1 : 0;
        v.scroll = 0;
        Recompute();
        InvalidateRect(v.hwnd, nullptr, FALSE);
    }
    FocusPlayerView(v.hwnd);
}

// ---------------------------------------------------------------------------
// Lean back (View > Lean back, Ctrl+Shift+F): full-window blurred-cover Now Playing view cycling
// personal listening history facts (first heard, peak year, artist/album history, up next) with
// interactive seek, transport, heart, rating, History jump, and F11 fullscreen.

namespace {

const wchar_t kLeanClass[] = L"CordinalLeanBack";

struct LeanBack {
    HWND hwnd = nullptr;
    HFONT bigTitle = nullptr, subFont = nullptr, factFont = nullptr, iconFont = nullptr, artFont = nullptr;
    int artFontSize = 0;
    bool fullscreen = false, seeking = false, adjustingVol = false, hoverSeek = false, hoverVol = false;
    WINDOWPLACEMENT savedPlace{sizeof(WINDOWPLACEMENT)};
    DWORD savedStyle = 0;
    double seekFrac = 0;
    TrackId cachedTrack = kNone;
    const uint32_t* pixels = nullptr;
    Rgb cachedBg = 0, cachedAccent = 0;
    std::vector<std::wstring> facts;
    size_t factIndex = 0;
    ULONGLONG factTick = 0;
    // Hit rectangles updated on paint.
    RECT seekBar{}, volBar{}, btnMute{}, btnShuffle{}, btnRepeat{}, btnPrev{}, btnPlay{}, btnNext{}, btnHeart{}, stars[5]{}, factRect{}, historyLink{}, fullLink{};
    RECT coverRect{}, btnSearch{}, btnLyrics{}, btnShufflePlay{}, btnAddFolder{};
    int hoverBtn = 0;  // 1=prev, 2=play, 3=next, 4=heart, 5=history, 6=full, 7=fact, 8=back, 9=menu, 10..14=stars, 15=queue, 16=search, 17=lyrics, 18=shufflePlay, 19=addFolder, 20=cover, 21=mute, 22=shuffle, 23=repeat
    HWND restore = nullptr, side = nullptr;
    RECT back{}, menu{}, queue{};
    ULONGLONG active = 0;
    bool quiet = false;
    TrackId next = kNone;
    int lastSecond = -1, lastRating = -1, lastVol = -1;
} lb;

TrackId LeanTrack() { return g.playing != kNone ? g.playing : g.resumeTrack; }

int FontLineHeight(HDC dc, HFONT font) {
    HGDIOBJ old = SelectObject(dc, font);
    TEXTMETRICW tm{};
    GetTextMetricsW(dc, &tm);
    SelectObject(dc, old);
    return tm.tmHeight + tm.tmExternalLeading;
}

size_t LeanLibraryCount() {
    if (g.playlists.empty()) return 0;
    return g.playlists[0].items.size();
}

void PlayFromLibrary() {
    if (g.playing != kNone || g.resumeTrack != kNone) {
        TogglePause();
        return;
    }
    int pl = -1;
    if (g.active >= 0 && g.active < (int)g.playlists.size() && !g.playlists[g.active].items.empty())
        pl = g.active;
    else if (!g.playlists.empty() && !g.playlists[0].items.empty())
        pl = 0;
    if (pl < 0) return;
    const size_t n = g.playlists[pl].items.size();
    const int idx = (int)(GetTickCount64() % n);
    PlayTrack(pl, idx, true);
}

void EnsureArtFont(int side) {
    const int want = std::clamp(side / 3, S(36), S(140));
    if (lb.artFont && lb.artFontSize == want) return;
    if (lb.artFont) DeleteObject(lb.artFont);
    LOGFONTW lf{};
    GetObjectW(g.font, sizeof(lf), &lf);
    lf.lfHeight = -want;
    lf.lfWeight = FW_NORMAL;
    lb.artFont = CreateFontIndirectW(&lf);
    lb.artFontSize = want;
}

std::wstring FormatBadge(const Track& t) {
    std::wstring s = CodecName(t.codec);
    if (t.sampleRate) {
        wchar_t sr[32];
        if (t.sampleRate % 1000 == 0) swprintf_s(sr, L"%u kHz", t.sampleRate / 1000);
        else swprintf_s(sr, L"%.1f kHz", t.sampleRate / 1000.0);
        if (!s.empty()) s += L" \x00B7 ";
        s += sr;
    }
    if (t.bitrate) {
        if (!s.empty()) s += L" \x00B7 ";
        s += std::to_wstring(t.bitrate) + L" kbps";
    }
    return s;
}

void RebuildLeanFacts(TrackId id) {
    lb.facts.clear();
    lb.next = kNone;
    lb.factIndex = 0;
    lb.factTick = GetTickCount64();
    if (id == kNone || !g_lib.Contains(id)) {
        lb.facts.push_back(L"Play a song to see its personal listening history here.");
        return;
    }
    const uint32_t now = UnixNow();
    const Track& t = g_lib[id];
    const HistoryFacts tf = TrackHistoryFacts(id, now);
    if (tf.plays > 0) {
        std::wstring line = L"This song: first heard " + std::to_wstring(tf.firstYear) + L" \x00B7 " +
                            Grouped(tf.plays) + (tf.plays == 1 ? L" play" : L" plays");
        if (tf.peakYear && tf.peakYear != tf.firstYear) line += L" (peak " + std::to_wstring(tf.peakYear) + L")";
        if (tf.seconds >= 60) line += L" \x00B7 " + Hours(tf.seconds) + L" listened";
        lb.facts.push_back(std::move(line));
    } else if (t.playCount > 0) {
        lb.facts.push_back(L"This song: " + Grouped(t.playCount) + (t.playCount == 1 ? L" play" : L" plays"));
    } else {
        lb.facts.push_back(L"First listen \x2014 brand new to your play log");
    }
    StringPool::Handle artist = t.artist ? t.artist : t.albumArtist;
    if (artist) {
        const HistoryFacts af = ArtistHistoryFacts(artist, now);
        if (af.plays > 0) {
            std::wstring line = g_lib.Str(artist) + L": " + Grouped(af.plays) +
                                (af.plays == 1 ? L" play" : L" plays") + L" since " + std::to_wstring(af.firstYear);
            if (af.peakYear && af.peakYear != af.firstYear) line += L" (peak " + std::to_wstring(af.peakYear) + L")";
            if (af.seconds >= 60) line += L" \x00B7 " + Hours(af.seconds);
            lb.facts.push_back(std::move(line));
        }
    }
    if (t.album) {
        StringPool::Handle aa = t.albumArtist ? t.albumArtist : t.artist;
        const HistoryFacts al = AlbumHistoryFacts(t.album, aa, now);
        if (al.plays > 0) {
            std::wstring line = g_lib.Str(t.album) + L": " + Grouped(al.plays) +
                                (al.plays == 1 ? L" play" : L" plays") + L" since " + std::to_wstring(al.firstYear);
            if (al.seconds >= 60) line += L" \x00B7 " + Hours(al.seconds);
            lb.facts.push_back(std::move(line));
        }
    }
}

void PaintLeanBack(HDC dc, RECT rc) {
    const TrackId id = LeanTrack();
    if (lb.cachedTrack != id || lb.facts.empty()) RebuildLeanFacts(id);
    lb.cachedTrack = id;
    lb.cachedBg = P().bg;
    lb.cachedAccent = P().accent;
    lb.pixels = ArtLoaded() && g.artFor == id && !g.art.Empty() ? g.art.pixels.data() : nullptr;
    DrawPlayerBackdrop(dc, rc);
    SetBkMode(dc, TRANSPARENT);

    const Palette& p = P();
    const int w = rc.right - rc.left, h = rc.bottom - rc.top;
    lb.btnShufflePlay = lb.btnAddFolder = lb.coverRect = lb.seekBar = lb.btnPrev = lb.btnPlay = lb.btnNext =
        lb.btnHeart = lb.btnMute = lb.btnShuffle = lb.btnRepeat = lb.volBar = lb.factRect = lb.btnSearch =
            lb.btnLyrics = lb.back = lb.menu = lb.queue = lb.historyLink = lb.fullLink = {};
    for (RECT& s : lb.stars) s = {};

    const int pillH = std::max(S(28), FontLineHeight(dc, g.font) + S(10));
    const int topY = S(14);
    int rx = w - S(18);
    auto topLink = [&](const std::wstring& label, RECT& out, int hoverId, bool active = false) {
        int lw = TextWidth(dc, label, g.font) + S(20);
        out = {rx - lw, topY, rx, topY + pillH};
        const bool hot = lb.hoverBtn == hoverId;
        const COLORREF bg = active ? Ref(p.accent) : (hot ? Ref(p.surface2) : Ref(p.surface));
        const COLORREF bd = active ? Ref(p.accent) : (hot ? Ref(p.accent2) : Ref(p.border));
        const COLORREF fg = active ? Ref(TextOn(p.accent)) : (hot ? TextColor() : Ref(p.sub));
        DrawPill(dc, out, label, g.font, bg, bd, fg);
        rx -= lw + S(8);
    };
    const bool showChrome = !lb.quiet || id == kNone;
    if (showChrome) {
        topLink(L"Back", lb.back, 8);
        if (w > S(640)) topLink(lb.fullscreen ? L"Exit fullscreen" : L"Fullscreen", lb.fullLink, 6, lb.fullscreen);
        topLink(L"History", lb.historyLink, 5);
        topLink(L"Lyrics", lb.btnLyrics, 17, LeanLyrics());
        topLink(L"Up next", lb.queue, 15, lb.side && lb.side == UpNextPanel());
        topLink(L"Search", lb.btnSearch, 16);
        topLink(L"Menu", lb.menu, 9);
    }

    const int titleH = FontLineHeight(dc, lb.bigTitle) + S(8);
    const int subH = FontLineHeight(dc, lb.subFont) + S(6);
    const int badgeH = FontLineHeight(dc, g.font) + S(4);
    const int factH = FontLineHeight(dc, lb.factFont) + S(8);

    // Clean, actionable centered state when nothing is loaded or playing.
    if (id == kNone) {
        const size_t libCount = LeanLibraryCount();
        const int emb = S(96);
        const int actH = std::max(S(38), FontLineHeight(dc, lb.factFont) + S(16));
        const int totalH = emb + S(20) + titleH + S(4) + subH + S(22) + actH;
        const int cx = w / 2;
        int y = std::max(topY + pillH + S(20), (h - totalH) / 2);

        RECT box{cx - emb / 2, y, cx + emb / 2, y + emb};
        EnsureArtFont(emb);
        DrawPill(dc, box, L"\x266B", lb.artFont, Ref(p.surface2), Ref(p.border), Ref(p.accent));
        y += emb + S(20);

        const std::wstring heading = libCount ? L"Ready to listen" : L"No music yet";
        Text(dc, heading, {S(24), y, w - S(24), y + titleH}, lb.bigTitle, TextColor(),
             DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        y += titleH + S(4);

        const std::wstring note = libCount
            ? (Grouped(libCount) + (libCount == 1 ? L" track ready to play" : L" tracks ready to play"))
            : L"Add a folder of music to start listening.";
        Text(dc, note, {S(24), y, w - S(24), y + subH}, lb.subFont, SubColor(),
             DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        y += subH + S(22);

        if (libCount) {
            const std::wstring playLbl = L"\x25B6  Shuffle & play";
            const std::wstring searchLbl = L"Search music";
            const int pw = TextWidth(dc, playLbl, lb.factFont) + S(36);
            const int sw = TextWidth(dc, searchLbl, lb.factFont) + S(32);
            const int gap = S(12);
            int bx = cx - (pw + gap + sw) / 2;
            lb.btnShufflePlay = {bx, y, bx + pw, y + actH};
            DrawPill(dc, lb.btnShufflePlay, playLbl, lb.factFont,
                     Ref(lb.hoverBtn == 18 ? p.accent2 : p.accent),
                     Ref(lb.hoverBtn == 18 ? p.accent2 : p.accent), Ref(TextOn(p.accent)));
            bx += pw + gap;
            lb.btnSearch = {bx, y, bx + sw, y + actH};
            DrawPill(dc, lb.btnSearch, searchLbl, lb.factFont,
                     Ref(lb.hoverBtn == 16 ? p.surface2 : p.surface),
                     Ref(lb.hoverBtn == 16 ? p.accent2 : p.border), TextColor());
        } else {
            const std::wstring addLbl = L"Add music folder...";
            const int aw = TextWidth(dc, addLbl, lb.factFont) + S(36);
            lb.btnAddFolder = {cx - aw / 2, y, cx + aw / 2, y + actH};
            DrawPill(dc, lb.btnAddFolder, addLbl, lb.factFont,
                     Ref(lb.hoverBtn == 19 ? p.accent2 : p.accent),
                     Ref(lb.hoverBtn == 19 ? p.accent2 : p.accent), Ref(TextOn(p.accent)));
        }
        return;
    }

    const auto l = ui::ListeningLayout(MulDiv(w, 96, g.dpi), MulDiv(h, 96, g.dpi));
    const int cx = S(l.center), textW = std::max(1, S(l.textWidth));
    RECT coverBox{S(l.x), S(l.y), S(l.x + l.side), S(l.y + l.side)};
    lb.coverRect = coverBox;
    if (l.side > 0) {
        RECT frame{coverBox.left - 1, coverBox.top - 1, coverBox.right + 1, coverBox.bottom + 1};
        FillSolid(dc, frame, Ref(lb.hoverBtn == 20 ? p.accent2 : p.border));
        if (lb.pixels) {
            DrawCoverArt(dc, coverBox, g.art);
        } else {
            FillSolid(dc, coverBox, Ref(p.surface2));
            EnsureArtFont(coverBox.right - coverBox.left);
            Text(dc, L"\x266B", coverBox, lb.artFont, Ref(p.sub), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
    }
    int y = S(l.titleY);

    // Track title, artist — album, and audio format badge.
    std::wstring title = L"Nothing playing", sub, badge;
    bool fav = false;
    uint8_t rating = 0;
    if (g_lib.Contains(id)) {
        const Track& t = g_lib[id];
        title = t.title ? g_lib.Str(t.title) : g_lib.Str(t.file);
        StringPool::Handle artist = t.artist ? t.artist : t.albumArtist;
        if (artist) sub = g_lib.Str(artist);
        if (t.album) {
            if (!sub.empty()) sub += L"  \x2014  ";
            sub += g_lib.Str(t.album);
        }
        if (t.date) sub += L" (" + g_lib.Str(t.date).substr(0, 4) + L")";
        badge = FormatBadge(t);
        fav = g_lib.Favorite(id);
        rating = t.rating;
    }
    Text(dc, title, {cx - textW / 2, y, cx + textW / 2, y + titleH}, lb.bigTitle, TextColor(),
         DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    y += titleH + S(2);
    if (!sub.empty()) {
        Text(dc, sub, {cx - textW / 2, y, cx + textW / 2, y + subH}, lb.subFont, SubColor(),
             DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        y += subH + S(2);
    }
    if (!l.compact && !badge.empty()) {
        if (!lb.quiet) Text(dc, badge, {cx - textW / 2, y, cx + textW / 2, y + badgeH}, g.font, Ref(p.faint),
             DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        y += badgeH + S(4);
    }

    if (!lb.facts.empty() && (h >= S(320) || lb.quiet)) {
        lb.factRect = {cx - textW / 2, y, cx + textW / 2, y + factH};
        Text(dc, lb.facts[lb.factIndex % lb.facts.size()], lb.factRect, lb.factFont,
             lb.hoverBtn == 7 ? Ref(p.accent) : SubColor(), DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        y += factH + S(8);
    } else lb.factRect = {};
    if (lb.quiet) return;

    // Seek bar + elapsed / total time + thumb on hover/drag.
    const int barW = std::min(textW, S(540));
    const int barL = cx - barW / 2, barR = cx + barW / 2;
    const double dur = CurrentDuration();
    const double pos = lb.seeking ? lb.seekFrac * dur : g.engine.Position();
    const double frac = (dur > 0 && g.playing != kNone) ? std::clamp(pos / dur, 0.0, 1.0) : 0.0;
    lb.seekBar = {barL, y, barR, y + S(20)};
    Bar(dc, {barL, y + S(7), barR, y + S(13)}, Ref(p.border));
    int fillW = (int)std::lround(barW * frac);
    if (fillW > 0) Bar(dc, {barL, y + S(7), barL + fillW, y + S(13)}, Ref(p.accent));
    if (lb.seeking || lb.hoverSeek)
        FillCircle(dc, barL + fillW, y + S(10), S(7), Ref(p.accent2), TextColor());
    const int timeH = FontLineHeight(dc, g.font) + S(2);
    Text(dc, FormatDuration(pos), {barL, y + S(18), barL + S(70), y + S(18) + timeH}, g.font, SubColor(), DT_LEFT | DT_SINGLELINE);
    Text(dc, FormatDuration(dur), {barR - S(70), y + S(18), barR, y + S(18) + timeH}, g.font, SubColor(), DT_RIGHT | DT_SINGLELINE);
    y += S(20) + timeH + S(12);

    // Transport controls (Shuffle / Prev / Play-Pause / Next / Heart / Repeat).
    auto ctrl = [&](RECT& r, const wchar_t* glyph, int x0, int y0, int sz, bool primary, bool active, int hoverId, COLORREF col) {
        r = {x0, y0, x0 + sz, y0 + sz};
        if (primary) {
            COLORREF bg = Ref(lb.hoverBtn == hoverId ? p.accent2 : p.accent);
            FillRounded(dc, r, bg, bg, sz / 2);
            Text(dc, glyph, r, lb.iconFont, Ref(TextOn(p.accent)), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        } else {
            if (lb.hoverBtn == hoverId || active) {
                COLORREF bg = active ? Ref(p.surface2) : Ref(p.surface);
                COLORREF bd = active ? Ref(p.accent) : Ref(p.border);
                FillRounded(dc, r, bg, bd, sz / 2);
            }
            Text(dc, glyph, r, lb.iconFont, col, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
    };
    const int btnSz = S(40), playSz = S(52);
    const int rowY = y + (playSz - btnSz) / 2;
    const bool playing = g.playing != kNone && !g.engine.Paused();
    const bool shufOn = g.shuffle != kShuffleOff;
    const bool repOn = g.repeat != Repeat::Off;
    ctrl(lb.btnPlay, playing ? L"\x275A\x275A" : L"\x25B6", cx - playSz / 2, y, playSz, true, false, 2, TextColor());
    ctrl(lb.btnPrev, L"\x23EE", cx - playSz / 2 - S(12) - btnSz, rowY, btnSz, false, false, 1, TextColor());
    ctrl(lb.btnShuffle, L"\x292E", cx - playSz / 2 - S(12) - btnSz - S(10) - btnSz, rowY, btnSz, false, shufOn, 22,
         shufOn ? Ref(p.accent) : SubColor());
    ctrl(lb.btnNext, L"\x23ED", cx + playSz / 2 + S(12), rowY, btnSz, false, false, 3, TextColor());
    ctrl(lb.btnHeart, fav ? L"\x2665" : L"\x2661", cx + playSz / 2 + S(12) + btnSz + S(10), rowY, btnSz, false, false, 4,
         fav ? Ref(p.accent) : SubColor());
    ctrl(lb.btnRepeat, g.repeat == Repeat::One ? L"\x27F3" : L"\x21BB",
         cx + playSz / 2 + S(12) + btnSz * 2 + S(20), rowY, btnSz, false, repOn, 23,
         repOn ? Ref(p.accent) : SubColor());

    // Five clickable rating stars.
    const int starW = S(24), starH = std::max(S(26), FontLineHeight(dc, lb.subFont) + S(4));
    const int starX = cx - starW * 5 / 2;
    y += playSz + S(8);
    const int filledStars = (rating + 1) / 2;
    for (int i = 0; i < 5; ++i) {
        lb.stars[i] = {starX + i * starW, y, starX + (i + 1) * starW, y + starH};
        bool lit = i < filledStars || (lb.hoverBtn >= 10 && i <= lb.hoverBtn - 10);
        Text(dc, lit ? L"\x2605" : L"\x2606", lb.stars[i], lb.subFont, lit ? Ref(p.amber) : SubColor(),
             DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    // Volume control row (mute button + draggable bar + percentage).
    y += starH + S(10);
    if (g.softwareVolume) {
        const int volPct = std::clamp(g.volumePercent, 0, 100);
        const int muteSz = S(28), vbarW = std::min(S(180), std::max(S(100), barW / 2)), pctW = S(42);
        const int totalVW = muteSz + S(8) + vbarW + S(8) + pctW;
        const int vx = cx - totalVW / 2;
        lb.btnMute = {vx, y, vx + muteSz, y + muteSz};
        if (lb.hoverBtn == 21) FillRounded(dc, lb.btnMute, Ref(p.surface2), Ref(p.border), muteSz / 2);
        Text(dc, volPct == 0 ? L"\U0001F507" : L"\U0001F50A", lb.btnMute, g.font,
             volPct == 0 ? Ref(p.accent) : SubColor(), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        const int vl = vx + muteSz + S(8), vr = vl + vbarW, vy = y + muteSz / 2;
        lb.volBar = {vl, y, vr, y + muteSz};
        Bar(dc, {vl, vy - S(2), vr, vy + S(2)}, Ref(p.border));
        int vfill = (int)std::lround(vbarW * volPct / 100.0);
        if (vfill > 0) Bar(dc, {vl, vy - S(2), vl + vfill, vy + S(2)}, Ref(p.accent));
        const int vrKnob = (lb.adjustingVol || lb.hoverVol) ? S(6) : S(4);
        FillCircle(dc, vl + vfill, vy, vrKnob, Ref(lb.adjustingVol || lb.hoverVol ? p.accent2 : p.accent), Ref(p.bg));
        Text(dc, std::to_wstring(volPct) + L"%", {vr + S(8), y, vr + S(8) + pctW, y + muteSz}, g.font,
             SubColor(), DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    } else {
        lb.btnMute = lb.volBar = {};
    }
}

void ToggleLeanFullscreen() {
    HWND h = g.hwnd;
    if (!lb.fullscreen) {
        lb.savedStyle = (DWORD)GetWindowLongPtrW(h, GWL_STYLE);
        GetWindowPlacement(h, &lb.savedPlace);
        MONITORINFO mi{sizeof(mi)};
        GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTOPRIMARY), &mi);
        SetWindowLongPtrW(h, GWL_STYLE, lb.savedStyle & ~WS_OVERLAPPEDWINDOW);
        SetWindowPos(h, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top,
                     mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top,
                     SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        lb.fullscreen = true;
    } else {
        SetWindowLongPtrW(h, GWL_STYLE, lb.savedStyle);
        SetWindowPlacement(h, &lb.savedPlace);
        SetWindowPos(h, nullptr, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        lb.fullscreen = false;
    }
    InvalidateRect(h, nullptr, FALSE);
}

int LeanHit(POINT pt) {
    const TrackId id = LeanTrack();
    if (lb.quiet && id != kNone) return 0;
    if (PtInRect(&lb.back, pt)) return 8;
    if (PtInRect(&lb.menu, pt)) return 9;
    if (PtInRect(&lb.btnSearch, pt)) return 16;
    if (PtInRect(&lb.queue, pt)) return 15;
    if (PtInRect(&lb.btnLyrics, pt)) return 17;
    if (PtInRect(&lb.historyLink, pt)) return 5;
    if (PtInRect(&lb.fullLink, pt)) return 6;
    if (id == kNone) {
        if (PtInRect(&lb.btnShufflePlay, pt)) return 18;
        if (PtInRect(&lb.btnAddFolder, pt)) return 19;
        return 0;
    }
    if (PtInRect(&lb.btnPrev, pt)) return 1;
    if (PtInRect(&lb.btnPlay, pt)) return 2;
    if (PtInRect(&lb.btnNext, pt)) return 3;
    if (PtInRect(&lb.btnHeart, pt)) return 4;
    if (PtInRect(&lb.btnMute, pt)) return 21;
    if (PtInRect(&lb.btnShuffle, pt)) return 22;
    if (PtInRect(&lb.btnRepeat, pt)) return 23;
    if (PtInRect(&lb.factRect, pt)) return 7;
    if (PtInRect(&lb.coverRect, pt)) return 20;
    for (int i = 0; i < 5; ++i)
        if (PtInRect(&lb.stars[i], pt)) return 10 + i;
    return 0;
}

LRESULT CALLBACK LeanBackProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_MOUSEMOVE || msg == WM_KEYDOWN || msg == WM_LBUTTONDOWN) {
        lb.active = GetTickCount64();
        if (lb.quiet) {
            lb.quiet = false;
            InvalidateRect(h, nullptr, FALSE);
            UpdateWindow(h);
        }
    }
    switch (msg) {
        case WM_CREATE: {
            lb.hwnd = h;
            lb.active = GetTickCount64();
            LOGFONTW lf{};
            GetObjectW(g.font, sizeof(lf), &lf);
            LONG base = lf.lfHeight;
            lf.lfWeight = FW_BOLD;
            lf.lfHeight = base * 26 / 9;
            lb.bigTitle = CreateFontIndirectW(&lf);
            lf.lfWeight = FW_NORMAL;
            lf.lfHeight = base * 14 / 9;
            lb.subFont = CreateFontIndirectW(&lf);
            lf.lfHeight = base * 12 / 9;
            lb.factFont = CreateFontIndirectW(&lf);
            wcscpy_s(lf.lfFaceName, L"Segoe UI Symbol");
            lf.lfHeight = base * 16 / 9;
            lb.iconFont = CreateFontIndirectW(&lf);
            ApplyWindowTheme(h, P());
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT:
            DoubleBufferedPaint(h, PaintLeanBack);
            return 0;
        case WM_SIZE:
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        case WM_GETMINMAXINFO:
            reinterpret_cast<MINMAXINFO*>(lp)->ptMinTrackSize = {S(640), S(500)};
            return 0;
        case WM_MOUSEMOVE: {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            if (lb.seeking && lb.seekBar.right > lb.seekBar.left) {
                lb.seekFrac = std::clamp((double)(pt.x - lb.seekBar.left) / (lb.seekBar.right - lb.seekBar.left), 0.0, 1.0);
                InvalidateRect(h, nullptr, FALSE);
                return 0;
            }
            if (lb.adjustingVol && g.softwareVolume && lb.volBar.right > lb.volBar.left) {
                int pct = (int)std::lround(std::clamp((double)(pt.x - lb.volBar.left) / (lb.volBar.right - lb.volBar.left), 0.0, 1.0) * 100.0);
                SetVolumePercent(pct);
                InvalidateRect(h, nullptr, FALSE);
                return 0;
            }
            int hit = LeanHit(pt);
            bool onBar = PtInRect(&lb.seekBar, pt) != FALSE;
            bool onVol = PtInRect(&lb.volBar, pt) != FALSE;
            SetCursor(LoadCursorW(nullptr, (hit || onBar || onVol) ? IDC_HAND : IDC_ARROW));
            if (hit != lb.hoverBtn || onBar != lb.hoverSeek || onVol != lb.hoverVol) {
                lb.hoverBtn = hit;
                lb.hoverSeek = onBar;
                lb.hoverVol = onVol;
                InvalidateRect(h, nullptr, FALSE);
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, h, 0};
                TrackMouseEvent(&tme);
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            lb.hoverBtn = 0;
            lb.hoverSeek = false;
            lb.hoverVol = false;
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT) return TRUE;
            break;
        case WM_LBUTTONDOWN: {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            if (PtInRect(&lb.seekBar, pt) && g.playing != kNone && CurrentDuration() > 0 && lb.seekBar.right > lb.seekBar.left) {
                lb.seeking = true;
                lb.seekFrac = std::clamp((double)(pt.x - lb.seekBar.left) / (lb.seekBar.right - lb.seekBar.left), 0.0, 1.0);
                g.engine.Seek(lb.seekFrac * CurrentDuration());
                SetCapture(h);
                InvalidateRect(h, nullptr, FALSE);
            } else if (PtInRect(&lb.volBar, pt) && g.softwareVolume && lb.volBar.right > lb.volBar.left) {
                lb.adjustingVol = true;
                int pct = (int)std::lround(std::clamp((double)(pt.x - lb.volBar.left) / (lb.volBar.right - lb.volBar.left), 0.0, 1.0) * 100.0);
                SetVolumePercent(pct);
                SetCapture(h);
                InvalidateRect(h, nullptr, FALSE);
            }
            return 0;
        }
        case WM_LBUTTONUP: {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            if (lb.seeking) {
                lb.seeking = false;
                ReleaseCapture();
                if (g.playing != kNone && CurrentDuration() > 0) g.engine.Seek(lb.seekFrac * CurrentDuration());
                InvalidateRect(h, nullptr, FALSE);
                return 0;
            }
            if (lb.adjustingVol) {
                lb.adjustingVol = false;
                ReleaseCapture();
                InvalidateRect(h, nullptr, FALSE);
                return 0;
            }
            int hit = LeanHit(pt);
            TrackId id = LeanTrack();
            if (hit == 1) Previous();
            else if (hit == 2 || hit == 20) TogglePause();
            else if (hit == 3) Next();
            else if (hit == 4 && id != kNone) ToggleFavorites({id});
            else if (hit == 5) ShowReview();
            else if (hit == 8) { DestroyWindow(h); return 0; }
            else if (hit == 9) ShowCommandPalette();
            else if (hit == 16) ShowQuickPick(false);
            else if (hit == 15) LeanPanelCommand(IDM_QUEUE_SHOW);
            else if (hit == 17) LeanPanelCommand(IDM_LYRICS);
            else if (hit == 18) PlayFromLibrary();
            else if (hit == 19) OnCommand(IDM_ADD_FOLDER, 0, nullptr);
            else if (hit == 21) ToggleMute();
            else if (hit == 22) SetShuffle((g.shuffle + 1) % kShuffleCount);
            else if (hit == 23) OnCommand(IDC_REPEAT, 0, nullptr);
            else if (hit == 6) ToggleLeanFullscreen();
            else if (hit == 7 && !lb.facts.empty()) {
                lb.factIndex = (lb.factIndex + 1) % lb.facts.size();
                lb.factTick = GetTickCount64();
            } else if (hit >= 10 && hit <= 14 && id != kNone && g_lib.Contains(id)) {
                uint8_t want = (uint8_t)((hit - 9) * 2);
                SetRating({id}, g_lib[id].rating == want ? 0 : want);
            }
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        case WM_LBUTTONDBLCLK:
            if (!LeanHit({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)})) ToggleLeanFullscreen();
            return 0;
        case WM_CAPTURECHANGED:
            lb.seeking = false;
            lb.adjustingVol = false;
            return 0;
        case WM_MOUSEWHEEL:
            if (g.softwareVolume) SetVolumePercent(g.volumePercent + (GET_WHEEL_DELTA_WPARAM(wp) > 0 ? 5 : -5));
            return 0;
        case WM_KEYDOWN: {
            bool ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0;
            if (!ctrl && wp >= '0' && wp <= '5' && g_lib.Contains(LeanTrack())) {
                SetRating({LeanTrack()}, (uint8_t)((wp - '0') * 2));
                return 0;
            }
            switch (wp) {
                case VK_ESCAPE: if (!LeanPanelCommand(IDCANCEL)) DestroyWindow(h); return 0;
                case VK_F11: ToggleLeanFullscreen(); return 0;
                case VK_SPACE: PlayFromLibrary(); break;
                case 'L': if (!ctrl && !shift) LeanPanelCommand(IDM_LYRICS); break;
                case 'Q': case 'U': if (!ctrl && !shift) LeanPanelCommand(IDM_QUEUE_SHOW); break;
                case 'K': if (ctrl) { ShowQuickPick(false); return 0; } break;
                case VK_LEFT:
                    if (ctrl) Previous();
                    else if (g.playing != kNone) g.engine.Seek(std::max(0.0, g.engine.Position() - 5.0));
                    break;
                case VK_RIGHT:
                    if (ctrl) Next();
                    else if (g.playing != kNone && CurrentDuration() > 0)
                        g.engine.Seek(std::min(CurrentDuration(), g.engine.Position() + 5.0));
                    break;
                case VK_UP:
                    if (!lb.facts.empty()) {
                        lb.factIndex = (lb.factIndex + lb.facts.size() - 1) % lb.facts.size();
                        lb.factTick = GetTickCount64();
                    }
                    break;
                case VK_DOWN:
                    if (!lb.facts.empty()) {
                        lb.factIndex = (lb.factIndex + 1) % lb.facts.size();
                        lb.factTick = GetTickCount64();
                    }
                    break;
                case 'H':
                    if (TrackId id = LeanTrack(); id != kNone) ToggleFavorites({id});
                    break;
                case 'F':
                    if (ctrl && shift) { DestroyWindow(h); return 0; }
                    break;
            }
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        case WM_NCDESTROY: {
            for (HFONT f : {lb.bigTitle, lb.subFont, lb.factFont, lb.iconFont, lb.artFont})
                if (f) DeleteObject(f);
            if (lb.fullscreen && !g.closing) ToggleLeanFullscreen();
            HWND restore = lb.restore;
            lb = LeanBack{};
            if (!g.closing) {
                SyncMenuBar();
                Layout();
                if (IsWindowVisible(restore)) SetFocus(restore);
            }
            return 0;
        }
    }
    return DefWindowProcW(h, msg, wp, lp);
}

}  // namespace

HWND LeanBackWindow() { return lb.hwnd; }

void ToggleLeanBack() {
    if (lb.hwnd) {
        if (v.hwnd && GetFocus() == v.hwnd) {
            SendMessageW(v.hwnd, WM_CLOSE, 0, 0);
            SetFocus(lb.hwnd);
            return;
        }
        DestroyWindow(lb.hwnd);
        return;
    }
    RegisterAppClass(kLeanClass, LeanBackProc, CS_DBLCLKS);
    lb.restore = GetFocus();
    if (!CreateWindowExW(0, kLeanClass, L"Now playing", WS_CHILD | WS_CLIPSIBLINGS, 0, 0, 0, 0,
                         g.hwnd, nullptr, g.inst, nullptr)) return;
    SyncMenuBar();
    RaisePlayerLayer(lb.hwnd);
    SizeLeanPanel();
    SetFocus(lb.hwnd);
}

void SizeLeanPanel() {
    if (!lb.hwnd) return;
    RECT r{};
    GetClientRect(g.hwnd, &r);
    int split = lb.side ? std::min<int>(S(ui::kPanelWidth), r.right / 2) : 0;
    SetWindowPos(lb.hwnd, nullptr, 0, 0, r.right - split, r.bottom, SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    if (lb.side)
        SetWindowPos(lb.side, lb.hwnd, r.right - split, 0, split, r.bottom, SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

bool LeanLyrics() { return lb.side && lb.side == GetDlgItem(g.hwnd, IDC_LYRICS); }

bool LeanPanelCommand(int id) {
    if (!lb.hwnd || (id != IDM_QUEUE_SHOW && id != IDM_LYRICS && id != IDCANCEL)) return false;
    HWND side = id == IDM_QUEUE_SHOW ? UpNextPanel() : id == IDM_LYRICS ? GetDlgItem(g.hwnd, IDC_LYRICS) : nullptr;
    if (!side && !lb.side) return false;
    lb.side = lb.side == side ? nullptr : side;
    lb.active = GetTickCount64();
    lb.quiet = false;
    Layout();
    if (LeanLyrics()) LyricsTrackChanged();
    if (lb.side && lb.side == UpNextPanel()) FocusQueue();
    else SetFocus(lb.side ? lb.side : lb.hwnd);
    return true;
}

void LeanBackTick() {
    if (!lb.hwnd || !IsWindowVisible(lb.hwnd)) return;
    ULONGLONG now = GetTickCount64();
    const bool rotate = lb.facts.size() > 1 && now - lb.factTick >= 12000;
    if (rotate) {
        lb.factIndex = (lb.factIndex + 1) % lb.facts.size();
        lb.factTick = now;
    }
    TrackId id = LeanTrack();
    bool quiet = id != kNone && !lb.side && !lb.seeking && !lb.adjustingVol && now - lb.active >= ui::kLeanIdleMs;
    int sec = quiet || g.playing == kNone ? -1 : (int)(g.engine.Position() * 4) * 2 + (int)g.engine.Paused();
    const int volState = g.volumePercent;
    const int rating = g_lib.Contains(id) ? g_lib[id].rating * 2 + (int)g_lib.Favorite(id) : -1;
    TrackId next = NextInQueue();
    if (!g_lib.Contains(next)) next = kNone;
    bool update = next != lb.next;
    if (update && id == lb.cachedTrack) {
        if (lb.next != kNone && !lb.facts.empty()) lb.facts.pop_back();
        if (next != kNone && g_lib.Contains(next)) lb.facts.push_back(L"Up next: " + TrackName(next));
        lb.next = next;
    }
    if (update || quiet != lb.quiet || sec != lb.lastSecond || rating != lb.lastRating || volState != lb.lastVol ||
        id != lb.cachedTrack || lb.pixels != (ArtLoaded() && g.artFor == id && !g.art.Empty() ? g.art.pixels.data() : nullptr) ||
        lb.cachedBg != P().bg || lb.cachedAccent != P().accent || rotate) {
        lb.quiet = quiet;
        lb.lastSecond = sec;
        lb.lastRating = rating;
        lb.lastVol = volState;
        InvalidateRect(lb.hwnd, nullptr, FALSE);
    }
}

}  // namespace app
