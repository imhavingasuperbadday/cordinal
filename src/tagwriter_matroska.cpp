// Atomic Matroska/WebM tag and cover-art writer (tagwriter.h). Rebuilds the Segment metadata
// elements (SeekHead, Info, Tracks, Tags, Attachments, Chapters) ahead of the Clusters, copies
// every Cluster byte-for-byte via FileRewrite, and adjusts Cues offsets so seeking stays exact.
// Any read/write/format error leaves the original file byte-identical.
#include "tagwriter.h"
#include "audio_encode.h"
#include "streamfile.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace {

using sv = std::string_view;

bool ReadVint(sv b, size_t& p, uint64_t& val, bool isId, bool& unknown) {
    if (p >= b.size()) return false;
    int w = 0;
    for (int k = 1; k <= 8; ++k) if ((uint8_t)b[p] & (0x80 >> (k - 1))) { w = k; break; }
    if (!w || (isId && w > 4) || p + (size_t)w > b.size()) return false;
    val = isId ? (uint8_t)b[p] : ((uint8_t)b[p] & (0xFFu >> w));
    unknown = !isId && val == (uint64_t)(0xFFu >> w);
    for (int i = 1; i < w; ++i) {
        const uint8_t c = (uint8_t)b[p + (size_t)i];
        val = (val << 8) | c;
        if (c != 0xFF) unknown = false;
    }
    p += (size_t)w;
    return true;
}

bool NextChild(sv b, size_t& p, uint32_t& id, sv& body, size_t& rawStart) {
    rawStart = p;
    uint64_t rawId = 0, sz = 0;
    bool u1 = false, unk = false;
    if (!ReadVint(b, p, rawId, true, u1) || !ReadVint(b, p, sz, false, unk) || unk || sz > b.size() - p) return false;
    id = (uint32_t)rawId;
    body = b.substr(p, (size_t)sz);
    p += (size_t)sz;
    return true;
}

uint64_t ReadUInt(sv v) {
    uint64_t r = 0;
    for (unsigned char c : v) r = (r << 8) | c;
    return r;
}

std::string Upper(sv s) {
    std::string r(s);
    for (char& c : r) c = (char)std::toupper((unsigned char)c);
    return r;
}

bool IsSegmentTopLevel(uint32_t id) {
    return id == 0x1F43B675 || id == 0x1654AE6B || id == 0x1549A966 || id == 0x1C53BB6B ||
           id == 0x1254C367 || id == 0x114D9B74 || id == 0x1043A770 || id == 0x1941A469;
}

bool ReadFileElemHeader(FileSource& src, uint64_t at, uint64_t end, uint32_t& id, uint64_t& payloadAt, uint64_t& elemEnd,
                        bool& unknown) {
    if (at >= end) return false;
    std::string hdr;
    const size_t want = (size_t)std::min<uint64_t>(12, end - at);
    if (!src.Read(at, want, hdr) || hdr.empty()) return false;
    size_t p = 0;
    uint64_t rawId = 0, size = 0;
    bool u1 = false;
    if (!ReadVint(hdr, p, rawId, true, u1) || !ReadVint(hdr, p, size, false, unknown)) return false;
    id = (uint32_t)rawId;
    payloadAt = at + p;
    if (unknown) {
        elemEnd = end;
    } else {
        if (size > end - payloadAt) return false;
        elemEnd = payloadAt + size;
    }
    return true;
}

std::string UpdateInfoTitle(sv infoBody, const std::string& newTitle) {
    std::string body, out;
    size_t p = 0, start = 0;
    uint32_t id = 0;
    sv v;
    while (NextChild(infoBody, p, id, v, start))
        if (id != 0x7BA9) body.append(infoBody.data() + start, p - start);
    if (!newTitle.empty()) ebml::Elem(body, 0x7BA9, newTitle);
    ebml::Elem(out, 0x1549A966, body);
    return out;
}

