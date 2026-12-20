// Tagging a whole album from MusicBrainz (album_tagger.h). The parsers take only the fields the
// preview and the edit need; matching is greedy over pair scores, which is exact enough at album
// sizes and keeps a wrong pairing from ever scoring well, since every pair has to agree on its own.
#include "album_tagger.h"
#include "cdrip.h"
#include "sort.h"

#include "web_remote.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <cwctype>
#include <map>

namespace albumtag {
namespace {

using Json = web::JsonValue;

bool IsArray(const Json& v) { return v.kind == Json::Kind::Array; }
double Number(const Json& v) { return v.kind == Json::Kind::Number ? std::atof(v.text.c_str()) : 0; }

// An artist credit as MusicBrainz shows it: each name, then its join phrase (" feat. ", " & ").
std::string Credit(const Json& credits) {
    std::string out;
    if (!IsArray(credits)) return out;
    for (const auto& c : credits.items) {
        std::string name = c.String("name");
        if (name.empty()) name = c["artist"].String("name");
        out += name + c.String("joinphrase");
    }
    return out;
}

// Titles compared without case, spaces or punctuation; letters outside ASCII are kept as they are.
std::string Fold(std::string_view text) {
    std::string out;
    for (unsigned char c : text) {
        if (c >= 0x80) out += (char)c;
        else if (std::isalnum(c)) out += (char)std::tolower(c);
    }
    return out;
}

void Summary(const Json& r, Release& out) {
    out.id = r.String("id");
    out.title = r.String("title");
    out.date = r.String("date");
    out.country = r.String("country");
    out.artist = Credit(r["artist-credit"]);
    out.groupId = r["release-group"].String("id");
    out.score = (int)Number(r["score"]);
    out.trackCount = (uint32_t)Number(r["track-count"]);
    if (const Json& labels = r["label-info"]; IsArray(labels))
        for (const auto& l : labels.items)
            if (!l["label"].String("name").empty()) { out.label = l["label"].String("name"); break; }
    if (const Json& media = r["media"]; IsArray(media)) {
        out.discs = (uint32_t)media.items.size();
        std::vector<std::string> formats;
        for (const auto& m : media.items) {
            const std::string& f = m.String("format");
            if (!f.empty() && std::find(formats.begin(), formats.end(), f) == formats.end()) formats.push_back(f);
        }
        for (const auto& f : formats) out.format += (out.format.empty() ? "" : " + ") + f;
    }
}

// MusicBrainz ids are UUIDs; anything else never reaches a URL.
bool IsMbid(std::string_view id) {
    if (id.size() != 36) return false;
    for (size_t i = 0; i < id.size(); ++i) {
        const char c = id[i];
        if (i == 8 || i == 13 || i == 18 || i == 23 ? c != '-' : !std::isxdigit((unsigned char)c)) return false;
    }
    return true;
}

// How well one local track and one release track agree, from -0.4 to 1.
double PairScore(const LocalTrack& l, const ReleaseTrack& t) {
    double s = 0;
    const std::string a = Fold(l.title), b = Fold(t.title);
    if (!a.empty() && a == b) s += 0.5;
    else if (a.size() >= 4 && b.size() >= 4 && (a.find(b) != a.npos || b.find(a) != b.npos)) s += 0.3;
    if (l.seconds > 0 && t.seconds > 0) {
        const double d = std::fabs(l.seconds - t.seconds);
        s += d <= 3 ? 0.4 : d <= 6 ? 0.2 : d <= 15 ? 0 : -0.4;
    }
    if (l.track && l.track == t.position && (l.disc == t.disc || (!l.disc && t.disc == 1))) s += 0.1;
    return std::min(s, 1.0);
}

}  // namespace

std::vector<Release> ParseReleaseSearch(std::string_view json) {
    std::vector<Release> out;
    Json root;
    if (!web::ParseJson(json, root) || root.kind != Json::Kind::Object || !IsArray(root["releases"])) return out;
    for (const auto& r : root["releases"].items) {
        Release release;
        Summary(r, release);
        if (IsMbid(release.id)) out.push_back(std::move(release));
    }
    return out;
}

namespace {

// A release's tracks from its "media" list. With `onlyDisc`, only the medium that holds that disc id
// (a CD's table of contents, as MusicBrainz knows it) or, failing that, the first medium with
// `discTracks` tracks; false when there is no such medium.
bool Tracks(const Json& root, Release& out, const std::string* onlyDisc = nullptr, size_t discTracks = 0) {
    if (!IsArray(root["media"])) return false;
    const Json* chosen = nullptr;
    if (onlyDisc) {
        for (const auto& m : root["media"].items)
            if (IsArray(m["discs"]))
                for (const auto& d : m["discs"].items)
                    if (!chosen && d.String("id") == *onlyDisc) chosen = &m;
        for (const auto& m : root["media"].items)
            if (!chosen && IsArray(m["tracks"]) && m["tracks"].items.size() == discTracks) chosen = &m;
        if (!chosen) return false;
    }
    uint32_t disc = 0;
    for (const auto& m : root["media"].items) {
        ++disc;
        const Json& tracks = m["tracks"];
        if (!IsArray(tracks) || (chosen && &m != chosen)) continue;
        const uint32_t number = Number(m["position"]) > 0 ? (uint32_t)Number(m["position"]) : disc;
        for (const auto& t : tracks.items) {
            ReleaseTrack track;
            track.title = t.String("title");
            if (track.title.empty()) track.title = t["recording"].String("title");
            track.artist = Credit(t["artist-credit"]);
            if (track.artist.empty()) track.artist = Credit(t["recording"]["artist-credit"]);
            if (track.artist.empty()) track.artist = out.artist;
            track.disc = number;
            track.position = (uint32_t)Number(t["position"]);
            track.discTracks = (uint32_t)tracks.items.size();
            double ms = Number(t["length"]);
            if (ms <= 0) ms = Number(t["recording"]["length"]);
            track.seconds = ms / 1000;
            out.tracks.push_back(std::move(track));
        }
    }
    out.trackCount = (uint32_t)out.tracks.size();
    return !out.tracks.empty();
}

}  // namespace

bool ParseRelease(std::string_view json, Release& out) {
    out = Release{};
    Json root;
    if (!web::ParseJson(json, root) || root.kind != Json::Kind::Object) return false;
    Summary(root, out);
    return IsMbid(out.id) && Tracks(root, out);
}

bool ParseReleaseBrowse(std::string_view json, std::vector<Release>& all, Release* best) {
    all.clear();
    if (best) *best = Release{};
    Json root;
    if (!web::ParseJson(json, root) || root.kind != Json::Kind::Object || !IsArray(root["releases"])) return false;
    for (const auto& r : root["releases"].items) {
        Release release;
        Summary(r, release);
        if (!IsMbid(release.id) || !Tracks(r, release)) continue;
        all.push_back(std::move(release));
    }
    if (best) {
        // The fullest tracklist wins; on a tie the earliest release, so a reissue never stands in
        // for the album it repeats.
        for (const Release& release : all) {
            const bool fuller = release.tracks.size() > best->tracks.size();
            const bool earlier = release.tracks.size() == best->tracks.size() &&
                                 !release.date.empty() && (best->date.empty() || release.date < best->date);
            if (fuller || earlier) *best = release;
        }
    }
    return !all.empty();
}

std::vector<Release> ParseDiscLookup(std::string_view json, const std::string& discId, size_t discTracks) {
    std::vector<Release> out;
    Json root;
    if (!web::ParseJson(json, root) || root.kind != Json::Kind::Object || !IsArray(root["releases"])) return out;
    for (const auto& r : root["releases"].items) {
        Release release;
        Summary(r, release);
        if (IsMbid(release.id) && Tracks(r, release, &discId, discTracks)) out.push_back(std::move(release));
    }
    return out;
}

Match MatchRelease(const std::vector<LocalTrack>& local, const Release& release) {
    Match match;
    match.pick.assign(local.size(), -1);
    if (local.empty() || release.tracks.empty()) return match;
    struct Pair { double score; size_t i, j; };
    std::vector<Pair> pairs;
    for (size_t i = 0; i < local.size(); ++i)
        for (size_t j = 0; j < release.tracks.size(); ++j)
            if (const double s = PairScore(local[i], release.tracks[j]); s >= 0.3) pairs.push_back({s, i, j});
    SortObjects(pairs.begin(), pairs.end(), [](const Pair& a, const Pair& b) { return a.score > b.score; });
    std::vector<bool> taken(release.tracks.size());
    double total = 0;
    for (const auto& p : pairs) {
        if (match.pick[p.i] >= 0 || taken[p.j]) continue;
        match.pick[p.i] = (int)p.j;
        taken[p.j] = true;
        total += p.score;
        const LocalTrack& l = local[p.i];
        const ReleaseTrack& t = release.tracks[p.j];
        if (l.seconds > 0 && t.seconds > 0) {
            ++match.timed;
            if (std::fabs(l.seconds - t.seconds) <= 3) ++match.close;
        }
    }
    match.confidence = total / (double)std::max(local.size(), release.tracks.size());
    return match;
}

std::vector<std::pair<TrackId, TagEdit>> Propose(const std::vector<LocalTrack>& local, const Release& release,
                                                 const Match& match, std::vector<Change>* changes) {
    std::vector<std::pair<TrackId, TagEdit>> out;
    for (size_t i = 0; i < local.size() && i < match.pick.size(); ++i) {
        const int j = match.pick[i];
        if (j < 0 || (size_t)j >= release.tracks.size()) continue;
        const LocalTrack& l = local[i];
        const ReleaseTrack& t = release.tracks[(size_t)j];
        TagEdit e;
        auto text = [&](std::optional<std::string> TagEdit::* field, const char* name, const std::string& now,
                        const std::string& want) {
            if (want.empty() || now == want) return;
            e.*field = want;
            if (changes) changes->push_back({i, name, now, want});
        };
        auto number = [&](std::optional<uint32_t> TagEdit::* field, const char* name, uint32_t now, uint32_t want) {
            if (!want || now == want) return;
            e.*field = want;
            if (changes) changes->push_back({i, name, now ? std::to_string(now) : std::string(), std::to_string(want)});
        };
        text(&TagEdit::title, "Title", l.title, t.title);
        text(&TagEdit::artist, "Artist", l.artist, t.artist);
        text(&TagEdit::album, "Album", l.album, release.title);
        text(&TagEdit::albumArtist, "Album artist", l.albumArtist, release.artist);
        // A year the release's date already starts with stays as it is: no churn for a finer date.
        const bool sameYear = l.date.size() >= 4 && release.date.size() >= 4 && l.date.compare(0, 4, release.date, 0, 4) == 0;
        if (!sameYear) text(&TagEdit::date, "Date", l.date, release.date);
        number(&TagEdit::track, "Track", l.track, t.position);
        number(&TagEdit::trackTotal, "Tracks", l.trackTotal, t.discTracks);
        if (release.discs > 1 || l.disc) {
            number(&TagEdit::disc, "Disc", l.disc, t.disc);
            number(&TagEdit::discTotal, "Discs", l.discTotal, release.discs);
        }
        text(&TagEdit::label, "Label", l.label, release.label);
        text(&TagEdit::musicBrainzRelease, "MusicBrainz release", l.release, release.id);
        text(&TagEdit::musicBrainzReleaseGroup, "MusicBrainz release group", l.releaseGroup, release.groupId);
        if (!e.Empty()) out.emplace_back(l.id, std::move(e));
    }
    return out;
}

void Rank(SearchResult& result) {
    auto& c = result.candidates;
    SortObjects(c.begin(), c.end(), [](const Candidate& a, const Candidate& b) {
        if (a.match.confidence != b.match.confidence) return a.match.confidence > b.match.confidence;
        return a.release.score > b.release.score;
    });
    // Two pressings of one release group differ only in their release details, so either is a fair
    // answer; two different groups that match about equally well are a question for the listener.
    result.confident = !c.empty() && c[0].match.confidence >= kConfident &&
                       (c.size() == 1 || c[1].match.confidence < c[0].match.confidence - 0.02 ||
                        c[1].release.groupId == c[0].release.groupId);
}

namespace {

std::string NormalizeSidecarText(std::string_view raw) {
    if (raw.size() >= 2 && (unsigned char)raw[0] == 0xFF && (unsigned char)raw[1] == 0xFE) {
        std::string out;
        out.reserve(raw.size() / 2);
        for (size_t i = 2; i + 1 < raw.size(); i += 2) {
            uint16_t u = (uint8_t)raw[i] | ((uint16_t)(uint8_t)raw[i + 1] << 8);
            out += u < 0x80 ? (char)u : '?';
        }
        return out;
    }
    if (raw.starts_with("\xEF\xBB\xBF")) raw.remove_prefix(3);
    return std::string(raw);
}

std::string_view TrimWs(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) s.remove_suffix(1);
    return s;
}

bool ParseU32(std::string_view s, uint32_t& out) {
    s = TrimWs(s);
    if (s.empty()) return false;
    auto r = std::from_chars(s.data(), s.data() + s.size(), out);
    return r.ec == std::errc() && r.ptr == s.data() + s.size();
}

bool StartsWithAsciiCi(std::string_view s, std::string_view prefix) {
    if (s.size() < prefix.size()) return false;
    for (size_t i = 0; i < prefix.size(); ++i)
        if (std::tolower((unsigned char)s[i]) != std::tolower((unsigned char)prefix[i])) return false;
    return true;
}

bool FinalizeLayout(const cdrip::Toc& toc, DiscLayout& out) {
    out = {};
    if (toc.tracks.empty() || toc.leadout <= toc.tracks.back().start) return false;
    const auto audio = toc.Audio();
    if (audio.empty()) return false;
    out.discId = cdrip::DiscId(toc);
    out.tocParam = cdrip::TocParameter(toc);
    out.tracks = audio.size();
    return !out.discId.empty() && !out.tocParam.empty();
}

bool ReadSidecarFile(const std::wstring& path, std::string& out) {
    out.clear();
    constexpr DWORD kMaxSidecar = 1u << 20;  // 1 MiB cap
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    bool ok = GetFileSizeEx(h, &sz) && sz.QuadPart > 0 && sz.QuadPart <= kMaxSidecar;
    if (ok) {
        out.resize((size_t)sz.QuadPart);
        DWORD got = 0;
        ok = ReadFile(h, out.data(), (DWORD)out.size(), &got, nullptr) && got == out.size();
    }
    CloseHandle(h);
    if (!ok) out.clear();
    return ok;
}

}  // namespace

