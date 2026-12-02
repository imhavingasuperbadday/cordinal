// The tag reader's MP4 and ASF (tags_read.h): the atoms of MP4, M4A and QuickTime files (ilst items, mdta
// keys, each track's codec and length, and chapters) and the header objects of WMA and WMV.
#include "tags_read.h"

#include <vector>

namespace tagread {

// --- MP4 / M4A / MOV -------------------------------------------------------------------------------

namespace {

struct Mp4Reader {
    TagData& t;
    ArtSink& art;
    const File& file;
    uint32_t movieScale = 0;
    uint64_t movieDuration = 0;
    bool sawAudio = false;
    Codec audioCodec = Codec::Unknown;
    Codec videoCodec = Codec::Unknown;
    std::vector<std::string> keys;  // mdta key names, indexed by an ilst item's numeric type
    // Chapters come two ways: a Nero 'chpl' box in udta (FFmpeg and yt-dlp write it), and a QuickTime
    // text track that another track's tref/chap names (Apple's audiobooks; FFmpeg writes both). The
    // text track's titles live in mdat, so it is read after the walk, when its tables are known.
    struct TextTrack {
        uint32_t id = 0, scale = 0;
        sv stts, stsc, stsz, stco;
        bool co64 = false;
    };
    std::vector<TextTrack> textTracks;
    std::vector<uint32_t> chapterTrackIds;
    std::vector<Chapter> neroChapters;
    static constexpr uint32_t kMaxChapters = 4096;

    // ISO mdta metadata names its fields in a 'keys' box and refers to them by index, as iPhone
    // and some QuickTime/ffmpeg files do instead of the ©nam/©ART atoms.
    void Keys(sv c) {
        if (c.size() < 8) return;
        uint32_t count = BE32(c, 4);
        size_t p = 8;
        for (uint32_t i = 0; i < count && p + 8 <= c.size(); ++i) {
            uint32_t len = BE32(c, p);
            if (len < 8 || p + len > c.size()) break;
            keys.emplace_back(Trim(std::string(c.substr(p + 8, len - 8))));
            p += len;
        }
    }

    void Walk(sv b, int depth) {
        if (depth > 64) return;
        size_t p = 0;
        while (p + 8 <= b.size()) {
            uint64_t size = BE32(b, p);
            size_t hl = 8;
            if (size == 1) { size = BE64(b, p + 8); hl = 16; }
            else if (size == 0) size = b.size() - p;
            if (size < hl || size > b.size() - p) break;
            sv type = b.substr(p + 4, 4);
            sv c = b.substr(p + hl, (size_t)size - hl);
            p += (size_t)size;
            if (type == "mvhd") {
                bool v1 = U8(c, 0) == 1;
                movieScale = BE32(c, v1 ? 20 : 12);
                movieDuration = v1 ? BE64(c, 24) : BE32(c, 16);
            } else if (type == "trak") {
                Track(c);
            } else if (type == "keys") {
                Keys(c);
            } else if (type == "chpl") {
                if (art.chapters) Nero(c);
            } else if (type == "udta" || type == "ilst") {
                Walk(c, depth + 1);
            } else if (type == "meta") {
                // ISO meta is a full box (4 bytes of version/flags); QuickTime's is not.
                Walk(BE32(c, 0) == 0 ? Sub(c, 4) : c, depth + 1);
            } else if (depth > 0 && b.size() >= 8) {
                Item(type, c);
            }
        }
    }