bool IsImageAttachment(sv fileBody) {
    size_t p = 0, start = 0;
    uint32_t id = 0;
    sv v;
    while (NextChild(fileBody, p, id, v, start)) {
        if (id == 0x4660 && Upper(v).rfind("IMAGE/", 0) == 0) return true;
        if (id == 0x466E) {
            const std::string u = Upper(v);
            if (u.find("COVER") != std::string::npos || u.find("FRONT") != std::string::npos) return true;
        }
    }
    return false;
}

std::string UpdateAttachments(sv oldBody, const std::string& cover) {
    std::string body, out;
    size_t p = 0, start = 0;
    uint32_t id = 0;
    sv v;
    while (NextChild(oldBody, p, id, v, start))
        if (id != 0x61A7 || !IsImageAttachment(v)) body.append(oldBody.data() + start, p - start);
    ebml::CoverAttachment(body, cover, 1);
    if (!body.empty()) ebml::Elem(out, 0x1941A469, body);
    return out;
}

bool ShiftCues(sv cuesBody, int64_t delta, std::string& out) {
    std::string body, ptOut, tpOut;
    body.reserve(cuesBody.size() + 64);
    size_t p = 0, s0 = 0;
    uint32_t id = 0;
    sv pt;
    while (p < cuesBody.size()) {
        if (!NextChild(cuesBody, p, id, pt, s0)) return false;
        if (id != 0xBB) { body.append(cuesBody.data() + s0, p - s0); continue; }
        ptOut.clear();
        size_t q = 0, s1 = 0;
        uint32_t cid = 0;
        sv cv;
        while (q < pt.size()) {
            if (!NextChild(pt, q, cid, cv, s1)) return false;
            if (cid != 0xB7) { ptOut.append(pt.data() + s1, q - s1); continue; }
            tpOut.clear();
            size_t r = 0, s2 = 0;
            uint32_t tid = 0;
            sv tv;
            while (r < cv.size()) {
                if (!NextChild(cv, r, tid, tv, s2)) return false;
                if (tid == 0xF1 && tv.size() <= 8) {
                    const int64_t pos = (int64_t)ReadUInt(tv) + delta;
                    if (pos < 0) return false;
                    ebml::UInt(tpOut, 0xF1, (uint64_t)pos);
                } else {
                    tpOut.append(cv.data() + s2, r - s2);
                }
            }
            ebml::Elem(ptOut, 0xB7, tpOut);
        }
        ebml::Elem(body, 0xBB, ptOut);
    }
    out.clear();
    ebml::Elem(out, 0x1C53BB6B, body);
    return true;
}

bool KeyMatches(sv upperKey, const char* spec) {
    // Pipe-separated list of uppercase keys, e.g. "DATE_RELEASED|DATE|DATE_RECORDED|YEAR".
    for (const char* p = spec; *p;) {
        const char* bar = strchr(p, '|');
        const size_t len = bar ? (size_t)(bar - p) : strlen(p);
        if (upperKey.size() == len && memcmp(upperKey.data(), p, len) == 0) return true;
        if (!bar) break;
        p = bar + 1;
    }
    return false;
}

bool ReadBounded(FileSource& src, uint64_t at, uint64_t size, uint64_t limit, std::string& dst, std::wstring& err) {
    if (size <= limit && src.Read(at, (size_t)size, dst)) return true;
    err = L"Couldn't read the Matroska/WebM file.";
    return false;
}

}  // namespace

