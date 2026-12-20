// The tag reader's chunked formats (tags_read.h): RIFF WAV, RF64 and AVI, AIFF and AIFF-C, Sun AU, Apple CAF,
// DSD's DSF and DSDIFF, and Matroska/WebM's EBML header elements.
#include "tags_read.h"

#include <cmath>
#include <cstring>

namespace tagread {

// --- RIFF WAV / AVI, AIFF, AU, CAF -----------------------------------------------------------------

static double Extended80(sv b, size_t i) {
    int exp = (int)(BE16(b, i) & 0x7FFF) - 16383 - 63;
    uint64_t mant = BE64(b, i + 2);
    return std::ldexp((double)mant, exp);
}

// A sample rate stored as a float (AIFF's 80-bit one, Matroska's): converting one outside uint32_t's
// range, NaN or infinite as a damaged file's may be, is undefined, so those read as unknown (0).
static uint32_t RateFrom(double rate) {
    return rate >= 1 && rate < 4294967296.0 ? (uint32_t)rate : 0;
}

bool ReadRiff(const File& f, TagData& t, ArtSink& art) {
    std::string h = f.Read(0, 12);
    bool avi = Sub(h, 8, 4) == "AVI ";  // a file of 4 to 7 bytes has no form type
    uint64_t pos = 12, size = f.Size();
    uint32_t byteRate = 0, factFrames = 0;
    uint64_t dataBytes = 0, rf64Data = 0;
    while (pos + 8 <= size) {
        std::string ch = f.Read(pos, 12);
        if (ch.size() < 8) break;
        uint64_t len = LE32(ch, 4);
        sv id = sv(ch).substr(0, 4);
        if (id == "ds64" && len >= 28) {
            rf64Data = LE64(f.Read(pos + 8, 28), 8);
        } else if (id == "fmt ") {
            std::string fmt = f.Read(pos + 8, 40);
            uint32_t tag = LE16(fmt, 0);
            t.channels = LE16(fmt, 2);
            t.sampleRate = LE32(fmt, 4);
            byteRate = LE32(fmt, 8);
            if (tag == 0xFFFE) tag = Sub(fmt, 24, 4) == sv("\x3a\xc1\xfa\x38", 4) ? 0x10001 : LE16(fmt, 24);  // DFPWM's GUID
            t.codec = tag == 0x55 ? Codec::MP3 : tag == 0x31 ? Codec::GSM : tag == 0x45 ? Codec::G726 : tag == 0x028F ? Codec::G722
                    : tag == 0x10001 ? Codec::DFPWM : Codec::PCM;
        } else if (id == "fact" && len >= 4) {
            factFrames = LE32(f.Read(pos + 8, 4), 0);
        } else if (id == "data") {
            if (len == UINT32_MAX && rf64Data) len = rf64Data;
            dataBytes = len;
        } else if (id == "smpl" && art.loops && len >= 36) {
            // 36-byte header (the loop count is at 28), then 24 bytes per loop: its end is inclusive.
            std::string s = f.Read(pos + 8, 60);
            if (LE32(s, 28) > 0 && s.size() >= 60) {
                art.loops->wav = true;
                art.loops->wavStart = LE32(s, 44);
                art.loops->wavEnd = (int64_t)LE32(s, 48) + 1;
            }
        } else if (id == "LIST" && len < (16u << 20)) {
            std::string list = f.Read(pos + 8, (size_t)len);
            sv l = list;
            if (l.substr(0, 4) == "INFO") {
                for (size_t q = 4; q + 8 <= l.size();) {
                    sv key = l.substr(q, 4);
                    // In 64 bits: 8 + n + 1 in 32 wrapped to 0 for a size near 4 GiB, and the loop never
                    // moved on (found by fuzz-tags). An entry running past the list ends it.
                    const uint64_t n = LE32(l, q + 4);
                    if (n > l.size() - q - 8) break;
                    std::string v = Trim(std::string(Sub(l, q + 8, (size_t)n)).c_str());
                    if (key == "INAM") t.title = v;
                    else if (key == "IART") t.artist = v;
                    else if (key == "IPRD") t.album = v;
                    else if (key == "ICRD") t.date = v.substr(0, 10);
                    else if (key == "IGNR") t.genre = v;
                    else if (key == "ITRK" || key == "IPRT") t.track = (uint32_t)atoi(v.c_str());
                    q += 8 + n + (n & 1);
                }
            } else if (l.substr(0, 4) == "hdrl" && avi) {
                size_t a = list.find("avih");
                if (a != std::string::npos) {
                    uint32_t usPerFrame = LE32(l, a + 8), frames = LE32(l, a + 8 + 16);
                    t.duration = (double)frames * usPerFrame / 1e6;
                }
                t.video = true;
                t.codec = Codec::Video;
            }
        } else if ((id == "id3 " || id == "ID3 ") && len < (64u << 20)) {
            ParseId3v2(f.Read(pos + 8, (size_t)len), t, art);
        }
        if (len > size - pos - 8) break;
        pos += 8 + len + (len & 1);
    }
    if (!avi && byteRate) {
        t.duration = (double)dataBytes / byteRate;
        t.bitrate = byteRate * 8 / 1000;
    }
    // A coded stream's fact chunk counts its samples, where a byte rate may be only nominal (DFPWM's).
    if (!avi && factFrames && t.sampleRate && t.codec != Codec::PCM && t.codec != Codec::MP3) {
        t.duration = (double)factFrames / t.sampleRate;
        t.bitrate = Kbps(dataBytes, t.duration);
    }
    return avi || t.sampleRate != 0;
}

bool ReadAiff(const File& f, TagData& t, ArtSink& art) {
    uint64_t pos = 12, size = f.Size();
    t.codec = Codec::PCM;
    while (pos + 8 <= size) {
        std::string ch = f.Read(pos, 8);
        if (ch.size() < 8) break;
        uint64_t len = BE32(ch, 4);
        sv id = sv(ch).substr(0, 4);
        if (id == "COMM") {
            std::string c = f.Read(pos + 8, 22);
            t.channels = BE16(c, 0);
            uint64_t frames = BE32(c, 2), bits = BE16(c, 6);
            // AIFF-C counts IMA4 in packets of 64 frames, 34 bytes a channel.
            if (len >= 22 && f.Read(8, 4) == "AIFC" && Sub(c, 18, 4) == "ima4") { frames *= 64; bits = 34 * 8 / 64; }
            t.sampleRate = RateFrom(Extended80(c, 8));
            if (t.sampleRate) t.duration = (double)frames / t.sampleRate;
            t.bitrate = (uint32_t)((uint64_t)t.sampleRate * t.channels * bits / 1000);
        } else if ((id == "ID3 " || id == "id3 ") && len < (64u << 20)) {
            ParseId3v2(f.Read(pos + 8, (size_t)len), t, art);
        }
        if (len > size - pos - 8) break;
        pos += 8 + len + (len & 1);
    }
    return t.sampleRate != 0;
}

// Sun/NeXT AU (".snd", or "dns." little-endian): a 24-byte header, then an annotation that is
// often a short text, up to the data offset.
bool ReadAu(const File& f, TagData& t) {
    std::string h = f.Read(0, 24);
    if (h.size() < 24) return false;
    const bool be = h.substr(0, 4) == ".snd";
    auto u32 = [&](size_t i) { return be ? BE32(h, i) : LE32(h, i); };
    const uint32_t offset = u32(4), size = u32(8), encoding = u32(12);
    // Bits per sample: PCM, G.711, G.721 (23), G.722 (24, one byte for every two samples), G.723 (25, 26).
    static const uint8_t bits[] = {0, 8, 8, 16, 24, 32, 32, 64};
    const unsigned width = encoding >= 1 && encoding <= 7 ? bits[encoding] : encoding == 27 ? 8 : encoding == 23 ? 4
                         : encoding == 24 ? 4 : encoding == 25 ? 3 : encoding == 26 ? 5 : 0;
    t.codec = encoding == 24 ? Codec::G722 : encoding == 23 || encoding == 25 || encoding == 26 ? Codec::G726 : Codec::PCM;
    t.sampleRate = u32(16);
    t.channels = u32(20);
    if (!t.sampleRate || !t.channels || t.channels > 8 || !width || offset < 24 || offset > f.Size()) return false;
    if (encoding == 24 && t.sampleRate == 8000) t.sampleRate = 16000;  // G.722 headers may give the band rate
    const uint64_t bytes = size == UINT32_MAX ? f.Size() - offset : std::min<uint64_t>(size, f.Size() - offset);
    t.duration = (double)(bytes * 8 / (t.channels * width)) / t.sampleRate;
    t.bitrate = t.sampleRate * t.channels * width / 1000;
    if (offset > 24 && offset <= 4096) {
        std::string note = f.Read(24, offset - 24);
        note = note.substr(0, note.find('\0'));
        bool text = !note.empty();
        for (char c : note) text = text && ((unsigned char)c >= 32 || c == '\n' || c == '\t');
        if (text) t.comment = Trim(Latin1ToUtf8(note));
    }
    return true;
}

// Apple CAF: 'desc' for the format, 'pakt' for the exact length of a packet codec, 'data' for
// the size of a constant-size one, and 'info' for UTF-8 key/value text.
bool ReadCaf(const File& f, TagData& t) {
    uint64_t pos = 8, size = f.Size(), dataBytes = 0, packetBytes = 0, packetFrames = 0, packets = 0, valid = 0;
    int64_t trimmed = -1;
    bool desc = false;
    while (pos + 12 <= size) {
        std::string ch = f.Read(pos, 12);
        if (ch.size() < 12) break;
        uint64_t len = BE64(ch, 4);
        const sv id = sv(ch).substr(0, 4);
        if (id == "data" && len == UINT64_MAX) len = size - pos - 12;
        if (len > size - pos - 12) break;
        if (id == "desc" && len >= 32) {
            std::string d = f.Read(pos + 12, 32);
            const uint64_t bits = BE64(d, 0);
            double rate;
            memcpy(&rate, &bits, 8);
            if (!(rate >= 1 && rate <= 1048575)) return false;
            t.sampleRate = (uint32_t)(rate + 0.5);
            const sv format = Sub(d, 8, 4);
            t.codec = format == "alac" ? Codec::ALAC : format == "lpcm" || format == "ulaw" || format == "alaw" || format == "ima4" ? Codec::PCM : Codec::Unknown;
            packetBytes = BE32(d, 16);
            packetFrames = BE32(d, 20);
            t.channels = BE32(d, 24);
            desc = true;
        } else if (id == "pakt" && len >= 24) {
            std::string d = f.Read(pos + 12, 24);
            packets = BE64(d, 0);
            valid = BE64(d, 8);
            trimmed = (int64_t)BE32(d, 16) + BE32(d, 20);
        } else if (id == "data" && len >= 4) {
            dataBytes = len - 4;
        } else if (id == "info" && len >= 4 && len < (1u << 20)) {
            std::string d = f.Read(pos + 12, (size_t)len);
            size_t at = 4;
            auto next = [&] {
                const size_t end = d.find('\0', at);
                std::string s = end == std::string::npos ? std::string() : d.substr(at, end - at);
                at = end == std::string::npos ? d.size() : end + 1;
                return s;
            };
            for (uint32_t i = 0, n = BE32(d, 0); i < n && at < d.size(); ++i) {
                std::string key = next(), value = Trim(next());
                for (char& c : key) c = (char)std::tolower((unsigned char)c);
                if (key == "title") t.title = value;
                else if (key == "artist") t.artist = value;
                else if (key == "album") t.album = value;
                else if (key == "genre") t.genre = value;
                else if (key == "year" || (key == "recorded date" && t.date.empty())) t.date = value;
                else if (key == "composer") t.composer = value;
                else if (key == "comments") t.comment = value;
                else if (key == "track number") {
                    t.track = (uint32_t)std::strtoul(value.c_str(), nullptr, 10);
                    if (const size_t slash = value.find('/'); slash != std::string::npos)
                        t.trackTotal = (uint32_t)std::strtoul(value.c_str() + slash + 1, nullptr, 10);
                }
            }
        }
        pos += 12 + len;
    }
    if (!desc || !t.sampleRate || !t.channels) return false;
    uint64_t frames = 0;
    if (valid) frames = valid;
    else if (packets && packetFrames) {
        uint64_t total = packets <= UINT64_MAX / packetFrames ? packets * packetFrames : UINT64_MAX;
        frames = total - std::min<uint64_t>(total, trimmed < 0 ? 0 : (uint64_t)trimmed);
    }
    else if (packetBytes && packetFrames) frames = dataBytes / packetBytes * packetFrames;
    t.duration = (double)frames / t.sampleRate;
    if (t.duration > 0) t.bitrate = Kbps(dataBytes, t.duration);
    return true;
}

// --- DSD -------------------------------------------------------------------------------------------
// DSF (Sony) and DSDIFF (Philips). The sample rate shown is the DSD bit rate per channel.

bool ReadDsf(const File& f, TagData& t, ArtSink& art) {
    std::string h = f.Read(0, 28 + 52);
    if (h.size() < 80 || h.substr(28, 4) != "fmt ") return false;
    t.codec = Codec::DSD;
    t.channels = LE32(h, 28 + 24);
    t.sampleRate = LE32(h, 28 + 28);
    const uint64_t samples = LE64(h, 28 + 36);
    if (!t.sampleRate || !t.channels) return false;
    t.duration = (double)samples / t.sampleRate;
    t.bitrate = t.sampleRate / 1000 * t.channels;
    if (const uint64_t meta = LE64(h, 20)) ParseId3v2File(f, meta, t, art);
    return true;
}

bool ReadDff(const File& f, TagData& t, ArtSink& art) {
    t.codec = Codec::DSD;
    uint64_t pos = 16, size = f.Size(), bytes = 0;
    while (pos + 12 <= size) {
        std::string ch = f.Read(pos, 12);
        if (ch.size() < 12) break;
        const uint64_t len = BE64(ch, 4);
        sv id = sv(ch).substr(0, 4);
        if (id == "PROP") {  // the properties form: its chunks follow its "SND " type
            pos += 16;
            continue;
        }
        if (id == "FS  ") t.sampleRate = BE32(f.Read(pos + 12, 4), 0);
        else if (id == "CHNL") t.channels = BE16(f.Read(pos + 12, 2), 0);
        else if (id == "DSD ") bytes = len;
        else if ((id == "ID3 " || id == "id3 ") && len < (64u << 20)) ParseId3v2(f.Read(pos + 12, (size_t)len), t, art);
        if (len > size - pos - 12) break;
        pos += 12 + len + (len & 1);
    }
    if (!t.sampleRate || !t.channels) return false;
    t.duration = (double)bytes * 8 / t.channels / t.sampleRate;
    t.bitrate = t.sampleRate / 1000 * t.channels;
    return true;
}

// --- Matroska / WebM -------------------------------------------------------------------------------

namespace {

struct Ebml {
    sv b;
    size_t p = 0;
    static int Width(uint8_t first) {
        for (int w = 1; w <= 8; ++w)
            if (first & (0x80 >> (w - 1))) return w;
        return 0;
    }
    bool Id(uint32_t& id) {
        int w = Width(U8(b, p));
        if (!w || w > 4 || p + w > b.size()) return false;
        id = 0;
        for (int i = 0; i < w; ++i) id = id << 8 | U8(b, p + i);
        p += w;
        return true;
    }
    bool Size(uint64_t& size) {
        int w = Width(U8(b, p));
        if (!w || p + w > b.size()) return false;
        size = U8(b, p) & (0xFF >> w);
        bool unknown = size == (uint64_t)(0xFF >> w);
        for (int i = 1; i < w; ++i) {
            size = size << 8 | U8(b, p + i);
            if (U8(b, p + i) != 0xFF) unknown = false;
        }
        p += w;
        if (unknown) size = ~0ull;
        return true;
    }
    bool Next(uint32_t& id, sv& body) {
        uint64_t sz;
        if (!Id(id) || !Size(sz) || sz == ~0ull || sz > b.size() - p) return false;
        body = b.substr(p, (size_t)sz);
        p += (size_t)sz;
        return true;
    }
};

}  // namespace

static uint64_t EbmlUInt(sv v) {
    uint64_t r = 0;
    for (unsigned char c : v) r = r << 8 | c;
    return r;
}

// A damaged file's float may be NaN or infinite, which no duration or rate can be: read it as 0.
static double EbmlFloat(sv v) {
    double d = 0;
    if (v.size() == 4) {
        uint32_t u = (uint32_t)EbmlUInt(v);
        float f;
        memcpy(&f, &u, 4);
        d = f;
    } else if (v.size() == 8) {
        uint64_t u = EbmlUInt(v);
        memcpy(&d, &u, 8);
    }
    return std::isfinite(d) ? d : 0;
}

static bool IsImageMagic(sv b) {
    const size_t n = b.size();
    const char* p = b.data();
    return (n >= 8 && memcmp(p, "\x89PNG\r\n\x1A\n", 8) == 0) ||
           (n >= 3 && (uint8_t)p[0] == 0xFF && (uint8_t)p[1] == 0xD8 && (uint8_t)p[2] == 0xFF) ||
           (n >= 6 && memcmp(p, "GIF8", 4) == 0 && (p[4] == '7' || p[4] == '9') && p[5] == 'a') ||
           (n >= 12 && memcmp(p, "RIFF", 4) == 0 && memcmp(p + 8, "WEBP", 4) == 0) ||
           (n >= 2 && p[0] == 'B' && p[1] == 'M');
}

static uint64_t MatroskaTargetType(sv tagBody) {
    Ebml te{tagBody};
    uint32_t cid;
    sv cv;
    while (te.Next(cid, cv)) {
        if (cid != 0x63C0) continue;
        Ebml tgt{cv};
        uint32_t tid;
        sv tv;
        while (tgt.Next(tid, tv))
            if (tid == 0x68CA) return EbmlUInt(tv);
    }
    return 50;
}

static void ParseMatroskaSimpleTag(sv b, TagData& t, ArtSink& art, uint64_t targetType, bool hasTrackTag, int depth) {
    if (depth > 8) return;
    Ebml e{b};
    uint32_t id;
    sv v, name, val;
    while (e.Next(id, v)) {
        if (id == 0x45A3) name = v;
        else if (id == 0x4487) val = v;
        else if (id == 0x67C8) ParseMatroskaSimpleTag(v, t, art, targetType, hasTrackTag, depth + 1);
    }
    if (name.empty() || val.empty()) return;
    std::string u = Upper(name);
    const bool albumScope = targetType >= 50 && hasTrackTag;
    static constexpr struct { const char *from, *to; } kAliases[] = {
        {"ALBUM_ARTIST", "ALBUMARTIST"}, {"DATE_RELEASED", "DATE"}, {"DATE_RECORDED", "DATE"},
        {"YEAR", "DATE"}, {"CONTENT_TYPE", "GENRE"}, {"SUMMARY", "COMMENT"},
    };
    if (u == "TITLE" && albumScope) u = "ALBUM";
    else if (u == "PART_NUMBER") u = albumScope ? "DISCNUMBER" : "TRACKNUMBER";
    else if (u == "TOTAL_PARTS") u = albumScope ? "DISCTOTAL" : "TRACKTOTAL";
    else for (const auto& a : kAliases) if (u == a.from) { u = a.to; break; }
    ApplyComment(u, val, t, art);
}

static void ParseMatroskaTags(sv b, TagData& t, ArtSink& art) {
    bool hasTrackTag = false;
    {
        Ebml scan{b};
        uint32_t id;
        sv v;
        while (scan.Next(id, v))
            if (id == 0x7373 && MatroskaTargetType(v) == 30) { hasTrackTag = true; break; }
    }
    Ebml e{b};
    uint32_t id;
    sv v;
    while (e.Next(id, v)) {
        if (id != 0x7373) continue;
        const uint64_t targetType = MatroskaTargetType(v);
        Ebml te{v};
        uint32_t cid;
        sv cv;
        while (te.Next(cid, cv))
            if (cid == 0x67C8) ParseMatroskaSimpleTag(cv, t, art, targetType, hasTrackTag, 0);
    }
}

static void ParseMatroskaAttachments(sv b, ArtSink& art) {
    if (!art.WantsImage()) return;
    Ebml e{b};
    uint32_t id;
    sv v;
    while (e.Next(id, v) && art.WantsImage()) {
        if (id != 0x61A7) continue;
        sv name, mime, data, cv;
        Ebml fe{v};
        uint32_t cid;
        while (fe.Next(cid, cv)) {
            if (cid == 0x466E) name = cv;
            else if (cid == 0x4660) mime = cv;
            else if (cid == 0x465C) data = cv;
        }
        if (data.empty()) continue;
        if (Upper(mime).rfind("IMAGE/", 0) != 0 && !IsImageMagic(data)) continue;
        const std::string uname = Upper(name);
        art.Offer((uname.find("COVER") != std::string::npos || uname.find("FRONT") != std::string::npos) ? 3 : 0, data);
    }
}

static void ParseMatroskaChapters(sv b, ArtSink& art, int depth = 0) {
    if (!art.chapters || depth > 32) return;
    Ebml e{b};
    uint32_t id;
    sv v;
    while (e.Next(id, v)) {
        if (id == 0x45B9) {
            ParseMatroskaChapters(v, art, depth + 1);
        } else if (id == 0xB6) {
            double start = -1.0;
            sv title, cv, dv;
            Ebml ae{v};
            uint32_t cid, did;
            while (ae.Next(cid, cv)) {
                if (cid == 0x91) start = (double)EbmlUInt(cv) / 1e9;
                else if (cid == 0x80) {
                    Ebml de{cv};
                    while (de.Next(did, dv)) if (did == 0x85 && title.empty()) title = dv;
                }
            }
            if (start >= 0.0) (*art.chapters)[(int)art.chapters->size()] = {start, std::string(title)};
        }
    }
}

struct MkvMeta {
    uint64_t scale = 1000000;
    double duration = 0;
    std::string segTitle;
    bool gotInfo = false, gotTracks = false, gotTags = false, gotAttachments = false, gotChapters = false;
    std::vector<std::pair<uint32_t, uint64_t>> seeks;
};

static void ParseMatroskaInfo(sv b, MkvMeta& m) {
    m.gotInfo = true;
    Ebml e{b};
    while (e.p < b.size()) {
        uint32_t id;
        uint64_t size;
        if (!e.Id(id) || !e.Size(size)) break;
        size_t len = (size_t)std::min<uint64_t>(size, b.size() - e.p);
        sv v = b.substr(e.p, len);
        if (id == 0x2AD7B1) m.scale = EbmlUInt(v);
        else if (id == 0x4489) m.duration = EbmlFloat(v);
        else if (id == 0x7BA9 && m.segTitle.empty()) m.segTitle.assign(v);
        if (size == ~0ull) break;
        e.p += len;
    }
}

static void ParseMatroskaTracks(sv b, TagData& t, MkvMeta& m) {
    m.gotTracks = true;
    Ebml e{b};
    uint32_t id;
    sv v;
    Codec audioCodec = Codec::Unknown, videoCodec = Codec::Unknown;
    while (e.Next(id, v)) {
        if (id != 0xAE) continue;
        int trackType = 0;
        sv codecId, cv;
        uint32_t rate = 0, outRate = 0, ch = 0, cid = 0;
        Ebml te{v};
        while (te.Next(cid, cv)) {
            if (cid == 0x83) trackType = (int)EbmlUInt(cv);
            else if (cid == 0x86) codecId = cv;
            else if (cid == 0xE1) {
                Ebml ae{cv};
                uint32_t aid;
                sv av;
                while (ae.Next(aid, av)) {
                    if (aid == 0xB5) rate = RateFrom(EbmlFloat(av));
                    else if (aid == 0x78B5) outRate = RateFrom(EbmlFloat(av));
                    else if (aid == 0x9F) ch = (uint32_t)EbmlUInt(av);
                }
            }
        }
        static const struct { const char* id; Codec c; bool prefix; } kCodecs[] = {
            {"V_MPEG4/ISO/AVC", Codec::H264, false}, {"V_MPEGH/ISO/HEVC", Codec::HEVC, false},
            {"V_VP9", Codec::VP9, false}, {"V_VP8", Codec::VP8, false}, {"V_AV1", Codec::AV1, false},
            {"A_OPUS", Codec::Opus, false}, {"A_VORBIS", Codec::Vorbis, false}, {"A_FLAC", Codec::FLAC, false},
            {"A_ALAC", Codec::ALAC, false}, {"A_AAC", Codec::AAC, true}, {"A_AC3", Codec::AC3, true},
            {"A_MPEG/L3", Codec::MP3, false}, {"A_MPEG/L2", Codec::MP2, false}, {"A_PCM/", Codec::PCM, true},
            {"A_MS/ACM", Codec::WMA, false},
        };
        auto matchCodec = [&](sv idStr) {
            for (const auto& k : kCodecs)
                if (k.prefix ? idStr.starts_with(k.id) : idStr == k.id) return k.c;
            return Codec::Unknown;
        };
        if (trackType == 1 || codecId.starts_with("V_")) {
            t.video = true;
            const Codec vc = matchCodec(codecId);
            if (videoCodec == Codec::Unknown) videoCodec = vc != Codec::Unknown ? vc : Codec::Video;
        } else if (trackType == 2 || codecId.starts_with("A_")) {
            if (!t.sampleRate) t.sampleRate = outRate ? outRate : rate;
            if (!t.channels) t.channels = ch;
            if (audioCodec == Codec::Unknown) {
                audioCodec = matchCodec(codecId);
                if (audioCodec == Codec::Opus && !t.sampleRate) t.sampleRate = 48000;
            }
        }
    }
    if (audioCodec != Codec::Unknown) t.codec = audioCodec;
    else if (t.codec == Codec::Unknown && videoCodec != Codec::Unknown) t.codec = videoCodec;
}

static void ParseMatroskaSeekHead(sv b, MkvMeta& m) {
    Ebml e{b};
    uint32_t id;
    sv v;
    while (e.Next(id, v) && m.seeks.size() < 64) {
        if (id != 0x4DBB) continue;
        uint32_t seekId = 0, cid = 0;
        uint64_t seekPos = ~0ull;
        Ebml se{v};
        sv cv;
        while (se.Next(cid, cv)) {
            if (cid == 0x53AB && cv.size() <= 4) seekId = (uint32_t)EbmlUInt(cv);
            else if (cid == 0x53AC && cv.size() <= 8) seekPos = EbmlUInt(cv);
        }
        if (seekId && seekPos != ~0ull) m.seeks.emplace_back(seekId, seekPos);
    }
}

bool ReadMatroska(const File& f, TagData& t, ArtSink& art) {
    std::string head = f.Read(0, 1 << 20);
    Ebml e{head};
    uint32_t id;
    uint64_t size;
    if (!e.Id(id) || id != 0x1A45DFA3 || !e.Size(size) ||
        size > head.size() || e.p > head.size() - (size_t)size) return false;
    e.p += (size_t)size;
    // Locate Segment (0x18538067).
    uint64_t segFirst = 0, segEnd = f.Size();
    while (e.p < head.size()) {
        if (!e.Id(id) || !e.Size(size)) return false;
        if (id == 0x18538067) {
            segFirst = e.p;
            if (size != ~0ull && size <= f.Size() - segFirst) segEnd = segFirst + size;
            break;
        }
        if (size == ~0ull || size > head.size() - e.p) return false;
        e.p += (size_t)size;
    }
    if (!segFirst) return false;

    MkvMeta m;
    auto dispatch = [&](uint32_t cid, sv body) {
        if (cid == 0x114D9B74) ParseMatroskaSeekHead(body, m);
        else if (cid == 0x1549A966 && !m.gotInfo) ParseMatroskaInfo(body, m);
        else if (cid == 0x1654AE6B && !m.gotTracks) ParseMatroskaTracks(body, t, m);
        else if (cid == 0x1254C367 && !m.gotTags) { m.gotTags = true; ParseMatroskaTags(body, t, art); }
        else if (cid == 0x1941A469 && !m.gotAttachments) { m.gotAttachments = true; ParseMatroskaAttachments(body, art); }
        else if (cid == 0x1043A770 && !m.gotChapters) { m.gotChapters = true; ParseMatroskaChapters(body, art); }
    };

    // Walk top-level Segment elements inside the buffered head until Cluster (or an element
    // whose body extends past the 1 MiB head, e.g. large Attachments, which SeekHead or direct
    // read handles below).
    while (e.p < head.size()) {
        const size_t elemStart = e.p;
        if (!e.Id(id) || !e.Size(size)) break;
        if (id == 0x1F43B675) break;  // Cluster: audio data begins
        if (size == ~0ull) break;
        const size_t avail = head.size() - e.p;
        if (size <= avail) {
            dispatch(id, sv(head).substr(e.p, (size_t)size));
            e.p += (size_t)size;
        } else if ((id == 0x1941A469 && art.WantsImage()) || id == 0x1254C367 || id == 0x1043A770) {
            if (size <= (16u << 20)) {
                const std::string big = f.Read(e.p, (size_t)size);
                if (big.size() == size) dispatch(id, big);
            }
            if (elemStart + (e.p - elemStart) + size >= head.size()) break;
        } else {
            break;
        }
    }

    // Follow SeekHead for metadata placed after Clusters (common in FFmpeg/mkvmerge files).
    for (const auto& [sid, rel] : m.seeks) {
        const bool want = (sid == 0x1549A966 && !m.gotInfo) || (sid == 0x1654AE6B && !m.gotTracks) ||
                          (sid == 0x1254C367 && !m.gotTags) || (sid == 0x1941A469 && !m.gotAttachments && art.WantsImage()) ||
                          (sid == 0x1043A770 && !m.gotChapters && art.chapters != nullptr);
        if (!want || rel > segEnd - segFirst) continue;
        const uint64_t absPos = segFirst + rel;
        const std::string hdr = f.Read(absPos, 16);
        Ebml se{hdr};
        uint32_t gotId = 0;
        uint64_t gotSize = 0;
        if (!se.Id(gotId) || gotId != sid || !se.Size(gotSize) || gotSize == ~0ull || gotSize > (16u << 20)) continue;
        if (gotSize > segEnd - (absPos + se.p)) continue;
        const std::string body = f.Read(absPos + se.p, (size_t)gotSize);
        if (body.size() == gotSize) dispatch(sid, body);
    }

    if (t.title.empty() && !m.segTitle.empty()) t.title = std::move(m.segTitle);
    t.duration = m.duration * m.scale / 1e9;
    if (!std::isfinite(t.duration) || t.duration < 0) t.duration = 0;  // a huge scale or a negative duration
    if (t.duration > 0) t.bitrate = Kbps(f.Size(), t.duration);
    return true;
}

}  // namespace tagread