bool ParseRipLogLayout(std::string_view raw, DiscLayout& out) {
    out = {};
    std::string text = NormalizeSidecarText(raw);
    cdrip::Toc toc;
    bool inTable = false;
    uint32_t lastEnd = 0;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t nl = text.find('\n', pos);
        if (nl == std::string::npos) nl = text.size();
        std::string_view line = TrimWs(std::string_view(text).substr(pos, nl - pos));
        pos = nl + 1;
        if (!inTable) {
            if (line.find('|') != line.npos && line.find("sector") != line.npos &&
                (StartsWithAsciiCi(line, "Track") || line.find("Track") != line.npos)) {
                inTable = true;
            }
            continue;
        }
        if (line.empty()) {
            if (!toc.tracks.empty()) break;
            continue;
        }
        if (line.find_first_not_of("-=+ ") == line.npos) continue;
        // Expect 5 pipe-separated columns: Track | Start | Length | Start sector | End sector
        std::string_view cols[5];
        size_t c = 0, start = 0;
        while (c < 5 && start <= line.size()) {
            size_t bar = line.find('|', start);
            if (bar == line.npos) {
                cols[c++] = TrimWs(line.substr(start));
                break;
            }
            cols[c++] = TrimWs(line.substr(start, bar - start));
            start = bar + 1;
        }
        uint32_t num = 0, sStart = 0, sEnd = 0;
        if (c < 5 || !ParseU32(cols[0], num) || !ParseU32(cols[3], sStart) || !ParseU32(cols[4], sEnd) ||
            num < 1 || num > 99 || sEnd < sStart) {
            if (!toc.tracks.empty()) break;
            continue;
        }
        if (!toc.tracks.empty()) {
            if (num <= toc.tracks.back().number || sStart <= toc.tracks.back().start) break;
            // Enhanced CD data track sits after an ~11,400-sector session gap; keep audio session only.
            if ((uint64_t)sStart > (uint64_t)lastEnd + 1001ull) break;
        }
        toc.tracks.push_back({(uint8_t)num, sStart, true});
        lastEnd = sEnd;
    }
    if (toc.tracks.empty()) return false;
    toc.leadout = lastEnd + 1;
    return FinalizeLayout(toc, out);
}