bool WriteTagsMatroska(const std::wstring& path, const TagEdit& edit, std::wstring& error) {
    static constexpr wchar_t kDamaged[] = L"The Matroska/WebM container is damaged or unsupported.";
    error = L"Couldn't read the Matroska/WebM file.";

    FileSource src(path);
    if (!src.Valid() || src.Size() < 16) return false;
    const uint64_t fileSize = src.Size();
    uint32_t hdrId = 0;
    uint64_t hdrPayload = 0, hdrEnd = 0;
    bool hdrUnknown = false;
    if (!ReadFileElemHeader(src, 0, fileSize, hdrId, hdrPayload, hdrEnd, hdrUnknown) || hdrId != 0x1A45DFA3 ||
        hdrUnknown || hdrEnd > (1u << 20)) { error = kDamaged; return false; }
    std::string ebmlHeader;
    if (!src.Read(0, (size_t)hdrEnd, ebmlHeader)) return false;

    uint64_t at = hdrEnd, segFirst = 0, segEnd = 0;
    uint32_t segId = 0;
    bool segUnknown = false;
    error = kDamaged;
    while (at < fileSize) {
        if (!ReadFileElemHeader(src, at, fileSize, segId, segFirst, segEnd, segUnknown)) return false;
        if (segId == 0x18538067) break;
        if (segUnknown) return false;
        at = segEnd;
    }
    if (segId != 0x18538067) return false;

    struct Range { uint64_t at = 0, size = 0; };
    std::string infoRaw, infoBody, tracksRaw, tagsBody, attachmentsRaw, attachmentsBody, chaptersRaw, cuesBody;
    std::vector<Range> clusterRanges;
    uint64_t oldFirstClusterRel = UINT64_MAX;
    bool sawCues = false;

    at = segFirst;
    while (at < segEnd) {
        uint32_t id = 0;
        uint64_t pAt = 0, eEnd = 0;
        bool unk = false;
        if (!ReadFileElemHeader(src, at, segEnd, id, pAt, eEnd, unk)) return false;
        if (id == 0x1F43B675) {
            if (oldFirstClusterRel == UINT64_MAX) oldFirstClusterRel = at - segFirst;
            if (unk) {
                uint64_t scan = pAt;
                while (scan < segEnd) {
                    uint32_t cid = 0;
                    uint64_t cp = 0, ce = 0;
                    bool cunk = false;
                    if (!ReadFileElemHeader(src, scan, segEnd, cid, cp, ce, cunk)) return false;
                    if (IsSegmentTopLevel(cid)) break;
                    if (cunk) return false;
                    scan = ce;
                }
                eEnd = scan;
            }
            if (!clusterRanges.empty() && clusterRanges.back().at + clusterRanges.back().size == at)
                clusterRanges.back().size += eEnd - at;
            else clusterRanges.push_back({at, eEnd - at});
            at = eEnd;
            continue;
        }
        if (unk) return false;
        const uint64_t elemSize = eEnd - at, payloadSize = eEnd - pAt;
        if (id == 0x1549A966 && infoRaw.empty()) {
            if (!ReadBounded(src, at, elemSize, 4u << 20, infoRaw, error)) return false;
            infoBody.assign(infoRaw.data() + (pAt - at), (size_t)payloadSize);
        } else if (id == 0x1654AE6B && tracksRaw.empty()) {
            if (!ReadBounded(src, at, elemSize, 16u << 20, tracksRaw, error)) return false;
        } else if (id == 0x1254C367) {
            std::string chunk;
            if (!ReadBounded(src, pAt, payloadSize, 16u << 20, chunk, error)) return false;
            tagsBody += chunk;
        } else if (id == 0x1941A469) {
            if (!ReadBounded(src, at, elemSize, 64u << 20, attachmentsRaw, error)) return false;
            attachmentsBody.assign(attachmentsRaw.data() + (pAt - at), (size_t)payloadSize);
        } else if (id == 0x1043A770 && chaptersRaw.empty()) {
            if (!ReadBounded(src, at, elemSize, 4u << 20, chaptersRaw, error)) return false;
        } else if (id == 0x1C53BB6B && !sawCues) {
            if (!ReadBounded(src, pAt, payloadSize, 16u << 20, cuesBody, error)) return false;
            sawCues = true;
        }
        at = eEnd;
    }

    if (infoRaw.empty() || tracksRaw.empty() || clusterRanges.empty()) return false;
    error.clear();

    static const struct { const char *key, *drop; const std::optional<std::string> TagEdit::*field; } kTextFields[] = {
        {"TITLE", "TITLE", &TagEdit::title},
        {"ARTIST", "ARTIST|AUTHOR", &TagEdit::artist},
        {"ALBUM", "ALBUM", &TagEdit::album},
        {"ALBUM_ARTIST", "ALBUM_ARTIST|ALBUMARTIST|ALBUM ARTIST", &TagEdit::albumArtist},
        {"GENRE", "GENRE|CONTENT_TYPE", &TagEdit::genre},
        {"DATE_RELEASED", "DATE_RELEASED|DATE|DATE_RECORDED|YEAR", &TagEdit::date},
        {"COMPOSER", "COMPOSER", &TagEdit::composer},
        {"COMMENT", "COMMENT|DESCRIPTION|SUMMARY", &TagEdit::comment},
        {"GROUPING", "GROUPING|CONTENTGROUP", &TagEdit::grouping},
        {"PUBLISHER", "PUBLISHER|LABEL|ORGANIZATION", &TagEdit::label},
        {"LYRICS", "LYRICS|UNSYNCEDLYRICS", &TagEdit::lyrics},
        {"REPLAYGAIN_TRACK_GAIN", "REPLAYGAIN_TRACK_GAIN", &TagEdit::rgTrackGain},
        {"REPLAYGAIN_TRACK_PEAK", "REPLAYGAIN_TRACK_PEAK", &TagEdit::rgTrackPeak},
        {"REPLAYGAIN_ALBUM_GAIN", "REPLAYGAIN_ALBUM_GAIN", &TagEdit::rgAlbumGain},
        {"REPLAYGAIN_ALBUM_PEAK", "REPLAYGAIN_ALBUM_PEAK", &TagEdit::rgAlbumPeak},
        {"R128_TRACK_GAIN", "R128_TRACK_GAIN", &TagEdit::r128TrackGain},
        {"R128_ALBUM_GAIN", "R128_ALBUM_GAIN", &TagEdit::r128AlbumGain},
        {"FMPS_RATING", "FMPS_RATING", &TagEdit::rating},
        {"FMPS_PLAYCOUNT", "FMPS_PLAYCOUNT", &TagEdit::playCount},
        {"MUSICBRAINZ_ALBUMID", "MUSICBRAINZ_ALBUMID|MUSICBRAINZ_RELEASEID|MUSICBRAINZ ALBUM ID|MUSICBRAINZ RELEASE ID", &TagEdit::musicBrainzRelease},
        {"MUSICBRAINZ_RELEASEGROUPID", "MUSICBRAINZ_RELEASEGROUPID|MUSICBRAINZ RELEASE GROUP ID", &TagEdit::musicBrainzReleaseGroup},
    };
    static const struct { const char *key, *drop; const std::optional<uint32_t> TagEdit::*field; } kNumFields[] = {
        {"TRACKNUMBER", "TRACKNUMBER|TRACK|PART_NUMBER", &TagEdit::track},
        {"TRACKTOTAL", "TRACKTOTAL|TOTALTRACKS|TOTAL_PARTS", &TagEdit::trackTotal},
        {"DISCNUMBER", "DISCNUMBER|DISC", &TagEdit::disc},
        {"DISCTOTAL", "DISCTOTAL|TOTALDISCS", &TagEdit::discTotal},
        {"BPM", "BPM", &TagEdit::bpm},
    };

    // Stream unedited SimpleTags straight into `simpleTags`, then append edited fields.
    std::string simpleTags;
    {
        size_t p = 0, s0 = 0;
        uint32_t id = 0;
        sv v;
        while (NextChild(tagsBody, p, id, v, s0)) {
            if (id != 0x7373) continue;
            size_t tp = 0, s1 = 0;
            uint32_t cid = 0;
            sv cv;
            while (NextChild(v, tp, cid, cv, s1)) {
                if (cid != 0x67C8) continue;
                sv name, val, sv2;
                size_t sp = 0, s2 = 0;
                uint32_t sid = 0;
                while (NextChild(cv, sp, sid, sv2, s2)) {
                    if (sid == 0x45A3) name = sv2;
                    else if (sid == 0x4487) val = sv2;
                }
                if (name.empty() || val.empty()) continue;
                const std::string uk = Upper(name);
                bool drop = edit.compilation && KeyMatches(uk, "COMPILATION");
                for (const auto& f : kTextFields)
                    if (!drop && (edit.*f.field) && KeyMatches(uk, f.drop)) drop = true;
                for (const auto& f : kNumFields)
                    if (!drop && (edit.*f.field) && KeyMatches(uk, f.drop)) drop = true;
                if (!drop) ebml::SimpleTag(simpleTags, name, val);
            }
        }
    }
    for (const auto& f : kTextFields)
        if (const auto& opt = edit.*f.field; opt && !opt->empty()) ebml::SimpleTag(simpleTags, f.key, *opt);
    for (const auto& f : kNumFields)
        if (const auto& opt = edit.*f.field; opt && *opt) ebml::SimpleTag(simpleTags, f.key, std::to_string(*opt));
    if (edit.compilation && *edit.compilation) ebml::SimpleTag(simpleTags, "COMPILATION", "1");

    if (edit.title) infoRaw = UpdateInfoTitle(infoBody, *edit.title);
    std::string tagsRaw;
    if (!simpleTags.empty()) {
        std::string tagBody("\x63\xC0\x84\x68\xCA\x81\x32", 7), tagElem;
        tagBody += simpleTags;
        ebml::Elem(tagElem, 0x7373, tagBody);
        ebml::Elem(tagsRaw, 0x1254C367, tagElem);
    }
    if (edit.cover) attachmentsRaw = UpdateAttachments(attachmentsBody, *edit.cover);

    std::vector<std::pair<uint32_t, uint64_t>> seeks{{0x1549A966, 0}, {0x1654AE6B, 0}};
    if (!tagsRaw.empty()) seeks.push_back({0x1254C367, 0});
    if (!attachmentsRaw.empty()) seeks.push_back({0x1941A469, 0});
    if (!chaptersRaw.empty()) seeks.push_back({0x1043A770, 0});
    if (sawCues) seeks.push_back({0x1C53BB6B, 0});

    const size_t seekHeadSize = ebml::SeekHead(seeks).size();
    uint64_t pos = seekHeadSize;
    size_t si = 0;
    seeks[si++].second = pos; pos += infoRaw.size();
    seeks[si++].second = pos; pos += tracksRaw.size();
    if (!tagsRaw.empty()) { seeks[si++].second = pos; pos += tagsRaw.size(); }
    if (!attachmentsRaw.empty()) { seeks[si++].second = pos; pos += attachmentsRaw.size(); }
    if (!chaptersRaw.empty()) { seeks[si++].second = pos; pos += chaptersRaw.size(); }

    const uint64_t newFirstClusterRel = pos;
    for (const auto& r : clusterRanges) pos += r.size;

    std::string cuesRaw;
    if (sawCues) {
        seeks[si++].second = pos;
        const int64_t delta = (int64_t)newFirstClusterRel - (int64_t)oldFirstClusterRel;
        if (!ShiftCues(cuesBody, delta, cuesRaw)) cuesRaw.clear();
        pos += cuesRaw.size();
    }
    if (sawCues && cuesRaw.empty()) {
        seeks.pop_back();
        const int64_t fix = (int64_t)ebml::SeekHead(seeks).size() - (int64_t)seekHeadSize;
        for (auto& s : seeks) s.second = (uint64_t)((int64_t)s.second + fix);
        pos = (uint64_t)((int64_t)pos + fix);
    }

    const std::string seekHeadRaw = ebml::SeekHead(seeks);
    std::string segHeader;
    ebml::PutId(segHeader, 0x18538067);
    ebml::PutSize(segHeader, pos, 8);

    FileRewrite out(path, src, error);
    bool ok = out.Write(ebmlHeader) && out.Write(segHeader) && out.Write(seekHeadRaw) && out.Write(infoRaw) &&
              out.Write(tracksRaw) && out.Write(tagsRaw) && out.Write(attachmentsRaw) && out.Write(chaptersRaw);
    for (const auto& r : clusterRanges) ok = ok && out.Copy(r.at, r.size);
    ok = ok && out.Write(cuesRaw);
    return ok && out.Commit();
}
