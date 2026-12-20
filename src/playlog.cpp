// The play log implementation: recording events, the local-calendar helpers, the statistics the
// year-in-review view and auto-playlist rules read, and the library.cdb section codec.
#include "sort.h"
#include "playlog.h"

#include "sections.h"
#include "track_set.h"

#include <algorithm>
#include <climits>
#include <ctime>
#include <unordered_map>

namespace {

std::vector<PlayEvent> g_log;
bool modelDirty = true;
struct ListeningCounts { double plays = 0, earlySkips = 0; };  // each weighed against its moment
TrackIdMap<ListeningCounts> listeningCounts;
std::unordered_map<uint64_t, uint32_t> nextCounts;

// Civil date to days since 1970-01-01 (proleptic Gregorian calendar).
int64_t DaysFromCivil(int64_t y, int m, int d) {
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const int64_t yoe = y - era * 400;
    const int64_t doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    const int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

struct LocalFields {
    int64_t day;
    int hour, weekday, year, month, mday;  // weekday 0 = Monday
};

// Splits a time into local calendar fields once, for callers that need several of them.
LocalFields LocalFieldsOf(uint32_t time) {
    tm t{};
    __time64_t seconds = time;
    if (_localtime64_s(&t, &seconds) != 0) t = tm{};
    return {DaysFromCivil(t.tm_year + 1900, t.tm_mon + 1, t.tm_mday), t.tm_hour, (t.tm_wday + 6) % 7, t.tm_year + 1900,
            t.tm_mon + 1, t.tm_mday};
}

// The tracks of one artist or album: the best-played track stands for the group.
struct Group {
    TrackId track = UINT32_MAX;
    uint32_t plays = 0, seconds = 0, bestPlays = 0;
    void Add(TrackId id, uint32_t p, uint32_t s) {
        plays += p;
        seconds += s;
        if (track == UINT32_MAX || p > bestPlays) {
            track = id;
            bestPlays = p;
        }
    }
};

// Sorts most-played first (ties by seconds, then by track for determinism) and truncates to topN.
void KeepTop(std::vector<TopEntry>& entries, size_t topN) {
    auto compare = [](const TopEntry& x, const TopEntry& y) {
        if (x.plays != y.plays) return x.plays > y.plays;
        if (x.seconds != y.seconds) return x.seconds > y.seconds;
        return x.track < y.track;
    };
    if (entries.size() > topN) {
        if (topN) std::partial_sort(entries.begin(), entries.begin() + (ptrdiff_t)topN, entries.end(), compare);
        entries.resize(topN);
    } else SortRecords(entries.begin(), entries.end(), compare);
}

}  // namespace

int64_t LocalDay(uint32_t time) { return LocalFieldsOf(time).day; }
int LocalHour(uint32_t time) { return LocalFieldsOf(time).hour; }

void LogPlay(TrackId id, uint32_t time, double seconds, bool counted, bool skip) {
    if (!counted && !skip) return;
    modelDirty = true;
    g_log.push_back({id, time,
        (uint16_t)(seconds >= 0 ? std::min(seconds, 65535.0) : 0.0),  // NaN fails the test and is 0
        (uint8_t)((counted ? PlayEvent::kCounted : 0) | (skip ? PlayEvent::kSkip : 0))});
}

const std::vector<PlayEvent>& PlayLog() { return g_log; }

void SetPlayLog(std::vector<PlayEvent>&& events) { g_log = std::move(events); modelDirty = true; }

size_t MergePlayEvents(const std::vector<PlayEvent>& incoming) {
    if (incoming.empty()) return 0;
    auto keyOf = [](const PlayEvent& e) { return ((uint64_t)e.id << 32) | e.time; };
    std::vector<uint64_t> existing;
    existing.reserve(g_log.size());
    for (const PlayEvent& e : g_log) existing.push_back(keyOf(e));
    SortRecords(existing.begin(), existing.end());
    std::vector<PlayEvent> fresh;
    fresh.reserve(incoming.size());
    for (const PlayEvent& e : incoming) {
        if (!e.flags || e.id == UINT32_MAX) continue;
        if (!std::binary_search(existing.begin(), existing.end(), keyOf(e))) fresh.push_back(e);
    }
    if (fresh.empty()) return 0;
    SortRecords(fresh.begin(), fresh.end(), [](const PlayEvent& a, const PlayEvent& b) {
        return a.time != b.time ? a.time < b.time : a.id < b.id;
    });
    size_t added = 0;
    uint64_t prevKey = UINT64_MAX;
    for (const PlayEvent& e : fresh) {
        uint64_t k = keyOf(e);
        if (added && k == prevKey) continue;
        prevKey = k;
        g_log.push_back(e);
        ++added;
    }
    if (added) {
        SortRecords(g_log.begin(), g_log.end(), [](const PlayEvent& a, const PlayEvent& b) {
            return a.time != b.time ? a.time < b.time : a.id < b.id;
        });
        modelDirty = true;
    }
    return added;
}

bool Follows(const PlayEvent& prior, const PlayEvent& e) {
    int64_t began = (int64_t)e.time - e.seconds;
    return began >= (int64_t)prior.time - 5 && began <= (int64_t)prior.time + 120 && e.time >= prior.time;
}

bool EarlySkip(const PlayEvent& e) {
    return !(e.flags & PlayEvent::kCounted) && (e.flags & PlayEvent::kSkip) && e.seconds < 30;
}

std::vector<ListenMoment> ListenMoments(size_t start) {
    std::vector<ListenMoment> moments;
    if (start >= g_log.size()) return moments;
    moments.reserve(g_log.size() - start);
    for (size_t i = start; i < g_log.size(); ++i) {
        const PlayEvent& e = g_log[i];
        if (!(e.flags & PlayEvent::kCounted)) {
            bool continued = i + 1 < g_log.size() &&
                             (int64_t)g_log[i + 1].time - g_log[i + 1].seconds <= (int64_t)e.time + 600;
            if (!continued) {
                moments.push_back(ListenMoment::Left);
                continue;
            }
        }
        if (i > 0 && Follows(g_log[i - 1], e))
            moments.push_back(EarlySkip(g_log[i - 1]) ? ListenMoment::AfterSkip : ListenMoment::AfterListen);
        else
            moments.push_back(ListenMoment::First);
    }
    return moments;
}

double MomentSkipRate(double skips, double listens, double overall) {
    return std::clamp((skips + 8 * overall) / (listens + 8), 0.02, 0.98);
}

double SkipWorth(double overall, double rate) { return std::clamp(overall / rate, 0.25, 2.5); }

double PlayWorth(double overall, double rate) { return std::clamp((1 - overall) / (1 - rate), 0.25, 2.5); }

std::vector<double> ListeningWeights(const std::vector<TrackId>& candidates, TrackId from) {
    if (modelDirty) {
        listeningCounts.clear();
        nextCounts.clear();
        // Bound memory and let older habits age out.
        size_t start = g_log.size() > 10000 ? g_log.size() - 10000 : 0;
        std::vector<ListenMoment> moments = ListenMoments(start);
        double listens[3] = {}, skips[3] = {}, judged = 0, skipped = 0;
        for (size_t i = start; i < g_log.size(); ++i) {
            ListenMoment moment = moments[i - start];
            if (moment == ListenMoment::Left || g_log[i].id == UINT32_MAX) continue;
            bool early = EarlySkip(g_log[i]);
            listens[(int)moment] += 1;
            skips[(int)moment] += early;
            judged += 1;
            skipped += early;
        }
        const double overall = judged > 0 ? skipped / judged : 0;
        // Adjacent counted listens only: an early skip breaks a transition, as does a break of more
        // than two minutes between tracks.
        const PlayEvent* previous = nullptr;
        for (size_t i = start; i < g_log.size(); ++i) {
            const auto& e = g_log[i];
            if (e.id == UINT32_MAX) { previous = nullptr; continue; }
            auto& counts = listeningCounts[e.id];
            bool counted = (e.flags & PlayEvent::kCounted) != 0;
            ListenMoment moment = moments[i - start];
            if (moment != ListenMoment::Left) {
                double rate = MomentSkipRate(skips[(int)moment], listens[(int)moment], overall);
                if (counted) counts.plays += PlayWorth(overall, rate);
                if (EarlySkip(e)) counts.earlySkips += SkipWorth(overall, rate);
            }
            if (counted && previous && previous->id != e.id && Follows(*previous, e))
                ++nextCounts[((uint64_t)previous->id << 32) | e.id];
            previous = counted ? &e : nullptr;
        }
        modelDirty = false;
    }
    std::vector<double> weights;
    weights.reserve(candidates.size());
    for (TrackId id : candidates) {
        double weight = 1;
        if (const ListeningCounts* c = listeningCounts.find(id)) {
            weight = std::max(0.05, (c->plays + 2.0) / (c->plays + 2.0 + 4.0 * c->earlySkips));
        }
        if (from != UINT32_MAX) {
            auto next = nextCounts.find(((uint64_t)from << 32) | id);
            if (next != nextCounts.end()) weight *= 1 + 8.0 * next->second;
        }
        weights.push_back(weight);
    }
    return weights;
}

// `from`/`to` bound the counted period ([from, to)); the first-ever-play map is built over the
// whole log, so discoveries stay correct when the period does not start at the beginning.
PeriodStats ComputeStats(uint32_t from, uint32_t to, size_t topN) {
    PeriodStats s;
    struct Agg {
        uint32_t plays = 0, seconds = 0;
    };
    TrackIdMap<uint32_t> firstPlay;
    TrackIdMap<Agg> tracks;
    std::unordered_map<uint64_t, uint32_t> daySeconds;
    for (const PlayEvent& e : g_log) {
        if (e.id >= g_lib.Count()) continue;
        if (e.flags & PlayEvent::kCounted) {
            if (uint32_t* when = firstPlay.find(e.id)) {
                if (e.time < *when) *when = e.time;
            } else {
                firstPlay[e.id] = e.time;
            }
        }
        if (e.time < from || e.time >= to) continue;
        Agg& a = tracks[e.id];
        a.seconds += e.seconds;
        s.seconds += e.seconds;
        LocalFields f = LocalFieldsOf(e.time);
        daySeconds[(uint64_t)f.day] += e.seconds;
        if (e.flags & PlayEvent::kCounted) {
            ++a.plays;
            ++s.plays;
            ++s.byHour[f.hour];
            ++s.byWeekday[f.weekday];
        }
        if (e.flags & PlayEvent::kSkip) ++s.skips;
    }
    // Discoveries: tracks whose first counted play ever falls in the period.
    for (const auto& entry : firstPlay)
        if (entry.value >= from && entry.value < to) ++s.discoveries;

    std::unordered_map<uint64_t, Group> artists;
    std::unordered_map<uint64_t, Group> albums;  // album handle << 32 | album artist handle
    for (const auto& entry : tracks) {
        const TrackId id = entry.id;
        const Agg& a = entry.value;
        if (!a.plays) continue;
        ++s.distinctTracks;
        const Track& t = g_lib[id];
        s.topTracks.push_back({id, t.title, a.plays, a.seconds});
        artists[(uint64_t)t.artist].Add(id, a.plays, a.seconds);
        uint64_t albumKey = ((uint64_t)t.album << 32) | (t.albumArtist ? t.albumArtist : t.artist);
        albums[albumKey].Add(id, a.plays, a.seconds);
    }
    for (const auto& [handle, g] : artists) s.topArtists.push_back({g.track, (StringPool::Handle)handle, g.plays, g.seconds});
    for (const auto& [key, g] : albums) s.topAlbums.push_back({g.track, (StringPool::Handle)(key >> 32), g.plays, g.seconds});
    KeepTop(s.topTracks, topN);
    KeepTop(s.topArtists, topN);
    KeepTop(s.topAlbums, topN);

    // Annotate top winners with all-time discovery year and peak year (at most 3*topN items).
    struct YearPlays { int year; uint32_t plays; };
    auto addYear = [](std::vector<YearPlays>& v, int y) {
        for (auto& yp : v)
            if (yp.year == y) { ++yp.plays; return; }
        v.push_back({y, 1});
    };
    auto fillYears = [&](std::vector<TopEntry>& list, int kind) {
        if (list.empty()) return;
        std::vector<std::vector<YearPlays>> byYear(list.size());
        std::vector<uint64_t> keys(list.size());
        for (size_t i = 0; i < list.size(); ++i) {
            if (kind == 0) keys[i] = list[i].track;
            else if (kind == 1) keys[i] = list[i].key;
            else {
                const Track& t = g_lib[list[i].track];
                keys[i] = ((uint64_t)t.album << 32) | (t.albumArtist ? t.albumArtist : t.artist);
            }
        }
        for (const PlayEvent& e : g_log) {
            if (!(e.flags & PlayEvent::kCounted) || e.id >= g_lib.Count()) continue;
            const Track& t = g_lib[e.id];
            uint64_t k = kind == 0 ? (uint64_t)e.id
                       : kind == 1 ? (uint64_t)t.artist
                                   : (((uint64_t)t.album << 32) | (t.albumArtist ? t.albumArtist : t.artist));
            for (size_t i = 0; i < keys.size(); ++i) {
                if (keys[i] == k) {
                    addYear(byYear[i], LocalFieldsOf(e.time).year);
                    break;
                }
            }
        }
        for (size_t i = 0; i < list.size(); ++i) {
            int firstY = INT_MAX, bestY = 0;
            uint32_t bestP = 0;
            for (const auto& yp : byYear[i]) {
                if (yp.year < firstY) firstY = yp.year;
                if (yp.plays > bestP || (yp.plays == bestP && yp.year > bestY)) {
                    bestP = yp.plays;
                    bestY = yp.year;
                }
            }
            if (firstY != INT_MAX) {
                list[i].firstYear = (uint16_t)firstY;
                list[i].peakYear = (uint16_t)bestY;
            }
        }
    };
    fillYears(s.topTracks, 0);
    fillYears(s.topArtists, 1);
    fillYears(s.topAlbums, 2);

    // Streaks and the busiest day, over the local days with any listening.
    std::vector<int64_t> days;
    days.reserve(daySeconds.size());
    for (const auto& [dayKey, secs] : daySeconds) {
        const int64_t day = (int64_t)dayKey;
        days.push_back(day);
        if (secs > s.busiestDaySeconds || (secs == s.busiestDaySeconds && (uint32_t)day < s.busiestDay)) {
            s.busiestDaySeconds = secs;
            s.busiestDay = (uint32_t)day;
        }
    }
    SortRecords(days.begin(), days.end());
    uint32_t run = 0;
    for (size_t i = 0; i < days.size(); ++i) {
        run = i && days[i] == days[i - 1] + 1 ? run + 1 : 1;
        s.longestStreak = std::max(s.longestStreak, run);
    }
    return s;
}

std::vector<TrackId> PlayedOnThisDay(uint32_t now) {
    LocalFields today = LocalFieldsOf(now);
    TrackIdMap<uint32_t> counts;
    for (const PlayEvent& e : g_log) {
        if (!(e.flags & PlayEvent::kCounted) || e.time >= now) continue;
        LocalFields f = LocalFieldsOf(e.time);
        if (f.month == today.month && f.mday == today.mday && f.year < today.year) ++counts[e.id];
    }
    std::vector<std::pair<uint32_t, TrackId>> ranked;
    for (const auto& entry : counts) ranked.emplace_back(entry.value, entry.id);
    SortObjects(ranked.begin(), ranked.end(), [](const auto& x, const auto& y) {
        return x.first != y.first ? x.first > y.first : x.second < y.second;
    });
    std::vector<TrackId> out;
    out.reserve(ranked.size());
    for (const auto& r : ranked) out.push_back(r.second);
    return out;
}

std::vector<OnThisDayYear> ComputeOnThisDay(uint32_t now, size_t maxYears) {
    LocalFields today = LocalFieldsOf(now);
    struct YearAgg {
        int year = 0;
        uint32_t plays = 0;
        std::unordered_map<uint64_t, uint32_t> artists;
        TrackIdMap<uint32_t> tracks;
    };
    std::vector<YearAgg> byYear;
    for (const PlayEvent& e : g_log) {
        if (!(e.flags & PlayEvent::kCounted) || e.time >= now || e.id >= g_lib.Count()) continue;
        LocalFields f = LocalFieldsOf(e.time);
        if (f.month != today.month || f.mday != today.mday || f.year >= today.year) continue;
        YearAgg* agg = nullptr;
        for (auto& y : byYear)
            if (y.year == f.year) { agg = &y; break; }
        if (!agg) {
            byYear.push_back({f.year, 0, {}, {}});
            agg = &byYear.back();
        }
        ++agg->plays;
        ++agg->tracks[e.id];
        const Track& t = g_lib[e.id];
        StringPool::Handle artist = t.artist ? t.artist : t.albumArtist;
        if (artist) ++agg->artists[(uint64_t)artist];
    }
    SortObjects(byYear.begin(), byYear.end(), [](const YearAgg& a, const YearAgg& b) { return a.year > b.year; });
    std::vector<OnThisDayYear> out;
    for (size_t i = 0; i < byYear.size() && out.size() < maxYears; ++i) {
        const auto& y = byYear[i];
        OnThisDayYear row;
        row.year = y.year;
        row.plays = y.plays;
        for (const auto& [h, c] : y.artists) {
            if (c > row.topArtistPlays || (c == row.topArtistPlays && (StringPool::Handle)h < row.topArtist)) {
                row.topArtist = (StringPool::Handle)h;
                row.topArtistPlays = c;
            }
        }
        uint32_t bestTrackPlays = 0;
        for (const auto& entry : y.tracks) {
            if (entry.value > bestTrackPlays || (entry.value == bestTrackPlays && entry.id < row.topTrack)) {
                bestTrackPlays = entry.value;
                row.topTrack = entry.id;
            }
        }
        out.push_back(row);
    }
    return out;
}

HistoryStream ComputeHistoryStream(int year) {
    HistoryStream stream;
    std::unordered_map<uint64_t, uint32_t> artistFirstYear;
    int minYm = INT_MAX, maxYm = INT_MIN;
    for (const PlayEvent& e : g_log) {
        if (!(e.flags & PlayEvent::kCounted) || e.id >= g_lib.Count()) continue;
        LocalFields f = LocalFieldsOf(e.time);
        const Track& t = g_lib[e.id];
        uint64_t artist = (uint64_t)(t.artist ? t.artist : t.albumArtist);
        auto it = artistFirstYear.find(artist);
        if (it == artistFirstYear.end() || (uint32_t)f.year < it->second) artistFirstYear[artist] = (uint32_t)f.year;
        int ym = f.year * 12 + (f.month - 1);
        if (ym < minYm) minYm = ym;
        if (ym > maxYm) maxYm = ym;
    }
    if (minYm > maxYm) return stream;

    if (year == 0) {
        constexpr size_t kMaxCohorts = 6;
        constexpr int kMaxMonths = 120;
        if (maxYm - minYm >= kMaxMonths) minYm = maxYm - kMaxMonths + 1;
        std::vector<int> years;
        years.reserve(artistFirstYear.size());
        for (const auto& [_, y] : artistFirstYear) years.push_back((int)y);
        SortRecords(years.begin(), years.end());
        years.erase(std::unique(years.begin(), years.end()), years.end());
        if (years.size() > kMaxCohorts) {
            stream.collapsedOldest = true;
            years.erase(years.begin(), years.begin() + (ptrdiff_t)(years.size() - kMaxCohorts));
        }
        stream.cohorts = std::move(years);
        stream.months.resize((size_t)(maxYm - minYm + 1));
        for (int ym = minYm; ym <= maxYm; ++ym) {
            auto& m = stream.months[(size_t)(ym - minYm)];
            m.year = ym / 12;
            m.month = (ym % 12) + 1;
            m.byCohort.assign(stream.cohorts.size(), 0);
        }
    } else {
        stream.cohorts = {0, year};  // 0 = earlier artists, 1 = discovered in `year`
        stream.months.resize(12);
        for (int i = 0; i < 12; ++i) {
            stream.months[(size_t)i].year = year;
            stream.months[(size_t)i].month = i + 1;
            stream.months[(size_t)i].byCohort.assign(2, 0);
        }
    }

    std::vector<std::unordered_map<uint64_t, uint32_t>> monthArtists(stream.months.size());
    for (const PlayEvent& e : g_log) {
        if (!(e.flags & PlayEvent::kCounted) || e.id >= g_lib.Count()) continue;
        LocalFields f = LocalFieldsOf(e.time);
        size_t idx = 0;
        if (year == 0) {
            int ym = f.year * 12 + (f.month - 1);
            if (ym < minYm || ym > maxYm) continue;
            idx = (size_t)(ym - minYm);
        } else {
            if (f.year != year) continue;
            idx = (size_t)(f.month - 1);
        }
        const Track& t = g_lib[e.id];
        StringPool::Handle artist = t.artist ? t.artist : t.albumArtist;
        int discYear = (int)artistFirstYear[(uint64_t)artist];
        auto& m = stream.months[idx];
        ++m.total;
        if (discYear == m.year) ++m.newArtistPlays;
        if (year == 0) {
            size_t c = 0;
            for (size_t i = 0; i < stream.cohorts.size(); ++i) {
                if (discYear <= stream.cohorts[i]) { c = i; break; }
                c = i;
            }
            ++m.byCohort[c];
        } else {
            ++m.byCohort[discYear == year ? 1 : 0];
        }
        if (artist) ++monthArtists[idx][(uint64_t)artist];
    }

    for (size_t i = 0; i < stream.months.size(); ++i) {
        auto& m = stream.months[i];
        if (m.total > stream.maxMonthPlays) stream.maxMonthPlays = m.total;
        for (const auto& [h, c] : monthArtists[i]) {
            if (c > m.topArtistPlays || (c == m.topArtistPlays && (StringPool::Handle)h < m.topArtist)) {
                m.topArtist = (StringPool::Handle)h;
                m.topArtistPlays = c;
            }
        }
    }
    return stream;
}

namespace {
template <class Pred>
HistoryFacts ComputeFactsFor(uint32_t now, Pred&& match) {
    HistoryFacts f;
    const int currentYear = LocalFieldsOf(now).year;
    struct YearCount { int year; uint32_t plays; };
    std::vector<YearCount> byYear;
    for (const PlayEvent& e : g_log) {
        if (e.id >= g_lib.Count() || !match(e.id, g_lib[e.id])) continue;
        f.seconds += e.seconds;
        if (!(e.flags & PlayEvent::kCounted)) continue;
        ++f.plays;
        if (!f.firstPlayed || e.time < f.firstPlayed) f.firstPlayed = e.time;
        if (e.time > f.lastPlayed) f.lastPlayed = e.time;
        int y = LocalFieldsOf(e.time).year;
        if (y == currentYear) ++f.thisYearPlays;
        bool found = false;
        for (auto& yc : byYear)
            if (yc.year == y) { ++yc.plays; found = true; break; }
        if (!found) byYear.push_back({y, 1});
    }
    int firstY = INT_MAX;
    for (const auto& yc : byYear) {
        if (yc.year < firstY) firstY = yc.year;
        if (yc.plays > f.peakYearPlays || (yc.plays == f.peakYearPlays && yc.year > f.peakYear)) {
            f.peakYearPlays = yc.plays;
            f.peakYear = yc.year;
        }
    }
    if (firstY != INT_MAX) f.firstYear = firstY;
    return f;
}
}  // namespace

HistoryFacts TrackHistoryFacts(TrackId id, uint32_t now) {
    return ComputeFactsFor(now, [id](TrackId tid, const Track&) { return tid == id; });
}

HistoryFacts ArtistHistoryFacts(StringPool::Handle artist, uint32_t now) {
    return ComputeFactsFor(now, [artist](TrackId, const Track& t) {
        return (t.artist ? t.artist : t.albumArtist) == artist;
    });
}

HistoryFacts AlbumHistoryFacts(StringPool::Handle album, StringPool::Handle albumArtist, uint32_t now) {
    return ComputeFactsFor(now, [album, albumArtist](TrackId, const Track& t) {
        return t.album == album && (t.albumArtist ? t.albumArtist : t.artist) == albumArtist;
    });
}

// Layout: varint count, then per event: varint saved track index, zigzag delta of the time
// (from the previous kept event), varint seconds, varint flags.
std::string EncodePlayLog(const std::vector<uint32_t>& newId) { return EncodePlayLog(g_log, newId); }

std::string EncodePlayLog(const std::vector<PlayEvent>& events, const std::vector<uint32_t>& newId) {
    std::string out;
    ByteWriter w(out);
    auto kept = [&](const PlayEvent& e) { return e.id < newId.size() && newId[e.id] != UINT32_MAX; };
    size_t count = 0;
    for (const PlayEvent& e : events) count += kept(e);
    w.U(count);
    int64_t previous = 0;
    for (const PlayEvent& e : events) {
        if (!kept(e)) continue;
        w.U(newId[e.id]);
        w.I((int64_t)e.time - previous);
        previous = e.time;
        w.U(e.seconds);
        w.U(e.flags);
    }
    return out;
}

// Rebuilds the log, re-accumulating the time deltas and rejecting any field out of range.
bool DecodePlayLog(std::string_view data, uint64_t trackCount, const std::vector<TrackId>* savedToId,
                   std::vector<PlayEvent>& out) {
    ByteReader r(data);
    uint64_t count = r.U(data.size() / 4);  // an event takes at least four bytes
    if (!r.ok || (count && !trackCount)) return false;
    std::vector<PlayEvent> events;
    events.reserve((size_t)count);
    int64_t time = 0;
    for (uint64_t i = 0; i < count && r.ok; ++i) {
        uint64_t index = r.U(trackCount - 1);
        time += r.I();
        uint64_t seconds = r.U(65535);
        uint64_t flags = r.U(PlayEvent::kCounted | PlayEvent::kSkip);
        if (time < 0 || time > UINT32_MAX || !flags) r.ok = false;
        if (!r.ok) break;
        TrackId id = savedToId ? (*savedToId)[(size_t)index] : (TrackId)index;
        events.push_back({id, (uint32_t)time, (uint16_t)seconds, (uint8_t)flags});
    }
    if (!r.ok || !r.Done()) return false;
    out = std::move(events);
    return true;
}

// Rewrites every event's track id through `mapping` (from Library::Compact); dropped tracks
// become UINT32_MAX and are skipped on the next save.
void RemapPlayLog(const std::vector<TrackId>& mapping) {
    modelDirty = true;
    for (auto& event : g_log) event.id = event.id < mapping.size() ? mapping[event.id] : UINT32_MAX;
}