bool ParseCueLayout(std::string_view raw, const std::vector<double>& trackDurations, DiscLayout& out) {
    out = {};
    std::string text = NormalizeSidecarText(raw);
    struct CueTrack {
        uint8_t number = 0;
        bool audio = true;
        bool hasIndex1 = false;
        uint32_t index1 = 0;
        size_t fileIndex = 0;
    };
    std::vector<CueTrack> tracks;
    size_t fileCount = 0;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t nl = text.find('\n', pos);
        if (nl == std::string::npos) nl = text.size();
        std::string_view line = TrimWs(std::string_view(text).substr(pos, nl - pos));
        pos = nl + 1;
        auto isDir = [](std::string_view l, std::string_view kw) {
            return l.size() > kw.size() && StartsWithAsciiCi(l, kw) && (l[kw.size()] == ' ' || l[kw.size()] == '\t');
        };
        if (isDir(line, "FILE")) {
            ++fileCount;
        } else if (isDir(line, "TRACK")) {
            std::string_view rest = TrimWs(line.substr(6));
            size_t sp = rest.find_first_of(" \t");
            uint32_t num = 0;
            if (sp != rest.npos && ParseU32(rest.substr(0, sp), num) && num >= 1 && num <= 99) {
                std::string_view kind = TrimWs(rest.substr(sp));
                CueTrack ct;
                ct.number = (uint8_t)num;
                ct.audio = StartsWithAsciiCi(kind, "AUDIO");
                ct.fileIndex = fileCount;
                tracks.push_back(ct);
            }
        } else if (isDir(line, "INDEX") && !tracks.empty()) {
            std::string_view rest = TrimWs(line.substr(6));
            size_t sp = rest.find_first_of(" \t");
            uint32_t idx = 0;
            if (sp != rest.npos && ParseU32(rest.substr(0, sp), idx) && idx == 1) {
                std::string_view msf = TrimWs(rest.substr(sp));
                size_t c1 = msf.find(':'), c2 = c1 != msf.npos ? msf.find(':', c1 + 1) : msf.npos;
                uint32_t mm = 0, ss = 0, ff = 0;
                if (c2 != msf.npos && ParseU32(msf.substr(0, c1), mm) &&
                    ParseU32(msf.substr(c1 + 1, c2 - c1 - 1), ss) && ParseU32(msf.substr(c2 + 1), ff) &&
                    ss < 60 && ff < 75 && mm < 600) {
                    tracks.back().hasIndex1 = true;
                    tracks.back().index1 = (mm * 60u + ss) * 75u + ff;
                }
            }
        }
    }
    if (tracks.empty()) return false;
    size_t audioCount = 0;
    for (const auto& ct : tracks) {
        if (!ct.hasIndex1) return false;
        if (ct.audio) ++audioCount;
    }
    if (!audioCount) return false;

    cdrip::Toc toc;
    if (fileCount <= 1) {
        // Single-file disc image: INDEX 01 is absolute LBA; lead-out comes from total audio duration.
        double totalSec = 0;
        for (double d : trackDurations)
            if (d > 0) totalSec += d;
        if (totalSec <= 0) return false;
        for (const auto& ct : tracks) {
            if (!ct.audio) break;
            if (!toc.tracks.empty() && (ct.number <= toc.tracks.back().number || ct.index1 <= toc.tracks.back().start))
                return false;
            toc.tracks.push_back({ct.number, ct.index1, true});
        }
        toc.leadout = (uint32_t)std::llround(totalSec * 75.0);
    } else if (trackDurations.size() == audioCount) {
        // Multi-file rip CUE: accumulate each track's duration in sectors.
        uint32_t offset = 0;
        size_t ai = 0;
        for (const auto& ct : tracks) {
            if (!ct.audio) break;
            if (trackDurations[ai] <= 0) return false;
            uint32_t start = offset + ct.index1;
            if (!toc.tracks.empty() && (ct.number <= toc.tracks.back().number || start <= toc.tracks.back().start))
                return false;
            toc.tracks.push_back({ct.number, start, true});
            offset += (uint32_t)std::llround(trackDurations[ai] * 75.0);
            ++ai;
        }
        toc.leadout = offset;
    } else {
        return false;
    }
    return FinalizeLayout(toc, out);
}

