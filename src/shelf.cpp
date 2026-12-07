// Portable 3D Bookshelf, Crate, Disc Tray, and Library Superpowers model (shelf.h).
#include "shelf.h"

#include "album_editions.h"
#include "sort.h"
#include "streamfile.h"
#include "tag_parse.h"
#include "textcase.h"
#include "ui_spec.h"

#include <algorithm>
#include <cmath>
#include <cwctype>
#include <map>
#include <unordered_map>
#include <unordered_set>

namespace shelf {

namespace {

std::wstring Trim(std::wstring_view s) {
    size_t a = 0, b = s.size();
    while (a < b && iswspace(s[a])) ++a;
    while (b > a && iswspace(s[b - 1])) --b;
    return std::wstring(s.substr(a, b - a));
}

std::wstring ExtractYear(std::wstring_view date) {
    for (size_t i = 0; i + 4 <= date.size(); ++i) {
        if (iswdigit(date[i]) && iswdigit(date[i + 1]) && iswdigit(date[i + 2]) && iswdigit(date[i + 3])) {
            return std::wstring(date.substr(i, 4));
        }
    }
    return {};
}

std::wstring DecadeLabel(std::wstring_view year) {
    if (year.size() < 4) return L"No Year";
    int y = (year[0] - L'0') * 1000 + (year[1] - L'0') * 100 + (year[2] - L'0') * 10 + (year[3] - L'0');
    if (y < 1900 || y > 2199) return L"No Year";
    int dec = (y / 10) * 10;
    return std::to_wstring(dec) + L"s";
}

bool IsLossless(Codec c) {
    return c == Codec::FLAC || c == Codec::ALAC || c == Codec::PCM || c == Codec::DSD || c == Codec::Cord;
}

bool IsMixTrack(const Track& t) {
    return t.Duration() >= ui::kLongTrackSeconds;  // 20+ minutes (mixes, full album rips)
}

bool MatchesTextQuery(const Library& lib, TrackId id, const std::wstring& foldedQuery) {
    if (foldedQuery.empty()) return true;
    const Track& t = lib[id];
    auto has = [&](StringPool::Handle h) {
        if (!h) return false;
        return textcase::SearchFold(lib.Str(h)).find(foldedQuery) != std::wstring::npos;
    };
    if (has(t.title) || has(t.artist) || has(t.albumArtist) || has(t.album) || has(t.genre) ||
        has(t.date) || has(t.grouping))
        return true;
    return textcase::SearchFold(StemOf(lib.Path(id))).find(foldedQuery) != std::wstring::npos;
}

bool DiscMatchesQuery(const Library& lib, const ShelfDisc& d, const std::wstring& foldedQuery) {
    if (foldedQuery.empty()) return true;
    if (textcase::SearchFold(d.title).find(foldedQuery) != std::wstring::npos ||
        textcase::SearchFold(d.artist).find(foldedQuery) != std::wstring::npos ||
        textcase::SearchFold(d.year).find(foldedQuery) != std::wstring::npos ||
        textcase::SearchFold(d.genre).find(foldedQuery) != std::wstring::npos ||
        textcase::SearchFold(d.shelfName).find(foldedQuery) != std::wstring::npos)
        return true;
    for (TrackId id : d.tracks)
        if (MatchesTextQuery(lib, id, foldedQuery)) return true;
    return false;
}

std::wstring StorePath(const std::wstring& dataDir) {
    if (dataDir.empty()) return {};
    std::wstring p = dataDir;
    if (p.back() != L'\\' && p.back() != L'/') p += L'\\';
    return p + L"shelves.ini";
}

bool EqualsFold(std::wstring_view a, std::wstring_view b) {
    return textcase::SearchFold(a) == textcase::SearchFold(b);
}

std::wstring MajorityString(const std::vector<std::wstring>& vals) {
    std::unordered_map<std::wstring, std::pair<size_t, std::wstring>> counts;
    for (const auto& v : vals) {
        if (v.empty()) continue;
        std::wstring k = textcase::SearchFold(v);
        auto& e = counts[k];
        if (e.first == 0) e.second = v;
        ++e.first;
    }
    size_t best = 0;
    std::wstring out;
    for (const auto& [_, p] : counts) {
        if (p.first > best || (p.first == best && p.second < out)) {
            best = p.first;
            out = p.second;
        }
    }
    return out;
}

std::wstring TokenPrefixKey(std::wstring_view s) {
    // Extracts the first 2 significant alphanumeric tokens (lowercased) for smart clustering.
    std::wstring out;
    int words = 0;
    size_t i = 0;
    while (i < s.size() && words < 2) {
        while (i < s.size() && !iswalnum(s[i])) ++i;
        size_t start = i;
        while (i < s.size() && iswalnum(s[i])) ++i;
        if (i > start) {
            std::wstring w = textcase::SearchFold(s.substr(start, i - start));
            // Skip pure track-number prefixes like "01", "1"
            bool digits = !w.empty() && std::all_of(w.begin(), w.end(), [](wchar_t c) { return iswdigit(c) != 0; });
            if (digits && words == 0) continue;
            if (!out.empty()) out += L' ';
            out += w;
            ++words;
        }
    }
    return out;
}

}  // namespace

ShelfStore LoadStore(const std::wstring& dataDir) {
    ShelfStore store;
    const std::wstring path = StorePath(dataDir);
    if (path.empty()) return store;
    FileSource f(path);
    if (!f.Valid()) return store;
    const uint64_t sz = f.Size();
    if (sz == 0 || sz > 2 * 1024 * 1024) return store;
    std::string raw;
    if (!f.Read(0, (size_t)sz, raw)) return store;
    f.Close();

    size_t pos = 0;
    while (pos < raw.size()) {
        size_t nl = raw.find('\n', pos);
        if (nl == std::string::npos) nl = raw.size();
        std::string line = raw.substr(pos, nl - pos);
        pos = nl + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = line.substr(0, eq);
        std::string v = line.substr(eq + 1);
        if (k == "shelf") {
            AddCustomShelf(store, FromUtf8(v));
        } else if (k == "group_by") {
            int g = atoi(v.c_str());
            if (g >= 0 && g < (int)GroupBy::Count) store.groupBy = (GroupBy)g;
        } else if (k == "style") {
            int s = atoi(v.c_str());
            store.style = s == 1 ? VisualStyle::Spines3D
                        : s == 2 ? VisualStyle::Showcase3D
                                 : VisualStyle::Cases3D;
        } else if (k == "show_crate") {
            store.showCrate = v != "0";
        } else if (k == "show_tray") {
            store.showTray = v == "1";
        } else if (k == "player_disc") {
            store.playerCoverDisc = v != "0";
        } else if (k == "capacity_min") {
            int c = atoi(v.c_str());
            if (c == 0 || c == 74 || c == 80) store.trayCapacityMin = c;
        }
    }
    return store;
}

bool SaveStore(const std::wstring& dataDir, const ShelfStore& store) {
    const std::wstring path = StorePath(dataDir);
    if (path.empty()) return false;
    std::string out = "# cordinal shelves\n";
    out += "group_by=" + std::to_string((int)store.groupBy) + "\n";
    out += "style=" + std::to_string((int)store.style) + "\n";
    out += "show_crate=" + std::string(store.showCrate ? "1" : "0") + "\n";
    out += "show_tray=" + std::string(store.showTray ? "1" : "0") + "\n";
    out += "player_disc=" + std::string(store.playerCoverDisc ? "1" : "0") + "\n";
    out += "capacity_min=" + std::to_string(store.trayCapacityMin) + "\n";
    for (const auto& s : store.customShelves) {
        std::wstring clean = Trim(s);
        if (!clean.empty()) out += "shelf=" + ToUtf8(clean) + "\n";
    }
    std::wstring tmp = path + L".tmp";
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    bool ok = WriteFile(h, out.data(), (DWORD)out.size(), &written, nullptr) != 0 && written == out.size();
    if (ok) FlushFileBuffers(h);
    CloseHandle(h);
    if (!ok) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    return true;
}

bool AddCustomShelf(ShelfStore& store, std::wstring_view name) {
    std::wstring clean = Trim(name);
    if (clean.empty()) return false;
    for (const auto& existing : store.customShelves)
        if (EqualsFold(existing, clean)) return false;
    store.customShelves.push_back(std::move(clean));
    return true;
}

bool RemoveCustomShelf(ShelfStore& store, std::wstring_view name) {
    auto it = std::find_if(store.customShelves.begin(), store.customShelves.end(),
                           [&](const std::wstring& s) { return EqualsFold(s, name); });
    if (it == store.customShelves.end()) return false;
    store.customShelves.erase(it);
    return true;
}

bool RenameCustomShelf(ShelfStore& store, std::wstring_view oldName, std::wstring_view newName) {
    std::wstring clean = Trim(newName);
    if (clean.empty()) return false;
    for (const auto& s : store.customShelves)
        if (EqualsFold(s, clean) && !EqualsFold(s, oldName)) return false;
    for (auto& s : store.customShelves) {
        if (EqualsFold(s, oldName)) {
            s = clean;
            return true;
        }
    }
    return false;
}

std::vector<std::wstring> AllCustomShelves(const Library& lib, const ShelfStore& store) {
    std::vector<std::wstring> out;
    std::unordered_set<std::wstring> seen;
    auto push = [&](std::wstring_view name) {
        std::wstring clean = Trim(name);
        if (clean.empty()) return;
        std::wstring key = textcase::SearchFold(clean);
        if (seen.insert(key).second) out.push_back(std::move(clean));
    };
    for (const auto& s : store.customShelves) push(s);
    std::vector<std::wstring> fromLib;
    for (TrackId id = 0; id < lib.Count(); ++id) {
        const Track& t = lib[id];
        if (!t.InLibrary() || !t.grouping) continue;
        std::wstring g = Trim(lib.Str(t.grouping));
        if (!g.empty()) {
            std::wstring key = textcase::SearchFold(g);
            if (seen.insert(key).second) fromLib.push_back(std::move(g));
        }
    }
    SortObjects(fromLib.begin(), fromLib.end(), [](const std::wstring& a, const std::wstring& b) {
        return textcase::SearchFold(a) < textcase::SearchFold(b);
    });
    for (auto& g : fromLib) out.push_back(std::move(g));
    return out;
}

uint32_t FallbackSpineColor(std::wstring_view name, bool dark) {
    uint32_t hash = 2166136261u;
    for (wchar_t c : name) hash = (hash ^ (uint32_t)towlower(c)) * 16777619u;
    double hue = (double)(hash % 360);
    return dark ? HsvColor(hue, 0.44, 0.38) : HsvColor(hue, 0.34, 0.78);
}

CrateCounts CountCrateBuckets(const Library& lib, const std::vector<TrackId>& inboxIds) {
    CrateCounts cc{};
    for (TrackId id = 0; id < lib.Count(); ++id) {
        const Track& t = lib[id];
        if (!t.InLibrary()) continue;
        ++cc.counts[(size_t)CrateBucket::All];
        if (!t.album || (!t.artist && !t.albumArtist)) ++cc.counts[(size_t)CrateBucket::Loose];
        if (!t.date || !t.genre) ++cc.counts[(size_t)CrateBucket::NoYearGenre];
        if (IsMixTrack(t)) ++cc.counts[(size_t)CrateBucket::Mixes];
        if (t.album && t.trackNo == 0) ++cc.counts[(size_t)CrateBucket::Unnumbered];
    }
    for (TrackId id : inboxIds)
        if (lib.Contains(id)) ++cc.counts[(size_t)CrateBucket::Inbox];
    return cc;
}

std::vector<TrackId> BuildCrate(const Library& lib, CrateBucket bucket, std::wstring_view query,
                                const std::vector<TrackId>& inboxIds) {
    const std::wstring folded = textcase::SearchFold(Trim(query));
    std::vector<TrackId> out;
    if (bucket == CrateBucket::Inbox) {
        for (TrackId id : inboxIds) {
            if (!lib.Contains(id)) continue;
            if (MatchesTextQuery(lib, id, folded)) out.push_back(id);
        }
        return out;
    }
    for (TrackId id = 0; id < lib.Count(); ++id) {
        const Track& t = lib[id];
        if (!t.InLibrary()) continue;
        bool match = false;
        switch (bucket) {
            case CrateBucket::Loose: match = !t.album || (!t.artist && !t.albumArtist); break;
            case CrateBucket::NoYearGenre: match = !t.date || !t.genre; break;
            case CrateBucket::Mixes: match = IsMixTrack(t); break;
            case CrateBucket::Unnumbered: match = t.album != 0 && t.trackNo == 0; break;
            case CrateBucket::All: match = true; break;
            default: break;
        }
        if (match && MatchesTextQuery(lib, id, folded)) out.push_back(id);
    }
    SortObjects(out.begin(), out.end(), [&](TrackId a, TrackId b) {
        const Track& ta = lib[a], &tb = lib[b];
        if (bucket == CrateBucket::Mixes && ta.durationMs != tb.durationMs) return ta.durationMs > tb.durationMs;
        std::wstring la = ta.title ? lib.Str(ta.title) : StemOf(lib.Path(a));
        std::wstring lb = tb.title ? lib.Str(tb.title) : StemOf(lib.Path(b));
        return textcase::SearchFold(la) < textcase::SearchFold(lb);
    });
    return out;
}

Bookcase BuildBookcase(const Library& lib, const ShelfStore& store, std::wstring_view query,
                       const std::vector<TrackId>& inboxIds) {
    Bookcase bc;
    const std::wstring foldedQuery = textcase::SearchFold(Trim(query));
    const CrateCounts cc = CountCrateBuckets(lib, inboxIds);
    bc.stats.totalTracks = cc.counts[(size_t)CrateBucket::All];
    bc.stats.looseTracks = cc.counts[(size_t)CrateBucket::Loose];
    bc.stats.mixTracks = cc.counts[(size_t)CrateBucket::Mixes];
    bc.stats.missingMetaTracks = cc.counts[(size_t)CrateBucket::NoYearGenre];
    bc.stats.unnumberedTracks = cc.counts[(size_t)CrateBucket::Unnumbered];
    bc.stats.inboxTracks = cc.counts[(size_t)CrateBucket::Inbox];

    // Group library tracks into album discs. Only tracks with an Album tag become shelf discs;
    // loose untagged tracks live in the Crate (except if the whole library has 0 albums, in which
    // case folder-grouped loose bundles show on an "Unshelved" tier so the shelf is never confusingly blank).
    struct Accum {
        std::wstring key;
        std::wstring title;
        std::vector<TrackId> tracks;
        std::vector<std::wstring> artists, years, genres, shelves;
        uint32_t maxDisc = 1;
        bool hasMix = false, allLossless = true, anyCord = false;
        bool anyUnnumbered = false;
        double seconds = 0.0;
    };
    std::unordered_map<std::wstring, size_t> byKey;
    std::vector<Accum> accums;

    size_t taggedAlbumTracks = 0;
    for (TrackId id = 0; id < lib.Count(); ++id)
        if (lib[id].InLibrary() && lib[id].album) ++taggedAlbumTracks;

    for (TrackId id = 0; id < lib.Count(); ++id) {
        const Track& t = lib[id];
        if (!t.InLibrary()) continue;
        std::wstring album = t.album ? Trim(lib.Str(t.album)) : std::wstring();
        if (album.empty()) {
            if (taggedAlbumTracks > 0) continue;  // loose tracks live in the Crate
            // Fallback when the entire library is untagged: group by parent folder
            std::wstring dir = t.dir ? lib.Str(t.dir) : std::wstring();
            size_t slash = dir.find_last_of(L"\\/");
            album = (slash != std::wstring::npos && slash + 1 < dir.size()) ? dir.substr(slash + 1) : L"Loose Tracks";
        }
        std::wstring artist = t.albumArtist ? Trim(lib.Str(t.albumArtist))
                            : (t.artist ? Trim(lib.Str(t.artist)) : std::wstring());
        std::wstring key = textcase::SearchFold(album) + L"\x1F" +
                           ((t.flags & Track::kCompilation) ? L"va" : textcase::SearchFold(artist));
        auto [it, inserted] = byKey.emplace(key, accums.size());
        if (inserted) {
            Accum a;
            a.key = key;
            a.title = album;
            accums.push_back(std::move(a));
        }
        Accum& a = accums[it->second];
        a.tracks.push_back(id);
        if (!artist.empty()) a.artists.push_back(artist);
        if (t.date) {
            std::wstring yr = ExtractYear(lib.Str(t.date));
            if (!yr.empty()) a.years.push_back(std::move(yr));
        }
        if (t.genre) a.genres.push_back(Trim(lib.Str(t.genre)));
        if (t.grouping) a.shelves.push_back(Trim(lib.Str(t.grouping)));
        uint32_t dMax = std::max<uint32_t>(t.disc, t.discTotal);
        if (dMax > a.maxDisc) a.maxDisc = dMax;
        if (IsMixTrack(t)) a.hasMix = true;
        if (!IsLossless(t.codec)) a.allLossless = false;
        if (t.codec == Codec::Cord) a.anyCord = true;
        if (t.trackNo == 0) a.anyUnnumbered = true;
        a.seconds += t.Duration();
    }

    std::vector<ShelfDisc> allDiscs;
    allDiscs.reserve(accums.size());
    for (auto& a : accums) {
        SortObjects(a.tracks.begin(), a.tracks.end(), [&](TrackId x, TrackId y) {
            const Track& tx = lib[x], &ty = lib[y];
            if (tx.disc != ty.disc) return tx.disc < ty.disc;
            if (tx.trackNo != ty.trackNo) return tx.trackNo < ty.trackNo;
            return x < y;
        });
        ShelfDisc d;
        d.key = std::move(a.key);
        d.title = std::move(a.title);
        d.artist = MajorityString(a.artists);
        d.year = MajorityString(a.years);
        d.genre = MajorityString(a.genres);
        d.shelfName = MajorityString(a.shelves);
        d.tracks = std::move(a.tracks);
        d.coverTrack = d.tracks.empty() ? kInvalidTrack : d.tracks.front();
        d.discCount = std::clamp(a.maxDisc, 1u, 12u);
        d.totalSeconds = a.seconds;
        d.missingArtist = d.artist.empty();
        d.missingYear = d.year.empty();
        d.missingGenre = d.genre.empty();
        d.unnumbered = a.anyUnnumbered;
        d.hasMix = a.hasMix;
        d.lossless = !d.tracks.empty() && a.allLossless;
        d.isCord = a.anyCord;
        d.accentColor = FallbackSpineColor(d.title + L" " + d.artist, true);

        int score = 100;
        std::wstring note;
        auto addNote = [&](std::wstring_view piece) {
            if (!note.empty()) note += L" \x00B7 ";
            note += piece;
        };
        if (d.missingArtist) { score -= 25; addNote(L"no artist"); }
        if (d.missingYear) { score -= 15; addNote(L"no year"); }
        if (d.missingGenre) { score -= 10; addNote(L"no genre"); }
        if (d.unnumbered) { score -= 15; addNote(L"unnumbered"); }
        if (d.isCord) addNote(L".cord");
        else if (d.lossless) addNote(L"lossless");
        if (d.discCount > 1) addNote(std::to_wstring(d.discCount) + L" discs");
        if (d.hasMix) addNote(L"mix");
        d.healthScore = std::max(0, score);
        d.healthNote = std::move(note);

        if (!d.shelfName.empty()) ++bc.stats.shelvedDiscs;
        if (DiscMatchesQuery(lib, d, foldedQuery)) allDiscs.push_back(std::move(d));
    }
    bc.stats.totalDiscs = allDiscs.size();

    // Sort discs consistently inside each shelf: Year desc / Title asc or Artist / Title
    SortObjects(allDiscs.begin(), allDiscs.end(), [](const ShelfDisc& a, const ShelfDisc& b) {
        std::wstring ka = textcase::SearchFold(a.title), kb = textcase::SearchFold(b.title);
        if (ka != kb) return ka < kb;
        return textcase::SearchFold(a.artist) < textcase::SearchFold(b.artist);
    });

    if (store.groupBy == GroupBy::Custom) {
        const auto shelves = AllCustomShelves(lib, store);
        std::unordered_map<std::wstring, size_t> rowIndex;
        for (const auto& name : shelves) {
            ShelfRow r;
            r.name = name;
            r.targetTag = name;
            r.isCustom = true;
            rowIndex[textcase::SearchFold(name)] = bc.rows.size();
            bc.rows.push_back(std::move(r));
        }
        ShelfRow unshelved;
        unshelved.name = shelves.empty() ? L"All Albums (Create a shelf or drag discs here)" : L"Unshelved";
        unshelved.targetTag = L"";
        unshelved.isUnshelved = true;
        for (auto& d : allDiscs) {
            if (!d.shelfName.empty()) {
                auto it = rowIndex.find(textcase::SearchFold(d.shelfName));
                if (it != rowIndex.end()) {
                    bc.rows[it->second].discs.push_back(std::move(d));
                    continue;
                }
            }
            unshelved.discs.push_back(std::move(d));
        }
        if (!unshelved.discs.empty() || bc.rows.empty()) bc.rows.push_back(std::move(unshelved));
        return bc;
    }

    // Group by Artist, Genre, Decade, or Format.
    std::map<std::wstring, size_t> rowByKey;
    for (auto& d : allDiscs) {
        std::wstring label, tag, sortKey;
        switch (store.groupBy) {
            case GroupBy::Artist:
                label = d.artist.empty() ? L"Unknown Artist" : d.artist;
                tag = d.artist;
                sortKey = d.artist.empty() ? L"\xFFFF" : textcase::SearchFold(label);
                break;
            case GroupBy::Genre:
                label = d.genre.empty() ? L"No Genre" : d.genre;
                tag = d.genre;
                sortKey = d.genre.empty() ? L"\xFFFF" : textcase::SearchFold(label);
                break;
            case GroupBy::Decade:
                label = DecadeLabel(d.year);
                tag = d.year.size() >= 4 ? d.year.substr(0, 3) + L"0" : L"";
                // Reverse chronological decades so 2020s come first!
                sortKey = label == L"No Year" ? L"\xFFFF" : std::wstring(1, (wchar_t)(9999 - _wtoi(label.c_str())));
                break;
            case GroupBy::Format:
                if (d.isCord) { label = L".cord Lossless"; sortKey = L"0"; }
                else if (d.lossless) { label = L"Lossless"; sortKey = L"1"; }
                else if (d.hasMix) { label = L"Long Mixes"; sortKey = L"2"; }
                else { label = L"Lossy / Standard"; sortKey = L"3"; }
                break;
            default: break;
        }
        auto [it, inserted] = rowByKey.emplace(sortKey, bc.rows.size());
        if (inserted) {
            ShelfRow r;
            r.name = label;
            r.targetTag = tag;
            r.isUnshelved = tag.empty() && store.groupBy != GroupBy::Format;
            bc.rows.push_back(std::move(r));
        }
        bc.rows[it->second].discs.push_back(std::move(d));
    }
    // Reorder bc.rows according to rowByKey's sorted map order.
    std::vector<ShelfRow> ordered;
    ordered.reserve(bc.rows.size());
    for (const auto& [_, idx] : rowByKey) ordered.push_back(std::move(bc.rows[idx]));
    bc.rows = std::move(ordered);
    return bc;
}

void SyncDiscTrayMetrics(const Library& lib, DiscTray& tray) {
    double secs = 0.0;
    for (TrackId id : tray.draft.tracks)
        if (lib.Contains(id)) secs += lib[id].Duration();
    tray.totalSeconds = secs;
    if (tray.capacityMin > 0) {
        tray.fillRatio = (float)(secs / (tray.capacityMin * 60.0));
    } else {
        tray.fillRatio = tray.draft.tracks.empty() ? 0.0f : std::min(1.0f, 0.25f + 0.06f * (float)tray.draft.tracks.size());
    }
}

size_t AddTracksToTray(const Library& lib, DiscTray& tray, const std::vector<TrackId>& ids) {
    if (ids.empty()) return 0;
    size_t added = 0;
    if (tray.draft.tracks.empty()) {
        tray.draft = DraftAlbum(lib, ids);
        added = tray.draft.tracks.size();
        // Inherit majority grouping if tracks share one
        std::vector<std::wstring> shelves;
        for (TrackId id : tray.draft.tracks)
            if (lib.Contains(id) && lib[id].grouping) shelves.push_back(Trim(lib.Str(lib[id].grouping)));
        if (tray.shelfName.empty()) tray.shelfName = MajorityString(shelves);
    } else {
        added = AddAlbumTracks(lib, tray.draft, ids);
    }
    if (added) tray.dirty = true;
    SyncDiscTrayMetrics(lib, tray);
    return added;
}

void LoadDiscIntoTray(const Library& lib, DiscTray& tray, const ShelfDisc& disc) {
    tray.draft = DraftAlbum(lib, disc.tracks);
    if (tray.draft.title.empty()) tray.draft.title = disc.title;
    if (tray.draft.artist.empty()) tray.draft.artist = disc.artist;
    if (tray.draft.date.empty()) tray.draft.date = disc.year;
    if (tray.draft.genre.empty()) tray.draft.genre = disc.genre;
    tray.shelfName = disc.shelfName;
    tray.dirty = false;
    SyncDiscTrayMetrics(lib, tray);
}

void ClearDiscTray(DiscTray& tray) {
    int cap = tray.capacityMin;
    tray = DiscTray{};
    tray.capacityMin = cap;
}

std::vector<std::pair<TrackId, TagEdit>> BuildDiscTrayEdits(const Library& lib, const DiscTray& tray) {
    auto edits = AlbumEdits(lib, tray.draft);
    const std::wstring shelf = Trim(tray.shelfName);
    if (shelf.empty()) return edits;
    std::unordered_map<TrackId, size_t> index;
    for (size_t i = 0; i < edits.size(); ++i) index[edits[i].first] = i;
    const std::string shelfUtf8 = ToUtf8(shelf);
    for (TrackId id : tray.draft.tracks) {
        if (!lib.Contains(id)) continue;
        std::wstring cur = lib[id].grouping ? Trim(lib.Str(lib[id].grouping)) : std::wstring();
        if (cur == shelf) continue;
        auto it = index.find(id);
        if (it != index.end()) {
            edits[it->second].second.grouping = shelfUtf8;
        } else {
            TagEdit e;
            e.grouping = shelfUtf8;
            index[id] = edits.size();
            edits.push_back({id, std::move(e)});
        }
    }
    return edits;
}

std::wstring CleanTitleJunk(std::wstring_view raw) {
    std::wstring s = Trim(raw);
    if (s.empty()) return s;
    // If there are underscores and no spaces at all (e.g. "tv_world"), leave intentional short snake_case
    // alone unless there are 2+ underscores and length > 14 (typical download filenames).
    size_t underscores = std::count(s.begin(), s.end(), L'_');
    if (underscores >= 2 && s.find(L' ') == std::wstring::npos && s.size() > 14) {
        std::replace(s.begin(), s.end(), L'_', L' ');
    }
    // Strip trailing bracketed/parenthesized video/download suffixes repeatedly.
    static const wchar_t* const kJunk[] = {
        L"official audio", L"official video", L"official music video", L"official lyric video",
        L"lyric video", L"lyrics", L"music video", L"audio", L"hq", L"hd", L"4k", L"1080p", L"720p",
        L"full hd", L"visualizer", L"official visualizer", L"topic", L"explicit",
    };
    bool changed = true;
    while (changed) {
        changed = false;
        s = Trim(s);
        if (s.size() >= 3 && (s.back() == L')' || s.back() == L']')) {
            wchar_t open = s.back() == L')' ? L'(' : L'[';
            size_t lp = s.rfind(open);
            if (lp != std::wstring::npos && lp > 0) {
                std::wstring inside = textcase::SearchFold(Trim(std::wstring_view(s).substr(lp + 1, s.size() - lp - 2)));
                bool strip = false;
                for (const wchar_t* j : kJunk) {
                    if (inside == j) { strip = true; break; }
                }
                // Also strip browser duplicate suffixes like " (1)", " (2)", " (3)"
                if (!strip && !inside.empty() && inside.size() <= 2 &&
                    std::all_of(inside.begin(), inside.end(), [](wchar_t c) { return iswdigit(c) != 0; })) {
                    strip = true;
                }
                if (strip) {
                    s = Trim(std::wstring_view(s).substr(0, lp));
                    changed = true;
                }
            }
        }
    }
    // Collapse repeated spaces
    std::wstring out;
    out.reserve(s.size());
    bool prevSpace = false;
    for (wchar_t c : s) {
        bool sp = iswspace(c) != 0;
        if (sp && prevSpace) continue;
        out.push_back(sp ? L' ' : c);
        prevSpace = sp;
    }
    return Trim(out);
}

std::vector<std::pair<TrackId, TagEdit>> PlanCleanTitles(const Library& lib, const std::vector<TrackId>& ids) {
    std::vector<std::pair<TrackId, TagEdit>> out;
    for (TrackId id : ids) {
        if (!lib.Contains(id) || !CanWriteTags(lib.Path(id))) continue;
        const Track& t = lib[id];
        std::wstring current = t.title ? lib.Str(t.title) : StemOf(lib.Path(id));
        std::wstring cleaned = CleanTitleJunk(current);
        if (!cleaned.empty() && cleaned != current) {
            TagEdit e;
            e.title = ToUtf8(cleaned);
            out.push_back({id, std::move(e)});
        }
    }
    return out;
}

std::vector<std::pair<TrackId, TagEdit>> PlanSmartSplit(const Library& lib, const std::vector<TrackId>& ids) {
    static const wchar_t* const kPatterns[] = {
        L"%track%. %artist% - %title%",
        L"%artist% - %title% (%year%)",
        L"%artist% - %title%",
        L"%track% - %title%",
    };
    std::vector<std::pair<TrackId, TagEdit>> out;
    for (TrackId id : ids) {
        if (!lib.Contains(id) || !CanWriteTags(lib.Path(id))) continue;
        const Track& t = lib[id];
        std::wstring src = t.title ? lib.Str(t.title) : StemOf(lib.Path(id));
        for (const wchar_t* pat : kPatterns) {
            TagEdit edit;
            std::wstring summary;
            if (tagparse::MatchPattern(src, pat, lib, id, false, edit, summary) && !edit.Empty()) {
                out.push_back({id, std::move(edit)});
                break;
            }
        }
    }
    return out;
}

std::vector<TrackId> FindSimilarCrateTracks(const Library& lib, TrackId seedId, const std::vector<TrackId>& crateIds) {
    std::vector<TrackId> out;
    if (!lib.Contains(seedId)) return out;
    const Track& seed = lib[seedId];
    const std::wstring seedTitle = seed.title ? lib.Str(seed.title) : StemOf(lib.Path(seedId));
    const std::wstring seedKey = TokenPrefixKey(seedTitle);
    // Also check first single word if >= 5 chars (e.g. "deltarune", "undertale")
    std::wstring firstWord;
    if (size_t sp = seedKey.find(L' '); sp != std::wstring::npos) firstWord = seedKey.substr(0, sp);
    else firstWord = seedKey;
    const bool useFirstWord = firstWord.size() >= 5;

    for (TrackId id : crateIds) {
        if (!lib.Contains(id)) continue;
        if (id == seedId) { out.push_back(id); continue; }
        const Track& t = lib[id];
        const std::wstring title = t.title ? lib.Str(t.title) : StemOf(lib.Path(id));
        const std::wstring folded = textcase::SearchFold(title);
        const std::wstring key = TokenPrefixKey(title);
        bool match = (!seedKey.empty() && key == seedKey) ||
                     (useFirstWord && folded.find(firstWord) != std::wstring::npos);
        if (match) out.push_back(id);
    }
    if (out.size() <= 1 && seed.dir) {
        // Fallback: same folder if title prefix only matched the seed
        out.clear();
        for (TrackId id : crateIds)
            if (lib.Contains(id) && lib[id].dir == seed.dir) out.push_back(id);
    }
    return out;
}

std::vector<std::pair<TrackId, TagEdit>> BuildAssignShelfEdits(const Library& lib, const std::vector<TrackId>& ids,
                                                               std::wstring_view shelfName) {
    const std::wstring clean = Trim(shelfName);
    const std::string utf8 = ToUtf8(clean);
    std::vector<std::pair<TrackId, TagEdit>> out;
    for (TrackId id : ids) {
        if (!lib.Contains(id) || !CanWriteTags(lib.Path(id))) continue;
        std::wstring cur = lib[id].grouping ? Trim(lib.Str(lib[id].grouping)) : std::wstring();
        if (cur == clean) continue;
        TagEdit e;
        e.grouping = utf8;  // "" clears grouping
        out.push_back({id, std::move(e)});
    }
    return out;
}

std::vector<std::pair<TrackId, TagEdit>> BuildDropOnShelfEdits(const Library& lib, const std::vector<TrackId>& ids,
                                                               GroupBy groupBy, std::wstring_view targetTag) {
    if (groupBy == GroupBy::Custom) return BuildAssignShelfEdits(lib, ids, targetTag);
    const std::wstring clean = Trim(targetTag);
    const std::string utf8 = ToUtf8(clean);
    std::vector<std::pair<TrackId, TagEdit>> out;
    for (TrackId id : ids) {
        if (!lib.Contains(id) || !CanWriteTags(lib.Path(id))) continue;
        const Track& t = lib[id];
        TagEdit e;
        switch (groupBy) {
            case GroupBy::Artist: {
                std::wstring cur = t.albumArtist ? Trim(lib.Str(t.albumArtist)) : std::wstring();
                if (cur != clean) e.albumArtist = utf8;
                if (!t.artist && !clean.empty()) e.artist = utf8;
                break;
            }
            case GroupBy::Genre: {
                std::wstring cur = t.genre ? Trim(lib.Str(t.genre)) : std::wstring();
                if (cur != clean) e.genre = utf8;
                break;
            }
            case GroupBy::Decade: {
                if (clean.empty()) {
                    if (t.date) e.date = "";
                } else {
                    std::wstring cur = t.date ? ExtractYear(lib.Str(t.date)) : std::wstring();
                    if (DecadeLabel(cur) != DecadeLabel(clean)) e.date = utf8;
                }
                break;
            }
            default: break;
        }
        if (!e.Empty()) out.push_back({id, std::move(e)});
    }
    return out;
}

std::vector<std::pair<TrackId, TagEdit>> BuildMergeIntoDiscEdits(const Library& lib,
                                                                 const std::vector<TrackId>& incomingIds,
                                                                 const ShelfDisc& targetDisc) {
    std::vector<std::pair<TrackId, TagEdit>> out;
    if (targetDisc.title.empty() || incomingIds.empty()) return out;
    std::unordered_set<TrackId> existing(targetDisc.tracks.begin(), targetDisc.tracks.end());
    uint32_t nextTrackNo = 0;
    for (TrackId id : targetDisc.tracks)
        if (lib.Contains(id)) nextTrackNo = std::max<uint32_t>(nextTrackNo, lib[id].trackNo);
    if (nextTrackNo == 0) nextTrackNo = (uint32_t)targetDisc.tracks.size();

    std::vector<TrackId> toAdd;
    for (TrackId id : incomingIds)
        if (lib.Contains(id) && !existing.count(id) && CanWriteTags(lib.Path(id))) toAdd.push_back(id);
    if (toAdd.empty()) return out;

    const uint32_t total = nextTrackNo + (uint32_t)toAdd.size();
    const std::string albumUtf8 = ToUtf8(targetDisc.title);
    const std::string artistUtf8 = ToUtf8(targetDisc.artist);
    const std::string yearUtf8 = ToUtf8(targetDisc.year);
    const std::string genreUtf8 = ToUtf8(targetDisc.genre);
    const std::string shelfUtf8 = ToUtf8(targetDisc.shelfName);

    for (TrackId id : toAdd) {
        const Track& t = lib[id];
        TagEdit e;
        e.album = albumUtf8;
        if (!artistUtf8.empty()) {
            e.albumArtist = artistUtf8;
            if (!t.artist) e.artist = artistUtf8;
        }
        if (!yearUtf8.empty() && !t.date) e.date = yearUtf8;
        if (!genreUtf8.empty() && !t.genre) e.genre = genreUtf8;
        if (!shelfUtf8.empty()) e.grouping = shelfUtf8;
        e.track = ++nextTrackNo;
        e.trackTotal = total;
        out.push_back({id, std::move(e)});
    }
    return out;
}

}  // namespace shelf