    void Track(sv trak) {
        sv hdlr, stsd;
        uint32_t scale = 0;
        uint64_t duration = 0;
        TextTrack text;
        Find(trak, [&](sv type, sv c) {
            if (type == "hdlr") hdlr = c;
            else if (type == "stsd") stsd = c;
            else if (type == "mdhd") {
                bool v1 = U8(c, 0) == 1;
                scale = BE32(c, v1 ? 20 : 12);
                duration = v1 ? BE64(c, 24) : BE32(c, 16);
            } else if (!art.chapters) {
                return;
            } else if (type == "tkhd") {
                text.id = BE32(c, U8(c, 0) == 1 ? 20 : 12);
            } else if (type == "tref") {
                Find(c, [&](sv refType, sv ids) {
                    if (refType != "chap") return;
                    for (size_t i = 0; i + 4 <= ids.size(); i += 4) chapterTrackIds.push_back(BE32(ids, i));
                });
            } else if (type == "stts") text.stts = c;
            else if (type == "stsc") text.stsc = c;
            else if (type == "stsz") text.stsz = c;
            else if (type == "stco" || type == "co64") {
                text.stco = c;
                text.co64 = type == "co64";
            }
        });
        sv handler = Sub(hdlr, 8, 4);
        if (art.chapters && (handler == "text" || handler == "sbtl") && text.id) {
            text.scale = scale;
            textTracks.push_back(text);
        }
        sv entry = Sub(stsd, 8);
        sv format = Sub(entry, 4, 4);
        if (handler == "soun" && !sawAudio) {
            sawAudio = true;
            t.channels = BE16(entry, 24);
            t.sampleRate = BE32(entry, 32) >> 16;
            if (format == "mp4a") audioCodec = Codec::AAC;
            else if (format == "alac") audioCodec = Codec::ALAC;
            else if (format == "ac-3" || format == "ec-3") audioCodec = Codec::AC3;
            else if (format == "Opus") audioCodec = Codec::Opus;
            else if (format == "fLaC") audioCodec = Codec::FLAC;
            else if (format == ".mp3" || format == "mp3 ") audioCodec = Codec::MP3;
            else if (format == "lpcm" || format == "sowt" || format == "twos" || format == "raw ") audioCodec = Codec::PCM;
            if (scale && duration && t.duration <= 0) t.duration = (double)duration / scale;
        } else if (handler == "vide") {
            t.video = true;
            if (videoCodec == Codec::Unknown) {
                if (format == "avc1" || format == "avc3") videoCodec = Codec::H264;
                else if (format == "hvc1" || format == "hev1") videoCodec = Codec::HEVC;
                else if (format == "av01") videoCodec = Codec::AV1;
                else if (format == "vp09") videoCodec = Codec::VP9;
                else if (format == "mp4v") videoCodec = Codec::MPEG4;
                else videoCodec = Codec::Video;
            }
        }
    }

    // Nero chapters: version and flags, 4 more bytes from version 1, a one-byte count, then each
    // chapter's start in 100 ns units and a length-prefixed UTF-8 title.
    void Nero(sv c) {
        size_t p = U8(c, 0) ? 8 : 4;
        uint32_t count = U8(c, p++);
        for (uint32_t i = 0; i < count && p + 9 <= c.size(); ++i) {
            const uint32_t len = U8(c, p + 8);
            neroChapters.push_back({(double)BE64(c, p) / 1e7, Trim(std::string(Sub(c, p + 9, len)))});
            p += 9 + len;
        }
    }

    // The titles of a QuickTime chapter track: each sample is a 16-bit length and the text (UTF-8,
    // or UTF-16 after a byte order mark), timed by stts and found through stsc, stsz and stco.
    std::vector<Chapter> TextTrackChapters(const TextTrack& tt) const {
        std::vector<Chapter> out;
        if (!tt.scale) return out;
        // Each table's count is held to the entries its box has room for: past the end every read is 0, so a
        // corrupt count of four billion would otherwise spin through empty entries for minutes.
        auto room = [](sv table, size_t header, size_t entry) {
            return [=](uint32_t count) {
                return (uint32_t)std::min<size_t>(count, table.size() > header ? (table.size() - header) / entry : 0);
            };
        };
        std::vector<uint64_t> times;
        uint64_t at = 0;
        for (uint32_t e = 0, n = room(tt.stts, 8, 8)(BE32(tt.stts, 4)); e < n && times.size() < kMaxChapters; ++e) {
            const uint32_t count = BE32(tt.stts, 8 + (size_t)e * 8), delta = BE32(tt.stts, 12 + (size_t)e * 8);
            for (uint32_t s = 0; s < count && times.size() < kMaxChapters; ++s, at += delta) times.push_back(at);
        }
        const uint32_t uniform = BE32(tt.stsz, 4), samples = std::min<uint32_t>(BE32(tt.stsz, 8), (uint32_t)times.size());
        const uint32_t chunks = room(tt.stco, 8, tt.co64 ? 8 : 4)(BE32(tt.stco, 4)), entries = room(tt.stsc, 8, 12)(BE32(tt.stsc, 4));
        uint32_t sample = 0;
        for (uint32_t e = 0; e < entries && sample < samples; ++e) {
            const uint32_t first = BE32(tt.stsc, 8 + (size_t)e * 12), perChunk = BE32(tt.stsc, 12 + (size_t)e * 12);
            const uint32_t next = e + 1 < entries ? BE32(tt.stsc, 8 + (size_t)(e + 1) * 12) : chunks + 1;
            if (first == 0 || next <= first) break;
            if (perChunk == 0) continue;  // chunks with no samples hold no titles
            for (uint32_t chunk = first; chunk < next && chunk <= chunks && sample < samples; ++chunk) {
                uint64_t offset = tt.co64 ? BE64(tt.stco, 8 + (size_t)(chunk - 1) * 8) : BE32(tt.stco, 8 + (size_t)(chunk - 1) * 4);
                for (uint32_t s = 0; s < perChunk && sample < samples; ++s, ++sample) {
                    const uint32_t size = uniform ? uniform : BE32(tt.stsz, 12 + (size_t)sample * 4);
                    std::string b = file.Read(offset, std::min<uint32_t>(size, 1024));
                    offset += size;
                    sv text = Sub(b, 2, BE16(b, 0));
                    std::string title = text.starts_with("\xFE\xFF") ? Utf16ToUtf8(text.substr(2), true) : std::string(text);
                    out.push_back({(double)times[sample] / tt.scale, Trim(title)});
                }
            }
        }
        return out;
    }