bool FindFolderDiscLayout(const std::wstring& folder, const std::vector<double>& trackDurations, DiscLayout& out) {
    out = {};
    if (folder.empty()) return false;
    std::vector<std::wstring> logs, cues;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((folder + kPathSep + L"*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        std::wstring name = fd.cFileName;
        size_t dot = name.rfind(L'.');
        if (dot == std::wstring::npos) continue;
        std::wstring ext = name.substr(dot + 1);
        for (wchar_t& c : ext) c = (wchar_t)std::towlower(c);
        if (ext == L"log") logs.push_back(folder + kPathSep + name);
        else if (ext == L"cue") cues.push_back(folder + kPathSep + name);
    } while (FindNextFileW(h, &fd) && logs.size() + cues.size() < 64);
    FindClose(h);

    auto accept = [&](const DiscLayout& cand) {
        return !cand.Empty() && (trackDurations.empty() || cand.tracks == trackDurations.size());
    };
    std::string bytes;
    for (const auto& p : logs) {
        DiscLayout cand;
        if (ReadSidecarFile(p, bytes) && ParseRipLogLayout(bytes, cand) && accept(cand)) {
            out = std::move(cand);
            return true;
        }
    }
    for (const auto& p : cues) {
        DiscLayout cand;
        if (ReadSidecarFile(p, bytes) && ParseCueLayout(bytes, trackDurations, cand) && accept(cand)) {
            out = std::move(cand);
            return true;
        }
    }
    return false;
}

SearchResult Search(const std::vector<LocalTrack>& local, online::Cancel& cancel, const Fetch& fetch,
                    const DiscLayout* layout) {
    SearchResult result;
    auto get = [&](const std::string& url, size_t maxBody) {
        return fetch ? fetch(url) : online::Get(url, cancel, 10000, maxBody);
    };
    if (local.empty()) return result;

    // Exact disc-id lookup first when a sidecar .cue or rip .log gave us the CD's table of contents.
    if (layout && !layout->Empty()) {
        const std::string url = "https://musicbrainz.org/ws/2/discid/" + layout->discId + "?toc=" + layout->tocParam +
                                "&inc=recordings+artist-credits+release-groups+labels&fmt=json";
        const online::Reply reply = get(url, 4u << 20);
        if (cancel.Stopped()) return result;
        if (reply.status == 0) {
            result.offline = true;
            return result;
        }
        if (reply.status == 200) {
            for (auto& release : ParseDiscLookup(reply.body, layout->discId, layout->tracks)) {
                Candidate candidate;
                candidate.match = MatchRelease(local, release);
                candidate.release = std::move(release);
                result.candidates.push_back(std::move(candidate));
            }
            if (!result.candidates.empty()) {
                Rank(result);
                result.byDiscId = true;
                return result;
            }
        }
    }
    // The album's title and artist as most of its tracks have them.
    std::map<std::string, size_t> albums, artists;
    for (const auto& t : local) {
        ++albums[t.album];
        ++artists[t.albumArtist.empty() ? t.artist : t.albumArtist];
    }
    auto most = [](const std::map<std::string, size_t>& counts) {
        return std::max_element(counts.begin(), counts.end(), [](auto& a, auto& b) { return a.second < b.second; })->first;
    };
    const std::string album = most(albums), artist = most(artists);
    if (album.empty()) return result;
    auto quoted = [](const std::string& text) {
        std::string out = "\"";
        for (char c : text) {
            if (c == '"' || c == '\\') out += '\\';
            out += c;
        }
        return out + '"';
    };
    std::string query = "release:" + quoted(album);
    if (!artist.empty()) query += " AND artist:" + quoted(artist);
    const online::Reply search = get("https://musicbrainz.org/ws/2/release?query=" + online::UrlEncode(query) +
                                     "&fmt=json&limit=15", 1u << 20);
    if (cancel.Stopped()) return result;
    if (search.status != 200) {
        result.offline = search.status == 0;
        return result;
    }
    std::vector<Release> found = ParseReleaseSearch(search.body);
    // Releases with the album's track count come first, then the search's own order. Each lookup
    // takes a second (MusicBrainz's rate limit), so only the five likeliest are fetched.
    found.erase(std::remove_if(found.begin(), found.end(), [](const Release& r) { return r.score < 50; }), found.end());
    SortObjects(found.begin(), found.end(), [&](const Release& a, const Release& b) {
        return (a.trackCount == local.size()) > (b.trackCount == local.size());
    });
    if (found.size() > 5) found.resize(5);
    for (const auto& summary : found) {
        const online::Reply reply = get("https://musicbrainz.org/ws/2/release/" + summary.id +
                                        "?inc=recordings+artist-credits+release-groups+labels&fmt=json", 4u << 20);
        if (cancel.Stopped()) return result;
        Candidate candidate;
        if (reply.status != 200 || !ParseRelease(reply.body, candidate.release)) continue;
        candidate.release.score = summary.score;
        candidate.match = MatchRelease(local, candidate.release);
        result.candidates.push_back(std::move(candidate));
    }
    Rank(result);
    return result;
}

}  // namespace albumtag