    // The chapter track wins over Nero chapters: it has no 255-chapter limit and is what Apple reads.
    void FinishChapters() {
        if (!art.chapters) return;
        std::vector<Chapter> chosen;
        for (const TextTrack& tt : textTracks)
            if (std::find(chapterTrackIds.begin(), chapterTrackIds.end(), tt.id) != chapterTrackIds.end()) {
                chosen = TextTrackChapters(tt);
                if (!chosen.empty()) break;
            }
        if (chosen.empty()) chosen = std::move(neroChapters);
        for (Chapter& c : chosen) (*art.chapters)[(int)art.chapters->size()] = std::move(c);
    }

    template <class F>
    static void Find(sv b, F&& f, int depth = 0) {
        if (depth > 64) return;
        size_t p = 0;
        while (p + 8 <= b.size()) {
            uint64_t size = BE32(b, p);
            size_t hl = 8;
            if (size == 1) { size = BE64(b, p + 8); hl = 16; }
            if (size < hl || size > b.size() - p) break;
            sv type = b.substr(p + 4, 4);
            sv c = b.substr(p + hl, (size_t)size - hl);
            f(type, c);
            if (type == "mdia" || type == "minf" || type == "stbl") Find(c, f, depth + 1);
            p += (size_t)size;
        }
    }

    void Item(sv type, sv c) {
        // An ilst item holds one or more "data" atoms (and "mean"/"name" for freeform).
        std::string name;
        struct DataAtom { uint32_t dataType = 0; sv data; };
        std::vector<DataAtom> atoms;
        size_t p = 0;
        while (p + 8 <= c.size()) {
            uint32_t len = BE32(c, p);
            if (len < 8 || p + len > c.size()) break;
            sv atom = c.substr(p + 4, 4);
            if (atom == "name" && len > 12) name.assign(c.substr(p + 12, len - 12));
            else if (atom == "data" && len >= 16) {
                atoms.push_back({BE32(c, p + 8) & 0xFFFFFF, c.substr(p + 16, len - 16)});
            }
            p += len;
        }
        if (atoms.empty()) return;
        std::string field(type);
        if (type.size() == 4 && type[0] == 0 && type[1] == 0 && type[2] == 0) {
            uint32_t index = ((uint32_t)U8(type, 0) << 24) | ((uint32_t)U8(type, 1) << 16) |
                             ((uint32_t)U8(type, 2) << 8) | U8(type, 3);
            if (index >= 1 && index <= keys.size()) field = keys[index - 1];
        }
        for (const auto& da : atoms) {
            uint32_t dataType = da.dataType;
            sv data = da.data;
            if (data.empty() && type != "----") continue;
            // A data atom declares its text encoding: 2 is UTF-16BE (common in iPhone/QuickTime
            // files), 1 is UTF-8, and 0 leaves it to the atom. Reading UTF-16 as raw bytes made every
            // letter a separate NUL-separated byte, which the library showed as a spaced-out name.
            std::string text = dataType == 2 ? Utf16ToUtf8(data, true) : std::string(data);
            if (text.starts_with("\xEF\xBB\xBF")) text.erase(0, 3);
            text = Trim(text);
            if (field == "\xA9nam" || field == "com.apple.quicktime.title") t.title = text;
            else if (field == "\xA9" "ART" || field == "com.apple.quicktime.artist") AppendValue(t.artist, text);
            else if (field == "\xA9" "alb" || field == "com.apple.quicktime.album") t.album = text;
            else if (field == "aART" || field == "com.apple.quicktime.albumartist") AppendValue(t.albumArtist, text);
            else if (field == "\xA9" "day" || field == "com.apple.quicktime.creationdate") t.date = text.substr(0, 10);
            else if (field == "\xA9gen" || field == "com.apple.quicktime.genre") AppendValue(t.genre, text);
            else if (field == "\xA9" "wrt" || field == "com.apple.quicktime.composer") AppendValue(t.composer, text);
            else if (field == "\xA9" "cmt" || field == "com.apple.quicktime.comment" ||
                     field == "com.apple.quicktime.description") t.comment = text;
            else if (field == "\xA9" "grp") t.grouping = text;
            else if (field == "\xA9" "wrk") t.work = text;
            else if (field == "\xA9" "mvn") t.movement = text;
            else if (field == "\xA9" "mvi") {
                t.movementNo = (dataType == 21 || dataType == 0) && data.size() >= 2 ? BE16(data, 0) : (uint32_t)atoi(text.c_str());
            }
            else if (field == "\xA9" "mvc") {
                t.movementTotal = (dataType == 21 || dataType == 0) && data.size() >= 2 ? BE16(data, 0) : (uint32_t)atoi(text.c_str());
            }
            else if (field == "\xA9" "lyr") { if (art.lyrics) *art.lyrics = text; }
            else if (field == "gnre" && data.size() >= 2) AppendValue(t.genre, GenreFromId((int)BE16(data, 0) - 1));
            else if (field == "trkn" && data.size() >= 4) {
                t.track = BE16(data, 2);
                if (data.size() >= 6) t.trackTotal = BE16(data, 4);
            }
            else if (field == "disk" && data.size() >= 6) {
                t.disc = BE16(data, 2);
                t.discTotal = BE16(data, 4);
            }
            else if (field == "tmpo" && data.size() >= 2) t.bpm = BE16(data, 0);
            else if (field == "cpil" && data.size() >= 1) t.compilation = (U8(data, 0) != 0);
            else if (field == "covr") art.Offer(3, data);
            else if (field == "----" && !name.empty()) ApplyField(t, name, text, true, art.lyrics);
        }
    }
};

}  // namespace

bool ReadMp4(const File& f, TagData& t, ArtSink& art) {
    uint64_t pos = 0, size = f.Size();
    bool sawMoov = false;
    while (pos + 8 <= size) {
        std::string h = f.Read(pos, 16);
        uint64_t box = BE32(h, 0);
        size_t hl = 8;
        if (box == 1) { box = BE64(h, 8); hl = 16; }
        else if (box == 0) box = size - pos;
        if (box < hl || box > size - pos) break;
        if (Sub(h, 4, 4) == "moov" && box < (128u << 20)) {  // h is short if the read failed
            std::string moov = f.Read(pos + hl, (size_t)(box - hl));
            Mp4Reader r{t, art, f};
            r.Walk(moov, 0);
            r.FinishChapters();
            if (r.audioCodec != Codec::Unknown) t.codec = r.audioCodec;
            else if (t.codec == Codec::Unknown && r.videoCodec != Codec::Unknown) t.codec = r.videoCodec;
            if (r.movieScale && r.movieDuration) t.duration = (double)r.movieDuration / r.movieScale;
            sawMoov = true;
        }
        pos += box;
    }
    // A file cut off after its ftyp box used to count as a successful read with no tags, which
    // then replaced good tags and was never retried. Only a moov (where the metadata lives)
    // proves the file could be read.
    if (!sawMoov) return false;
    if (t.duration > 0) t.bitrate = Kbps(size, t.duration);
    if (t.codec == Codec::Unknown && t.video) t.codec = Codec::Video;
    return true;
}

// --- ASF (WMA/WMV) ---------------------------------------------------------------------------------

static bool GuidIs(sv b, size_t at, const char* g) { return Sub(b, at, 16) == sv(g, 16); }
const char kAsfHeader[] = "\x30\x26\xB2\x75\x8E\x66\xCF\x11\xA6\xD9\x00\xAA\x00\x62\xCE\x6C";
const char kAsfFileProps[] = "\xA1\xDC\xAB\x8C\x47\xA9\xCF\x11\x8E\xE4\x00\xC0\x0C\x20\x53\x65";
const char kAsfStreamProps[] = "\x91\x07\xDC\xB7\xB7\xA9\xCF\x11\x8E\xE6\x00\xC0\x0C\x20\x53\x65";
const char kAsfContent[] = "\x33\x26\xB2\x75\x8E\x66\xCF\x11\xA6\xD9\x00\xAA\x00\x62\xCE\x6C";
const char kAsfExtContent[] = "\x40\xA4\xD0\xD2\x07\xE3\xD2\x11\x97\xF0\x00\xA0\xC9\x5E\xA8\x50";
const char kAsfAudio[] = "\x40\x9E\x69\xF8\x4D\x5B\xCF\x11\xA8\xFD\x00\x80\x5F\x5C\x44\x2B";
const char kAsfVideo[] = "\xC0\xEF\x19\xBC\x4D\x5B\xCF\x11\xA8\xFD\x00\x80\x5F\x5C\x44\x2B";

bool IsAsf(sv head) { return GuidIs(head, 0, kAsfHeader); }

bool ReadAsf(const File& f, TagData& t, ArtSink& art) {
    std::string head = f.Read(0, 30);
    if (!GuidIs(head, 0, kAsfHeader)) return false;
    uint64_t hsize = LE64(head, 16);
    std::string hdr = f.Read(0, (size_t)std::min<uint64_t>(hsize, 64u << 20));
    sv b = hdr;
    t.codec = Codec::WMA;
    bool sawAudio = false;
    size_t p = 30;
    while (p + 24 <= b.size()) {
        uint64_t size = LE64(b, p + 16);
        if (size < 24 || size > b.size() - p) break;
        sv o = b.substr(p + 24, (size_t)size - 24);
        if (GuidIs(b, p, kAsfFileProps)) {
            double dur = LE64(o, 40) / 1e7 - LE64(o, 56) / 1000.0;
            if (dur > 0) t.duration = dur;
        } else if (GuidIs(b, p, kAsfStreamProps)) {
            if (GuidIs(o, 0, kAsfAudio) && !t.sampleRate) {
                sawAudio = true;
                t.codec = Codec::WMA;
                t.channels = LE16(o, 54 + 2);
                t.sampleRate = LE32(o, 54 + 4);
                t.bitrate = LE32(o, 54 + 8) * 8 / 1000;
            } else if (GuidIs(o, 0, kAsfVideo)) {
                t.video = true;
                if (!sawAudio) t.codec = Codec::WMV;
            }
        } else if (GuidIs(b, p, kAsfContent)) {
            uint32_t lens[5];
            for (int i = 0; i < 5; ++i) lens[i] = LE16(o, (size_t)i * 2);
            size_t q = 10;
            std::string title = Utf16ToUtf8(Sub(o, q, lens[0]), false);
            q += lens[0];
            std::string author = Utf16ToUtf8(Sub(o, q, lens[1]), false);
            t.title = Trim(title.substr(0, title.find('\0')));
            t.artist = Trim(author.substr(0, author.find('\0')));
        } else if (GuidIs(b, p, kAsfExtContent)) {
            uint32_t count = LE16(o, 0);
            size_t q = 2;
            for (uint32_t i = 0; i < count && q + 6 <= o.size(); ++i) {
                uint32_t nameLen = LE16(o, q);
                std::string name = Utf16ToUtf8(Sub(o, q + 2, nameLen), false);
                name = name.substr(0, name.find('\0'));
                q += 2 + nameLen;
                uint32_t type = LE16(o, q), len = LE16(o, q + 2);
                sv value = Sub(o, q + 4, len);
                q += 4 + len;
                std::string text;
                if (type == 0) text = Utf16ToUtf8(value, false), text = Trim(text.substr(0, text.find('\0')));
                else if (type == 3 || type == 2) text = std::to_string(LE32(value, 0));
                else if (type == 5) text = std::to_string(LE16(value, 0));
                else if (type == 4) text = std::to_string(LE64(value, 0));
                if (type == 1 && art.WantsImage() && Upper(name) == "WM/PICTURE") {
                    int ptype = U8(value, 0);
                    uint32_t dlen = LE32(value, 1);
                    size_t r = 5;
                    for (int s = 0; s < 2; ++s) {  // mime, description (UTF-16, NUL terminated)
                        while (r + 1 < value.size() && (value[r] || value[r + 1])) r += 2;
                        r += 2;
                    }
                    art.Offer(ptype, Sub(value, r, dlen));
                } else if (!text.empty()) {
                    ApplyField(t, name, text, false, art.lyrics);
                }
            }
        }
        p += (size_t)size;
    }
    if (t.duration > 0 && !t.bitrate) t.bitrate = Kbps(f.Size(), t.duration);
    return true;
}

}  // namespace tagread
