// Converted copies (Convert a copy to), with tags and pictures: exact FLAC/WAV from any source whose
// samples cordinal reads exactly (FLAC, WAV, AIFF, AU, CAF and .cord), or built-in MP3/AAC copies from
// any source it plays. FLAC frames come from the built-in encoder (encode/flac_encoder.h). Every
// sibling temporary file is read back and verified before a no-replace rename publishes it; the
// source, the library and the conversion undo logs are never touched.
#include "convert.h"
#include "cord.h"
#include "cue.h"
#include "decoder.h"
#include "native_audio.h"
#include "streamfile.h"
#include "aac_encoder.h"
#include "audio_encode.h"
#include "encode/alac_encoder.h"
#include "encode/ape_encoder.h"
#include "encode/flac_encoder.h"
#include "encode/tta_encoder.h"
#include "encode/wavpack_encoder.h"

#include <algorithm>
#include <charconv>
#include <clocale>
#include <cmath>
#include <cstdio>
#ifndef _WIN32
#include <unistd.h>
#endif

namespace {

void Be(std::string& out, uint64_t value, unsigned bytes) {
    while (bytes) out += (char)(value >> (--bytes * 8));
}

bool MetadataBlock(std::string& out, unsigned type, std::string_view body) {
    if (body.size() > 0xFFFFFF) return false;
    out += (char)type;
    Be(out, body.size(), 3);
    out += body;
    return true;
}

// Keep repeated and free-form fields as separate comments. Unknown typed fields fail explicitly:
// a future extension must never appear to export successfully while silently losing its tags.
bool Comments(std::string_view meta, std::vector<std::string>& comments) {
    static constexpr const char* text[] = {"TITLE", "ARTIST", "ALBUM", "ALBUMARTIST", "GENRE", "DATE",
                                           "COMPOSER", "COMMENT", "GROUPING", "LABEL", "LYRICS"};
    static constexpr const char* numbers[] = {"TRACKNUMBER", "TRACKTOTAL", "DISCNUMBER", "DISCTOTAL", "BPM"};
    static constexpr const char* gains[] = {"REPLAYGAIN_TRACK_GAIN", "REPLAYGAIN_TRACK_PEAK",
                                            "REPLAYGAIN_ALBUM_GAIN", "REPLAYGAIN_ALBUM_PEAK"};
    for (size_t at = 0; at < meta.size();) {
        cord::Entry e;
        if (!cord::NextEntry(meta, at, e)) return false;
        std::string key, value(e.value);
        if (e.id == cord::kFreeForm) key = e.key;
        else if (e.id >= cord::kTitle && e.id <= cord::kLyrics) key = text[e.id - cord::kTitle];
        else if (e.id >= cord::kTrack && e.id <= cord::kBpm && e.value.size() == 4) {
            key = numbers[e.id - cord::kTrack];
            value = std::to_string(cord::Le32((const uint8_t*)e.value.data()));
        } else if (e.id == cord::kCompilation && e.value == std::string_view("\1", 1)) {
            key = "COMPILATION";
            value = "1";
        } else if (e.id >= cord::kTrackGain && e.id <= cord::kAlbumPeak && e.value.size() == 4) {
            key = gains[e.id - cord::kTrackGain];
            float gain;
            memcpy(&gain, e.value.data(), 4);
            if (!std::isfinite(gain)) return false;
            char buffer[64];
            const int n = std::snprintf(buffer, sizeof buffer, "%.9g", (double)gain);
            if (n <= 0 || n >= sizeof buffer) return false;
            value.assign(buffer, (size_t)n);
            // Nine significant digits round-trip a stored float. Vorbis comments always use a
            // dot, even when the UI's locale uses a comma or a multibyte decimal separator.
            const std::string_view decimal = localeconv()->decimal_point;
            if (!decimal.empty() && decimal != ".")
                if (const size_t dot = value.find(decimal); dot != value.npos) value.replace(dot, decimal.size(), ".");
            if (e.id == cord::kTrackGain || e.id == cord::kAlbumGain) value += " dB";
        } else return false;
        if (key.empty() || std::any_of(key.begin(), key.end(), [](unsigned char c) { return c < 32 || c > 125 || c == '='; }))
            return false;
        comments.push_back(key + "=" + value);
    }
    return true;
}

struct ExportTags {
    std::vector<std::string> comments, pictures;
};

// A .cord PICT payload as the body of a FLAC PICTURE block.
bool FlacPicture(const std::string& bytes, std::string& block) {
    uint8_t type;
    std::string_view image;
    if (bytes.size() > 0xFFFFFF || !cord::ParsePicture(bytes, type, image)) return false;
    const size_t mime = (uint8_t)bytes[1], describedAt = 2 + mime;
    const size_t described = cord::Le32((const uint8_t*)bytes.data() + describedAt);
    block.clear();
    Be(block, type, 4);
    Be(block, mime, 4);
    block.append(bytes, 2, mime);
    Be(block, described, 4);
    block.append(bytes, describedAt + 4, described);
    block.append(16, '\0');  // dimensions and colour depth unspecified in .cord
    Be(block, image.size(), 4);
    block += image;
    return true;
}

// "fLaC", STREAMINFO, the comments and the pictures. STREAMINFO's frame sizes and MD5 are patched in
// once the audio is written.
bool FlacHead(const PcmFormat& format, const std::vector<std::string>& comments, const std::vector<std::string>& pictures,
              std::string& head) {
    head = "fLaC";
    MetadataBlock(head, 0, cordinal::encode::FlacStreamInfo(format.rate, format.channels, format.bits, format.frames, 0, 0, {}));
    std::string vorbis;
    cord::PutLe(vorbis, 8, 4);
    vorbis += "cordinal";
    cord::PutLe(vorbis, comments.size(), 4);
    for (const auto& c : comments) {
        cord::PutLe(vorbis, c.size(), 4);
        vorbis += c;
    }
    if (!MetadataBlock(head, pictures.empty() ? 0x84 : 4, vorbis)) return false;
    for (size_t i = 0; i < pictures.size(); ++i)
        if (!MetadataBlock(head, i + 1 == pictures.size() ? 0x86 : 6, pictures[i])) return false;
    return true;
}

// The source's tags as Vorbis comments and FLAC PICTURE blocks (and, in `tags`, .cord PICT payloads for
// the ID3 and MP4 writers). A .cord file's META and PICT chunks are read whole; any other source goes
// through CordTagsFrom, the same tags a conversion to .cord would carry.
bool Metadata(const std::wstring& from, FileSource& input, const PcmFormat& format, std::string& head, ExportTags* tags = nullptr) {
    std::vector<std::string> comments, pictures;
    auto picture = [&](const std::string& bytes) {
        std::string block;
        if (!FlacPicture(bytes, block)) return false;
        pictures.push_back(std::move(block));
        if (tags) tags->pictures.push_back(bytes);
        return true;
    };
    std::string bytes;
    if (ExtOf(from) != L"cord") {
        std::vector<std::string> payloads;
        if (!Comments(CordTagsFrom(from, payloads), comments)) return false;
        for (const auto& p : payloads)
            if (!picture(p)) return false;
    } else {
        if (!input.Read(0, cord::kHeaderBytes, bytes) || !cord::IsHeader((const uint8_t*)bytes.data())) return false;
        for (uint64_t at = cord::kHeaderBytes; at < input.Size();) {
            if (!input.Read(at, cord::kChunkHeaderBytes, bytes)) return false;
            const uint32_t id = cord::Le32((const uint8_t*)bytes.data());
            const uint64_t size = cord::Le64((const uint8_t*)bytes.data() + 4);
            at += cord::kChunkHeaderBytes;
            if (size > input.Size() - at) return false;
            if (id == cord::kMeta || id == cord::kPicture) {
                if (size > 0xFFFFFF || !input.Read(at, (size_t)size, bytes)) return false;
                if (id == cord::kMeta ? !Comments(bytes, comments) : !picture(bytes)) return false;
            }
            at += size;
        }
    }
    if (tags) { tags->comments = std::move(comments); return true; }
    // A source converted from a FLAC that stored the mask already carries the comment; don't repeat it.
    const bool hasMask = std::any_of(comments.begin(), comments.end(),
                                     [](const std::string& c) { return c.starts_with("WAVEFORMATEXTENSIBLE_CHANNEL_MASK="); });
    if (format.channelMask && !hasMask) {
        // Speaker assignments are independent of the channel count. This standard FLAC comment
        // carries WAVE's channel order without rearranging any samples.
        char mask[16];
        const auto result = std::to_chars(mask, mask + sizeof mask, format.channelMask, 16);
        comments.push_back("WAVEFORMATEXTENSIBLE_CHANNEL_MASK=0x" + std::string(mask, result.ptr));
    }
    return FlacHead(format, comments, pictures, head);
}

std::string Integer(uint64_t value, unsigned bytes, bool syncsafe = false) {
    std::string out(bytes, '\0');
    while (bytes) { out[--bytes] = (char)(value & (syncsafe ? 127 : 255)); value >>= syncsafe ? 7 : 8; }
    return out;
}

std::string Box(std::string_view name, std::string_view bytes) {
    return Integer(bytes.size() + 8, 4) + std::string(name) + std::string(bytes);
}

// A field's normal ID3 / MP4 name; unknown keys remain user-text / freeform fields. Repeated
// values stay separate, and ID3v2.4 keeps complete UTF-8 dates rather than reducing them to a year.
struct Field { const char *key, *id3, *mp4; };
constexpr Field kFields[] = {
    {"TITLE", "TIT2", "\xA9nam"}, {"ARTIST", "TPE1", "\xA9" "ART"}, {"ALBUM", "TALB", "\xA9" "alb"},
    {"ALBUMARTIST", "TPE2", "aART"}, {"GENRE", "TCON", "\xA9gen"}, {"DATE", "TDRC", "\xA9" "day"},
    {"COMPOSER", "TCOM", "\xA9wrt"}, {"GROUPING", "TIT1", "\xA9grp"}, {"LABEL", "TPUB", ""},
    {"COMMENT", "COMM", "\xA9" "cmt"}, {"LYRICS", "USLT", "\xA9lyr"},
    {"TRACKNUMBER", "TRCK", "trkn"}, {"DISCNUMBER", "TPOS", "disk"}, {"BPM", "TBPM", "tmpo"}, {"COMPILATION", "TCMP", "cpil"},
};

std::string Tags(const ExportTags& tags, bool mp4, unsigned sourceRate) {
    std::string body;
    auto data = [](unsigned type, const std::string& text) { return Box("data", Integer(type, 4) + std::string(4, '\0') + text); };
    auto frame = [&](std::string_view name, const std::string& text) {
        body += std::string(name) + Integer(text.size(), 4, true) + std::string(2, '\0') + text;
    };
    auto valueOf = [&](std::string_view key) {
        const std::string prefix = std::string(key) + "=";
        for (const auto& c : tags.comments) if (c.starts_with(prefix)) return c.substr(prefix.size());
        return std::string();
    };
    for (const auto& comment : tags.comments) {
        const size_t equal = comment.find('=');
        const std::string key = comment.substr(0, equal);
        std::string value = comment.substr(equal + 1);
        if (sourceRate && key == "WAVEFORMATEXTENSIBLE_CHANNEL_MASK") continue;  // lossy copies are stereo
        if (sourceRate && (key == "LOOPSTART" || key == "LOOPEND" || key == "LOOPLENGTH")) {
            uint64_t n = 0;
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), n);
            if (parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size()) {
                const long double scaled = std::round((long double)n * 48000 / sourceRate);
                if (scaled < (long double)UINT64_MAX) value = std::to_string((uint64_t)scaled);
            }
        }
        const Field* field = nullptr;
        for (const auto& f : kFields) if (key == f.key) { field = &f; break; }
        if (!mp4) {
            if (field) {
                if (key == "TRACKNUMBER" || key == "DISCNUMBER") {
                    const auto total = valueOf(key == "TRACKNUMBER" ? "TRACKTOTAL" : "DISCTOTAL");
                    if (!total.empty()) value += "/" + total;
                }
                frame(field->id3, std::string(1, '\3') +
                      ((key == "COMMENT" || key == "LYRICS") ? std::string("eng\0", 4) : std::string()) + value);
            } else frame("TXXX", std::string(1, '\3') + key + '\0' + value);
        } else {
            std::string type = field ? field->mp4 : "";
            unsigned kind = 1;
            std::string stored = value;
            if (type == "trkn" || type == "disk") {
                const auto total = valueOf(type == "trkn" ? "TRACKTOTAL" : "DISCTOTAL");
                uint64_t n = 0, t = 0;
                const auto a = std::from_chars(value.data(), value.data() + value.size(), n);
                const auto b = std::from_chars(total.data(), total.data() + total.size(), t);
                if (a.ec != std::errc{} || a.ptr != value.data() + value.size() || n > 65535 ||
                    (!total.empty() && (b.ec != std::errc{} || b.ptr != total.data() + total.size() || t > 65535))) type.clear();
                else { kind = 0; stored = std::string(2, '\0') + Integer(n, 2) + Integer(t, 2) + (type == "trkn" ? std::string(2, '\0') : ""); }
            } else if (type == "tmpo" || type == "cpil") {
                uint64_t n = 0;
                const auto parsed = std::from_chars(value.data(), value.data() + value.size(), n);
                if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || n > 65535) type.clear();
                else { kind = 21; stored = Integer(n, type == "cpil" ? 1 : 2); }
            }
            if (type.empty())
                body += Box("----", Box("mean", std::string(4, '\0') + "com.apple.iTunes") +
                                      Box("name", std::string(4, '\0') + key) + data(1, value));
            else body += Box(type, data(kind, stored));
        }
    }
    for (const auto& picture : tags.pictures) {
        uint8_t type = 0;
        std::string_view image;
        cord::ParsePicture(picture, type, image);  // Metadata validated it before keeping it
        const size_t mime = (uint8_t)picture[1], at = 2 + mime;
        const size_t described = cord::Le32((const uint8_t*)picture.data() + at);
        if (mp4) body += Box("covr", data(image.starts_with("\x89PNG") ? 14 : 13, std::string(image)));
        else frame("APIC", std::string(1, '\3') + picture.substr(2, mime) + '\0' + (char)type +
                           picture.substr(at + 4, described) + '\0' + std::string(image));
    }
    if (body.size() > 0xFFFFFF) return {};
    return mp4 ? body : std::string("ID3\4\0\0", 6) + Integer(body.size(), 4, true) + body;
}

// Build Matroska Tags (0x1254C367) and Attachments (0x1941A469) elements from export tags.
bool WebmMetadata(const ExportTags& tags, unsigned sourceRate, std::string& tagsElem, std::string& attachElem) {
    tagsElem.clear();
    attachElem.clear();
    std::string simpleTags;
    for (const auto& comment : tags.comments) {
        const size_t equal = comment.find('=');
        const std::string_view key(comment.data(), equal);
        std::string value = comment.substr(equal + 1);
        if (sourceRate && key == "WAVEFORMATEXTENSIBLE_CHANNEL_MASK") continue;
        if (sourceRate && (key == "LOOPSTART" || key == "LOOPEND" || key == "LOOPLENGTH")) {
            uint64_t n = 0;
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), n);
            if (parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size()) {
                const long double scaled = std::round((long double)n * 48000 / sourceRate);
                if (scaled < (long double)UINT64_MAX) value = std::to_string((uint64_t)scaled);
            }
        }
        ebml::SimpleTag(simpleTags, key, value);
    }
    if (!simpleTags.empty()) {
        std::string tagBody("\x63\xC0\x84\x68\xCA\x81\x32", 7), tagElem;
        tagBody += simpleTags;
        ebml::Elem(tagElem, 0x7373, tagBody);
        ebml::Elem(tagsElem, 0x1254C367, tagElem);
    }
    std::string files;
    uint64_t uid = 1;
    for (const auto& picture : tags.pictures) {
        uint8_t type = 0;
        std::string_view image;
        cord::ParsePicture(picture, type, image);
        ebml::CoverAttachment(files, image, uid++);
    }
    if (!files.empty()) ebml::Elem(attachElem, 0x1941A469, files);
    return tagsElem.size() <= (16u << 20) && attachElem.size() <= (64u << 20);
}

// Build a standard APEv2 tag (header + items + footer) for TTA, WavPack, Monkey's Audio and Musepack.
bool BuildApeV2Tag(const ExportTags& tags, unsigned sourceRate, std::string& out) {
    out.clear();
    if (tags.comments.empty() && tags.pictures.empty()) return true;
    std::string items;
    uint32_t count = 0;
    auto addItem = [&](std::string_view key, std::string_view value, uint32_t flags) {
        if (key.empty() || value.empty()) return;
        cord::PutLe(items, value.size(), 4);
        cord::PutLe(items, flags, 4);
        items.append(key.data(), key.size());
        items.push_back('\0');
        items.append(value.data(), value.size());
        ++count;
    };
    for (const auto& comment : tags.comments) {
        const size_t eq = comment.find('=');
        const std::string key = comment.substr(0, eq);
        std::string value = comment.substr(eq + 1);
        if (sourceRate && key == "WAVEFORMATEXTENSIBLE_CHANNEL_MASK") continue;
        if (sourceRate && (key == "LOOPSTART" || key == "LOOPEND" || key == "LOOPLENGTH")) {
            uint64_t n = 0;
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), n);
            if (parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size()) {
                const long double scaled = std::round((long double)n * 48000 / sourceRate);
                if (scaled < (long double)UINT64_MAX) value = std::to_string((uint64_t)scaled);
            }
        }
        addItem(key, value, 0);
    }
    bool frontWritten = false;
    for (const auto& picture : tags.pictures) {
        uint8_t type = 0;
        std::string_view image;
        if (!cord::ParsePicture(picture, type, image) || image.empty()) continue;
        const bool png = image.size() >= 8 && memcmp(image.data(), "\x89PNG\r\n\x1A\n", 8) == 0;
        std::string val = png ? "cover.png" : "cover.jpg";
        val.push_back('\0');
        val.append(image.data(), image.size());
        const bool isFront = (type == 3 || !frontWritten);
        if (isFront) frontWritten = true;
        addItem(isFront ? "Cover Art (Front)" : "Cover Art (Other)", val, 2u);
    }
    if (!count) return true;
    const uint64_t tagSize = items.size() + 32;
    if (tagSize > (32u << 20)) return false;
    auto writeHdr = [&](uint32_t flags) {
        out.append("APETAGEX", 8);
        cord::PutLe(out, 2000, 4);
        cord::PutLe(out, tagSize, 4);
        cord::PutLe(out, count, 4);
        cord::PutLe(out, flags, 4);
        out.append(8, '\0');
    };
    out.reserve((size_t)tagSize + 32);
    writeHdr(0xA0000000u);  // header
    out += items;
    writeHdr(0x80000000u);  // footer
    return true;
}

std::string Utf8ToUtf16LeZ(std::string_view utf8) {
    std::string out;
    out.reserve(utf8.size() * 2 + 2);
    auto put16 = [&](uint16_t u) {
        out.push_back((char)(u & 0xFF));
        out.push_back((char)(u >> 8));
    };
    for (size_t i = 0; i < utf8.size();) {
        uint32_t cp = (uint8_t)utf8[i++];
        if (cp >= 0x80) {
            int more = 0;
            if ((cp & 0xE0) == 0xC0) { cp &= 0x1F; more = 1; }
            else if ((cp & 0xF0) == 0xE0) { cp &= 0x0F; more = 2; }
            else if ((cp & 0xF8) == 0xF0) { cp &= 0x07; more = 3; }
            else { cp = 0xFFFD; }
            while (more-- > 0 && i < utf8.size() && ((uint8_t)utf8[i] & 0xC0) == 0x80)
                cp = (cp << 6) | ((uint8_t)utf8[i++] & 0x3F);
        }
        if (cp <= 0xFFFF) {
            put16((uint16_t)cp);
        } else if (cp <= 0x10FFFF) {
            cp -= 0x10000;
            put16((uint16_t)(0xD800 + (cp >> 10)));
            put16((uint16_t)(0xDC00 + (cp & 0x3FF)));
        }
    }
    put16(0);
    return out;
}

// Build ASF Content Description + Extended Content Description objects for WMA export.
bool BuildAsfMetadata(const ExportTags& tags, unsigned sourceRate, std::vector<std::string>& objects) {
    objects.clear();
    static constexpr char kAsfContent[] = "\x33\x26\xB2\x75\x8E\x66\xCF\x11\xA6\xD9\x00\xAA\x00\x62\xCE\x6C";
    static constexpr char kAsfExtContent[] = "\x40\xA4\xD0\xD2\x07\xE3\xD2\x11\x97\xF0\x00\xA0\xC9\x5E\xA8\x50";
    auto asfObj = [](const char guid[16], std::string_view body) {
        std::string obj;
        obj.reserve(24 + body.size());
        obj.append(guid, 16);
        cord::PutLe(obj, 24 + body.size(), 8);
        obj.append(body.data(), body.size());
        return obj;
    };
    auto valueOf = [&](std::string_view key) {
        const std::string prefix = std::string(key) + "=";
        for (const auto& c : tags.comments)
            if (c.starts_with(prefix)) return c.substr(prefix.size());
        return std::string();
    };

    std::string title, artist, comment;
    std::string extBody;
    uint16_t extCount = 0;
    auto addExt = [&](std::string_view name, uint16_t type, std::string_view val) {
        const std::string name16 = Utf8ToUtf16LeZ(name);
        if (name16.size() > 65535 || val.size() > 65535 || extCount == 65535) return;
        cord::PutLe(extBody, name16.size(), 2);
        extBody += name16;
        cord::PutLe(extBody, type, 2);
        cord::PutLe(extBody, val.size(), 2);
        extBody.append(val.data(), val.size());
        ++extCount;
    };

    for (const auto& c : tags.comments) {
        const size_t eq = c.find('=');
        const std::string key = c.substr(0, eq);
        std::string val = c.substr(eq + 1);
        if (sourceRate && key == "WAVEFORMATEXTENSIBLE_CHANNEL_MASK") continue;
        if (sourceRate && (key == "LOOPSTART" || key == "LOOPEND" || key == "LOOPLENGTH")) {
            uint64_t n = 0;
            const auto parsed = std::from_chars(val.data(), val.data() + val.size(), n);
            if (parsed.ec == std::errc{} && parsed.ptr == val.data() + val.size()) {
                const long double scaled = std::round((long double)n * 48000 / sourceRate);
                if (scaled < (long double)UINT64_MAX) val = std::to_string((uint64_t)scaled);
            }
        }
        if (key == "TITLE" && title.empty()) { title = val; continue; }
        if (key == "ARTIST") {
            if (artist.empty()) artist = val;
            else artist += "; " + val;
            continue;
        }
        if (key == "COMMENT" && comment.empty()) { comment = val; continue; }
        std::string asfKey = key;
        if (key == "ALBUM") asfKey = "WM/AlbumTitle";
        else if (key == "ALBUMARTIST") asfKey = "WM/AlbumArtist";
        else if (key == "GENRE") asfKey = "WM/Genre";
        else if (key == "DATE") asfKey = "WM/Year";
        else if (key == "COMPOSER") asfKey = "WM/Composer";
        else if (key == "GROUPING") asfKey = "WM/ContentGroupDescription";
        else if (key == "LABEL") asfKey = "WM/Publisher";
        else if (key == "BPM") asfKey = "WM/BeatsPerMinute";
        else if (key == "COMPILATION") asfKey = "WM/IsCompilation";
        else if (key == "LYRICS") asfKey = "WM/Lyrics";
        else if (key == "TRACKNUMBER") {
            asfKey = "WM/TrackNumber";
            const auto total = valueOf("TRACKTOTAL");
            if (!total.empty()) val += "/" + total;
        } else if (key == "DISCNUMBER") {
            asfKey = "WM/PartOfSet";
            const auto total = valueOf("DISCTOTAL");
            if (!total.empty()) val += "/" + total;
        }
        addExt(asfKey, 0, Utf8ToUtf16LeZ(val));
    }

    for (const auto& picture : tags.pictures) {
        uint8_t ptype = 0;
        std::string_view image;
        if (!cord::ParsePicture(picture, ptype, image) || image.empty()) continue;
        const bool png = image.size() >= 8 && memcmp(image.data(), "\x89PNG\r\n\x1A\n", 8) == 0;
        std::string pic;
        pic.push_back((char)ptype);
        cord::PutLe(pic, image.size(), 4);
        pic += Utf8ToUtf16LeZ(png ? "image/png" : "image/jpeg");
        pic.append(2, '\0');  // empty UTF-16LE description
        pic.append(image.data(), image.size());
        if (pic.size() <= 65535) addExt("WM/Picture", 1, pic);
    }

    if (!title.empty() || !artist.empty() || !comment.empty()) {
        const std::string t16 = title.empty() ? std::string() : Utf8ToUtf16LeZ(title);
        const std::string a16 = artist.empty() ? std::string() : Utf8ToUtf16LeZ(artist);
        const std::string d16 = comment.empty() ? std::string() : Utf8ToUtf16LeZ(comment);
        if (t16.size() > 65535 || a16.size() > 65535 || d16.size() > 65535) return false;
        std::string body;
        cord::PutLe(body, t16.size(), 2);
        cord::PutLe(body, a16.size(), 2);
        cord::PutLe(body, 0, 2);
        cord::PutLe(body, d16.size(), 2);
        cord::PutLe(body, 0, 2);
        body += t16 + a16 + d16;
        objects.push_back(asfObj(kAsfContent, body));
    }
    if (extCount) {
        std::string body;
        cord::PutLe(body, extCount, 2);
        body += extBody;
        objects.push_back(asfObj(kAsfExtContent, body));
    }
    return true;
}

std::string Base64Encode(std::string_view data) {
    static constexpr char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((data.size() + 2) / 3 * 4);
    for (size_t i = 0; i < data.size(); i += 3) {
        const uint32_t a = (uint8_t)data[i];
        const uint32_t b = i + 1 < data.size() ? (uint8_t)data[i + 1] : 0;
        const uint32_t c = i + 2 < data.size() ? (uint8_t)data[i + 2] : 0;
        const uint32_t n = (a << 16) | (b << 8) | c;
        out.push_back(kAlphabet[(n >> 18) & 63]);
        out.push_back(kAlphabet[(n >> 12) & 63]);
        out.push_back(i + 1 < data.size() ? kAlphabet[(n >> 6) & 63] : '=');
        out.push_back(i + 2 < data.size() ? kAlphabet[n & 63] : '=');
    }
    return out;
}

// Build Vorbis comments for Ogg containers (Opus / Vorbis), scaling loop points to 48 kHz and
// encoding pictures as base64 METADATA_BLOCK_PICTURE entries.
bool OggComments(const ExportTags& tags, unsigned sourceRate, std::vector<std::string>& out) {
    out.clear();
    size_t total = 0;
    for (const auto& comment : tags.comments) {
        const size_t equal = comment.find('=');
        const std::string key = comment.substr(0, equal);
        std::string value = comment.substr(equal + 1);
        if (sourceRate && key == "WAVEFORMATEXTENSIBLE_CHANNEL_MASK") continue;
        if (sourceRate && (key == "LOOPSTART" || key == "LOOPEND" || key == "LOOPLENGTH")) {
            uint64_t n = 0;
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), n);
            if (parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size()) {
                const long double scaled = std::round((long double)n * 48000 / sourceRate);
                if (scaled < (long double)UINT64_MAX) value = std::to_string((uint64_t)scaled);
            }
        }
        out.push_back(key + "=" + value);
        total += out.back().size() + 4;
    }
    for (const auto& picture : tags.pictures) {
        std::string block;
        if (!FlacPicture(picture, block)) return false;
        out.push_back("METADATA_BLOCK_PICTURE=" + Base64Encode(block));
        total += out.back().size() + 4;
    }
    return total <= (64u << 20);
}

// Reassembles the second logical packet (index 1: OpusTags or Vorbis comment header) from an Ogg file
// so verification can check metadata integrity even when large cover art spans multiple Ogg pages.
bool ReadOggPacket1(FileSource& file, std::string& packet) {
    packet.clear();
    uint64_t at = 0;
    unsigned pktIndex = 0;
    bool inPkt = false;
    while (at + 27 <= file.Size()) {
        std::string hdr;
        if (!file.Read(at, 27, hdr) || hdr.compare(0, 4, "OggS") != 0) return false;
        const unsigned segs = (uint8_t)hdr[26];
        std::string table;
        if (at + 27 + segs > file.Size() || !file.Read(at + 27, segs, table)) return false;
        size_t payload = 0;
        for (unsigned i = 0; i < segs; ++i) payload += (uint8_t)table[i];
        uint64_t dataAt = at + 27 + segs;
        if (dataAt + payload > file.Size()) return false;
        size_t off = 0;
        for (unsigned i = 0; i < segs; ++i) {
            const unsigned n = (uint8_t)table[i];
            if (!inPkt) inPkt = true;
            if (pktIndex == 1 && n) {
                std::string piece;
                if (!file.Read(dataAt + off, n, piece)) return false;
                packet += piece;
            }
            off += n;
            if (n < 255) {
                if (pktIndex == 1) return true;
                ++pktIndex;
                inPkt = false;
            }
        }
        at = dataAt + payload;
    }
    return false;
}

std::string Extended80(unsigned rate) {
    std::string out(10, '\0');
    if (!rate) return out;
    unsigned msb = 0;
    for (unsigned r = rate; r > 1; r >>= 1) ++msb;
    const uint16_t exp = (uint16_t)(16383 + msb);
    const uint64_t mant = (uint64_t)rate << (63 - msb);
    out[0] = (char)(exp >> 8);
    out[1] = (char)(exp & 0xFF);
    for (int i = 0; i < 8; ++i) out[2 + i] = (char)((mant >> ((7 - i) * 8)) & 0xFF);
    return out;
}

bool AiffHeader(const PcmFormat& f, const std::string& tags, std::string& head) {
    const unsigned bytes = (f.bits + 7) / 8;
    const uint64_t audio = f.frames * f.channels * bytes;
    const uint64_t id3Chunk = tags.empty() ? 0 : (8 + tags.size() + (tags.size() & 1));
    const uint64_t formSize = 4 + 26 + id3Chunk + 16 + audio + (audio & 1);
    if (f.frames > UINT32_MAX || 8 + audio > UINT32_MAX || formSize > UINT32_MAX) return false;
    head = "FORM";
    Be(head, formSize, 4);
    head += "AIFF";
    head += "COMM";
    Be(head, 18, 4);
    Be(head, f.channels, 2);
    Be(head, f.frames, 4);
    Be(head, f.bits, 2);
    head += Extended80(f.rate);
    if (!tags.empty()) {
        head += "ID3 ";
        Be(head, tags.size(), 4);
        head += tags;
        if (tags.size() & 1) head += '\0';
    }
    head += "SSND";
    Be(head, 8 + audio, 4);
    Be(head, 0, 4);  // offset
    Be(head, 0, 4);  // blockSize
    return true;
}

std::string AlacMoov(const cordinal::encode::AlacEncoder& encoder, const PcmFormat& f,
                     const std::vector<uint32_t>& sizes, uint32_t lastFrames, uint32_t mdatData,
                     uint64_t totalBytes, const std::string& metadata) {
    const bool wide = f.frames > UINT32_MAX;
    const uint32_t avgBitrate = f.frames ? (uint32_t)std::min<uint64_t>(UINT32_MAX, totalBytes * 8 * f.rate / f.frames) : 0;
    const std::string cookie = encoder.SpecificConfig(encoder.MaxFrameBytes(), avgBitrate);
    const uint32_t stsdRate = (f.rate <= 65535 ? f.rate : 44100u) << 16;
    mp4box::Writer w;
    w.out.reserve(768 + sizes.size() * 4 + metadata.size());
    const size_t moov = w.Begin("moov");
    {
        const size_t mvhd = w.BeginFull("mvhd", wide ? 0x01000000u : 0u);
        w.Zeros(wide ? 16 : 8); w.Be(f.rate, 4); w.Be(f.frames, wide ? 8 : 4);
        w.Be(0x10000, 4); w.Be(0x100, 2); w.Zeros(10); w.Matrix(); w.Zeros(24); w.Be(2, 4);
        w.End(mvhd);
    }
    {
        const size_t trak = w.Begin("trak");
        {
            const size_t tkhd = w.BeginFull("tkhd", wide ? 0x01000007u : 7u);
            w.Zeros(wide ? 16 : 8); w.Be(1, 4); w.Zeros(4); w.Be(f.frames, wide ? 8 : 4);
            w.Zeros(12); w.Be(0x100, 2); w.Zeros(2); w.Matrix(); w.Zeros(8);
            w.End(tkhd);
        }
        {
            const size_t mdia = w.Begin("mdia");
            {
                const size_t mdhd = w.BeginFull("mdhd", wide ? 0x01000000u : 0u);
                w.Zeros(wide ? 16 : 8); w.Be(f.rate, 4); w.Be(f.frames, wide ? 8 : 4);
                w.Be(0x55C4, 2); w.Zeros(2);
                w.End(mdhd);
            }
            {
                const size_t hdlr = w.BeginFull("hdlr", 0);
                w.Zeros(4); w.Str("soun"); w.Zeros(12); w.Bytes("SoundHandler", 13);
                w.End(hdlr);
            }
            {
                const size_t minf = w.Begin("minf");
                { const size_t smhd = w.BeginFull("smhd", 0); w.Zeros(4); w.End(smhd); }
                {
                    const size_t dinf = w.Begin("dinf");
                    const size_t dref = w.BeginFull("dref", 0);
                    w.Be(1, 4);
                    const size_t url = w.BeginFull("url ", 1);
                    w.End(url);
                    w.End(dref);
                    w.End(dinf);
                }
                {
                    const size_t stbl = w.Begin("stbl");
                    {
                        const size_t stsd = w.BeginFull("stsd", 0);
                        w.Be(1, 4);
                        const size_t alacEntry = w.Begin("alac");
                        w.Zeros(6); w.Be(1, 2); w.Zeros(8); w.Be(f.channels, 2); w.Be(16, 2);
                        w.Zeros(4); w.Be(stsdRate, 4);
                        { const size_t inner = w.BeginFull("alac", 0); w.Str(cookie); w.End(inner); }
                        w.End(alacEntry);
                        w.End(stsd);
                    }
                    {
                        const size_t stts = w.BeginFull("stts", 0);
                        if (sizes.size() == 1) {
                            w.Be(1, 4); w.Be(1, 4); w.Be(lastFrames, 4);
                        } else if (lastFrames == cordinal::encode::AlacEncoder::kFrameLength) {
                            w.Be(1, 4); w.Be(sizes.size(), 4); w.Be(cordinal::encode::AlacEncoder::kFrameLength, 4);
                        } else {
                            w.Be(2, 4); w.Be(sizes.size() - 1, 4); w.Be(cordinal::encode::AlacEncoder::kFrameLength, 4);
                            w.Be(1, 4); w.Be(lastFrames, 4);
                        }
                        w.End(stts);
                    }
                    { const size_t stsc = w.BeginFull("stsc", 0); w.Be(1, 4); w.Be(1, 4); w.Be(sizes.size(), 4); w.Be(1, 4); w.End(stsc); }
                    {
                        const size_t stsz = w.BeginFull("stsz", 0);
                        w.Zeros(4); w.Be(sizes.size(), 4);
                        for (uint32_t s : sizes) w.Be(s, 4);
                        w.End(stsz);
                    }
                    { const size_t stco = w.BeginFull("stco", 0); w.Be(1, 4); w.Be(mdatData, 4); w.End(stco); }
                    w.End(stbl);
                }
                w.End(minf);
            }
            w.End(mdia);
        }
        w.End(trak);
    }
    if (!metadata.empty()) {
        const size_t udta = w.Begin("udta");
        const size_t meta = w.BeginFull("meta", 0);
        { const size_t hdlr = w.BeginFull("hdlr", 0); w.Zeros(4); w.Str("mdirappl"); w.Zeros(9); w.End(hdlr); }
        { const size_t ilst = w.Begin("ilst"); w.Str(metadata); w.End(ilst); }
        w.End(meta);
        w.End(udta);
    }
    w.End(moov);
    return std::move(w.out);
}

// An MP3 Info frame (Xing's layout for constant bitrates) with a LAME tag, as LAME and FFmpeg write
// it, so other players as well as cordinal trim the encoder's lead-in and padding. `first` is the
// first audio frame's header, whose rate, mode and bitrate the Info frame repeats. The version field
// names cordinal; the tag's CRC covers the frame's first 190 bytes.
std::string Mp3InfoFrame(const uint8_t* first, unsigned bytes, uint32_t frames, uint32_t total, unsigned kbps, unsigned delay,
                         unsigned padding) {
    std::string f(bytes, '\0');
    f[0] = (char)first[0];
    f[1] = (char)(first[1] | 1);  // no CRC
    f[2] = (char)(first[2] & ~2);  // no padding byte
    f[3] = (char)first[3];
    auto be = [&](size_t at, uint32_t v) { for (int i = 3; i >= 0; --i, v >>= 8) f[at + i] = (char)(v & 255); };
    const bool mono = (first[3] >> 6) == 3;
    size_t at = 4 + (mono ? 17 : 32);
    memcpy(&f[at], "Info", 4);
    be(at + 4, 15);  // frames, bytes, TOC and quality present
    be(at + 8, frames);
    be(at + 12, total);
    for (unsigned i = 0; i < 100; ++i) f[at + 16 + i] = (char)(i * 256 / 100);
    be(at + 116, 0);
    const size_t lame = at + 120;
    memcpy(&f[lame], "LAMEcord1", 9);
    f[lame + 9] = 1;  // tag revision 0, constant bitrate
    f[lame + 20] = (char)std::min(kbps, 255u);
    f[lame + 21] = (char)(delay >> 4);  // 12 bits of encoder delay, then 12 of padding
    f[lame + 22] = (char)((delay & 15) << 4 | padding >> 8);
    f[lame + 23] = (char)(padding & 255);
    be(lame + 28, total);
    uint16_t crc = 0;
    for (size_t i = 0; i < lame + 34; ++i) {
        crc ^= (uint8_t)f[i];
        for (int b = 0; b < 8; ++b) crc = (uint16_t)(crc & 1 ? (crc >> 1) ^ 0xA001 : crc >> 1);
    }
    f[lame + 34] = (char)(crc >> 8);
    f[lame + 35] = (char)(crc & 255);
    return f;
}

std::string WaveHeader(const PcmFormat& f, const std::string& tags) {
    const unsigned bytes = (f.bits + 7) / 8, align = bytes * f.channels;
    const uint64_t audio = f.frames * align;
    const uint64_t riffBytes = 60 + 8 + tags.size() + (tags.size() & 1) + 8 + audio + (audio & 1);
    const bool rf64 = riffBytes - 8 > UINT32_MAX;
    std::string head = std::string(rf64 ? "RF64" : "RIFF", 4);
    cord::PutLe(head, rf64 ? UINT32_MAX : riffBytes - 8, 4);
    head += "WAVE";
    if (rf64) {
        head += "ds64";
        cord::PutLe(head, 28, 4);
        cord::PutLe(head, riffBytes + 36 - 8, 8);
        cord::PutLe(head, audio, 8);
        cord::PutLe(head, f.frames, 8);
        cord::PutLe(head, 0, 4);
    }
    head += "fmt ";
    cord::PutLe(head, 40, 4);
    cord::PutLe(head, 0xFFFE, 2);
    cord::PutLe(head, f.channels, 2);
    cord::PutLe(head, f.rate, 4);
    cord::PutLe(head, (uint64_t)f.rate * align, 4);
    cord::PutLe(head, align, 2);
    cord::PutLe(head, bytes * 8, 2);
    cord::PutLe(head, 22, 2);
    cord::PutLe(head, f.bits, 2);
    cord::PutLe(head, f.channelMask, 4);
    head += std::string("\1\0\0\0\0\0\x10\0\x80\0\0\xAA\0\x38\x9B\x71", 16);
    head += "id3 ";
    cord::PutLe(head, tags.size(), 4);
    head += tags;
    if (tags.size() & 1) head += '\0';
    head += "data";
    cord::PutLe(head, rf64 ? UINT32_MAX : audio, 4);
    return head;
}

class Output {
public:
    explicit Output(const std::wstring& path) {
        static std::atomic<unsigned> serial{0};
        const std::wstring temp = path + L".cordinal-tmp-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
                                  std::to_wstring(++serial) + L"." + ExtOf(path);
        handle_ = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle_ != INVALID_HANDLE_VALUE) path_ = temp;
    }
    ~Output() {
        if (handle_ != INVALID_HANDLE_VALUE) CloseHandle(handle_);
        if (!path_.empty()) DeleteFileW(path_.c_str());
    }
    bool Write(std::string_view bytes) {
        DWORD written = 0;
        return handle_ != INVALID_HANDLE_VALUE && WriteFile(handle_, bytes.data(), (DWORD)bytes.size(), &written, nullptr) &&
               written == bytes.size();
    }
    bool Finish(const std::string& head) {
        LARGE_INTEGER zero{};
        return SetFilePointerEx(handle_, zero, nullptr, FILE_BEGIN) && Write(head) && Close();
    }
    bool Close() {
        if (handle_ == INVALID_HANDLE_VALUE) return false;
        const bool ok = FlushFileBuffers(handle_) != FALSE;
        CloseHandle(handle_);
        handle_ = INVALID_HANDLE_VALUE;
        return ok;
    }
    const std::wstring& Path() const { return path_; }
    bool Commit(const std::wstring& path) {
#ifdef _WIN32
        if (!MoveFileExW(path_.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH)) return false;
#else
        // The compatibility layer's rename checks for collisions before renaming. A hard link
        // publishes atomically with exclusive creation, including a destination created meanwhile.
        if (link(ToUtf8(path_).c_str(), ToUtf8(path).c_str()) != 0) return false;
        DeleteFileW(path_.c_str());
#endif
        path_.clear();
        return true;
    }
private:
    HANDLE handle_ = INVALID_HANDLE_VALUE;
    std::wstring path_;
};

bool WriteFlac(PcmReader& source, std::string head, const std::wstring& to, std::wstring& error, const std::atomic<bool>& cancel);

}  // namespace

bool ExportFlac(const std::wstring& from, const std::wstring& to, std::wstring& error, const std::atomic<bool>& cancel) {
    error.clear();
    FileSource input(from);  // pin the source against tag edits or replacement until verification ends
    auto source = OpenPcmReader(from, error);
    if (!input.Valid() || !source) { if (error.empty()) error = L"Couldn't read this file."; return false; }
    const PcmFormat& f = source->Format();
    if (!cordinal::encode::FlacEncoder::Supports(f.rate, f.channels, f.bits, f.frames)) {
        error = L"FLAC needs 4- to 32-bit samples and fewer than 68,719,476,736 frames.";
        return false;
    }
    if (GetFileAttributesW(to.c_str()) != INVALID_FILE_ATTRIBUTES) {
        error = L"The destination already exists; choose another name or move it first.";
        return false;
    }
    std::string head;
    if (!Metadata(from, input, f, head)) {
        error = L"The tags are damaged, unsupported, or too large for FLAC. Nothing was exported.";
        return false;
    }
    return WriteFlac(*source, std::move(head), to, error, cancel);
}

namespace {

// Encodes `source`, read once to its end, after `head` into a sibling temporary file; reads the
// audio and the head back, and only then publishes the file at `to`.
bool WriteFlac(PcmReader& source, std::string head, const std::wstring& to, std::wstring& error, const std::atomic<bool>& cancel) {
    const PcmFormat& f = source.Format();
    Output out(to);
    error = L"Couldn't write the FLAC file. Check free space and folder permissions.";
    if (!out.Write(head)) return false;
    constexpr size_t block = cordinal::encode::FlacEncoder::kBlockFrames;
    std::vector<int32_t> pcm(block * f.channels);
    cordinal::encode::FlacEncoder encoder(f.rate, f.channels, f.bits);
    std::string frame;
    while (!cancel) {
        // The encoder needs whole blocks until the last; a reader may return fewer frames at a time.
        size_t n = 0;
        while (n < block) {
            const size_t got = source.Read(pcm.data() + n * f.channels, block - n);
            if (!got) break;
            n += got;
        }
        if (!n) break;
        frame.clear();
        encoder.Frame(pcm.data(), n, frame);
        if (!out.Write(frame)) return false;
        if (n < block) break;
    }
    if (cancel) { error = L"Cancelled."; return false; }
    if (source.Damaged()) { error = L"The source audio is damaged. Nothing was exported."; return false; }
    head.replace(8, 34, cordinal::encode::FlacStreamInfo(f.rate, f.channels, f.bits, f.frames, encoder.MinFrameBytes(),
                                                         encoder.MaxFrameBytes(), source.Digest()));
    if (!out.Finish(head)) return false;
    bool same = false;
    if (auto back = OpenFlacExact(out.Path())) {
        while (!cancel && back->Read(pcm.data(), 4096)) {}
        const PcmFormat& b = back->Format();
        same = !cancel && !back->Damaged() && back->Digest() == source.Digest() && b.frames == f.frames &&
               b.bits == f.bits && b.channels == f.channels && b.rate == f.rate;
    }
    // Audio and metadata are checked separately: a PCM hash says nothing about the tags or covers.
    FileSource check(out.Path());
    std::string bytes;
    for (size_t at = 0; same && at < head.size();) {
        const size_t n = std::min<size_t>(65536, head.size() - at);
        same = !cancel && check.Read(at, n, bytes) && bytes == std::string_view(head).substr(at, n);
        at += n;
    }
    check.Close();
    if (!same || cancel) {
        error = cancel ? L"Cancelled." : L"The FLAC audio or tags didn't verify. Nothing was exported.";
        return false;
    }
    if (!out.Commit(to)) { error = L"Couldn't publish the FLAC file; existing files are never overwritten."; return false; }
    error.clear();
    return true;
}

// Reads a new .cord back in full: its length and its own MD5 must hold, and its samples must hash
// the same as the source's. One that doesn't is removed again.
bool VerifyCord(const PcmReader& source, const std::wstring& to, std::wstring& error, const std::atomic<bool>& cancel) {
    bool same = false;
    if (auto back = OpenPcmReader(to, error)) {
        std::vector<int32_t> block(4096 * (size_t)std::max(1u, back->Format().channels));
        while (back->Read(block.data(), 4096) && !cancel) {}
        const PcmFormat &a = source.Format(), &b = back->Format();
        same = !cancel && !back->Damaged() && back->Digest() == source.Digest() && b.frames == a.frames &&
               b.channels == a.channels && b.bits == a.bits && b.rate == a.rate;
    }
    if (!same) {
        DeleteFileW(to.c_str());  // never verified, never used
        error = cancel ? L"Cancelled." : L"The new file didn't read back identical to the original, so it was removed.";
        return false;
    }
    error.clear();
    return true;
}

}  // namespace

bool WriteLossless(PcmReader& source, const std::string& meta, const std::vector<std::string>& pictures, const std::wstring& to,
                   bool flac, std::wstring& error, const std::atomic<bool>& cancel, unsigned threads) {
    error.clear();
    if (GetFileAttributesW(to.c_str()) != INVALID_FILE_ATTRIBUTES) {
        error = L"The destination already exists; move it first or choose another folder.";
        return false;
    }
    if (!flac) {
        cord::EncodeOptions options;
        options.threads = std::max(1u, threads);
        options.background = true;
        options.meta = meta;
        options.pictures = pictures;
        if (!cord::Encode(source, to, error, &cancel, options)) {
            if (cancel) error = L"Cancelled.";
            return false;
        }
        return VerifyCord(source, to, error, cancel);
    }
    std::vector<std::string> comments, blocks;
    for (const std::string& p : pictures)
        if (std::string block; FlacPicture(p, block)) blocks.push_back(std::move(block));
    std::string head;
    if (!Comments(meta, comments) || !FlacHead(source.Format(), comments, blocks, head)) {
        error = L"The tags are too large for FLAC.";
        return false;
    }
    return WriteFlac(source, std::move(head), to, error, cancel);
}

// cord::Encode builds the file beside `to` and moves it into place only when complete; it is then
// read back in full (its length and its own MD5 must hold, and its samples must hash the same as
// the source's), and removed again if it doesn't match.
static bool ExportCord(const std::wstring& from, const std::wstring& to, std::wstring& error, const std::atomic<bool>& cancel,
                unsigned threads) {
    error.clear();
    if (GetFileAttributesW(to.c_str()) != INVALID_FILE_ATTRIBUTES) {
        error = L"The destination already exists; move it first or choose another folder.";
        return false;
    }
    FileSource input(from);  // pin the source until verification ends
    auto source = OpenPcmReader(from, error);
    if (!input.Valid() || !source) { if (error.empty()) error = L"Couldn't read this file."; return false; }
    cord::EncodeOptions options;
    options.threads = std::max(1u, threads);
    options.background = true;
    options.meta = CordTagsFrom(from, options.pictures);
    if (!cord::Encode(*source, to, error, &cancel, options)) {
        if (cancel) error = L"Cancelled.";
        return false;
    }
    return VerifyCord(*source, to, error, cancel);
}

static bool ExportAlac(const std::wstring& from, const std::wstring& to, std::wstring& error, const std::atomic<bool>& cancel) {
    error.clear();
    if (cancel) { error = L"Cancelled."; return false; }
    FileSource input(from);
    auto source = OpenPcmReader(from, error);
    if (!input.Valid() || !source) { if (error.empty()) error = L"Couldn't read this file."; return false; }
    const PcmFormat f = source->Format();
    if (!cordinal::encode::AlacEncoder::Supports(f.rate, f.channels, f.bits, f.frames)) {
        error = L"ALAC supports 16-, 20-, 24- or 32-bit PCM, 1 to 8 channels, up to 384 kHz.";
        return false;
    }
    if (GetFileAttributesW(to.c_str()) != INVALID_FILE_ATTRIBUTES) {
        error = L"The destination already exists; move it first or choose another folder.";
        return false;
    }
    ExportTags tags;
    std::string unused;
    if (!Metadata(from, input, f, unused, &tags)) { error = L"The source's tags are damaged or unsupported."; return false; }
    const std::string metadata = Tags(tags, true, 0);
    if (metadata.empty() && (!tags.comments.empty() || !tags.pictures.empty())) {
        error = L"The tags are too large for M4A.";
        return false;
    }
    Output out(to);
    const std::string ftyp = Box("ftyp", std::string("M4A ") + Integer(0, 4) + "M4A mp42isom");
    const std::string mdatHeader = Integer(0, 4) + "mdat";
    const uint32_t mdatData = (uint32_t)(ftyp.size() + mdatHeader.size());
    error = L"Couldn't write the ALAC file. Check free space and folder permissions.";
    if (!out.Write(ftyp) || !out.Write(mdatHeader)) return false;

    constexpr uint32_t kBlock = cordinal::encode::AlacEncoder::kFrameLength;
    std::vector<int32_t> pcm((size_t)kBlock * f.channels);
    cordinal::encode::AlacEncoder encoder(f.rate, f.channels, f.bits);
    std::vector<uint32_t> sizes;
    std::string packet;
    uint64_t totalAudioBytes = 0;
    uint32_t lastFrames = 0;
    while (!cancel) {
        uint32_t n = 0;
        while (n < kBlock) {
            const size_t got = source->Read(pcm.data() + (size_t)n * f.channels, kBlock - n);
            if (!got) break;
            n += (uint32_t)got;
        }
        if (!n) break;
        encoder.EncodeFrame(pcm.data(), n, packet);
        if (packet.empty() || !out.Write(packet)) return false;
        sizes.push_back((uint32_t)packet.size());
        totalAudioBytes += packet.size();
        lastFrames = n;
        if (n < kBlock) break;
    }
    if (cancel) { error = L"Cancelled."; return false; }
    if (source->Damaged() || sizes.empty()) { error = L"The source audio is damaged. Nothing was exported."; return false; }
    const uint64_t mdatSize = totalAudioBytes + 8;
    if (mdatSize >= (1ull << 32)) {
        error = L"This file is too large for a 32-bit M4A box (4 GB limit).";
        return false;
    }
    const std::string moov = AlacMoov(encoder, f, sizes, lastFrames, mdatData, totalAudioBytes, metadata);
    if (!out.Write(moov)) return false;
    std::string prefix = ftyp + Integer(mdatSize, 4) + "mdat";
    if (!out.Finish(prefix)) return false;

    bool same = false;
    if (f.channels <= 2 && f.bits <= 24) {
        std::wstring readErr;
        if (auto back = OpenPcmReader(out.Path(), readErr)) {
            while (!cancel && back->Read(pcm.data(), kBlock)) {}
            const PcmFormat& b = back->Format();
            same = !cancel && !back->Damaged() && back->Digest() == source->Digest() &&
                   b.frames == f.frames && b.rate == f.rate && b.bits == f.bits && b.channels == f.channels;
        }
    } else if (auto back = OpenAlacDecoder(out.Path())) {
        std::vector<float> decoded(kBlock * 2);
        uint64_t gotFrames = 0;
        bool finite = true;
        while (!cancel) {
            const size_t got = back->Read(decoded.data(), kBlock);
            if (!got) break;
            gotFrames += got;
            for (size_t i = 0; i < got * 2; ++i) finite &= std::isfinite(decoded[i]);
        }
        same = !cancel && finite && !back->Failed() && back->Rate() == f.rate && gotFrames == f.frames;
    }
    if (same && !metadata.empty()) {
        FileSource check(out.Path());
        same = false;
        for (uint64_t at = 0; check.Size() - at >= 8;) {
            std::string atom;
            if (!check.Read(at, 8, atom)) break;
            const auto* p = (const uint8_t*)atom.data();
            const uint64_t n = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
            if (n < 8 || n > check.Size() - at) break;
            if (atom.substr(4) == "moov") {
                same = n <= (64u << 20) && check.Read(at, (size_t)n, atom) && atom.find(metadata) != atom.npos;
                break;
            }
            at += n;
        }
        check.Close();
    }
    if (!same || cancel) {
        error = cancel ? L"Cancelled." : L"The ALAC audio or tags didn't verify. Nothing was exported.";
        return false;
    }
    if (!out.Commit(to)) { error = L"Couldn't publish the ALAC file; existing files are never overwritten."; return false; }
    error.clear();
    return true;
}

static bool ExportTta(const std::wstring& from, const std::wstring& to, std::wstring& error, const std::atomic<bool>& cancel) {
    error.clear();
    if (cancel) { error = L"Cancelled."; return false; }
    FileSource input(from);
    auto source = OpenPcmReader(from, error);
    if (!input.Valid() || !source) { if (error.empty()) error = L"Couldn't read this file."; return false; }
    const PcmFormat f = source->Format();
    if (!cordinal::encode::TtaEncoder::Supports(f.rate, f.channels, f.bits, f.frames)) {
        error = L"TTA supports 8-, 16- or 24-bit PCM, 1 to 8 channels, up to 768 kHz.";
        return false;
    }
    if (GetFileAttributesW(to.c_str()) != INVALID_FILE_ATTRIBUTES) {
        error = L"The destination already exists; move it first or choose another folder.";
        return false;
    }
    ExportTags tags;
    std::string unused;
    if (!Metadata(from, input, f, unused, &tags)) { error = L"The source's tags are damaged or unsupported."; return false; }
    std::string apeTag;
    if (!BuildApeV2Tag(tags, 0, apeTag)) { error = L"The tags are too large for APEv2."; return false; }

    cordinal::encode::TtaEncoder encoder(f.rate, f.channels, f.bits, (uint32_t)f.frames);
    const std::string header = encoder.Header();
    const uint32_t frameCount = encoder.FrameCount();
    const uint32_t spf = encoder.SamplesPerFrame();
    std::string seekPlaceholder(size_t(frameCount) * 4 + 4, '\0');

    Output out(to);
    error = L"Couldn't write the TTA file. Check free space and folder permissions.";
    if (!out.Write(header) || !out.Write(seekPlaceholder)) return false;

    std::vector<int32_t> pcm((size_t)spf * f.channels);
    std::vector<uint32_t> sizes;
    sizes.reserve(frameCount);
    std::string frame;
    while (!cancel) {
        uint32_t n = 0;
        while (n < spf) {
            const size_t got = source->Read(pcm.data() + (size_t)n * f.channels, spf - n);
            if (!got) break;
            n += (uint32_t)got;
        }
        if (!n) break;
        encoder.EncodeFrame(pcm.data(), n, frame);
        if (frame.size() < 4 || !out.Write(frame)) return false;
        sizes.push_back((uint32_t)frame.size());
        if (n < spf) break;
    }
    if (cancel) { error = L"Cancelled."; return false; }
    if (source->Damaged() || sizes.size() != frameCount) {
        error = L"The source audio is damaged. Nothing was exported.";
        return false;
    }
    if (!apeTag.empty() && !out.Write(apeTag)) return false;
    const std::string prefix = header + encoder.SeekTable(sizes);
    if (!out.Finish(prefix)) return false;

    bool same = false;
    if (f.channels <= 2) {
        std::wstring readErr;
        if (auto back = OpenPcmReader(out.Path(), readErr)) {
            while (!cancel && back->Read(pcm.data(), std::min<size_t>(4096, spf))) {}
            const PcmFormat& b = back->Format();
            same = !cancel && !back->Damaged() && back->Digest() == source->Digest() &&
                   b.frames == f.frames && b.rate == f.rate && b.bits == f.bits && b.channels == f.channels;
        }
    } else if (auto back = OpenTtaDecoder(out.Path())) {
        std::vector<float> decoded(4096 * 2);
        uint64_t gotFrames = 0;
        bool finite = true;
        while (!cancel) {
            const size_t got = back->Read(decoded.data(), 4096);
            if (!got) break;
            gotFrames += got;
            for (size_t i = 0; i < got * 2; ++i) finite &= std::isfinite(decoded[i]);
        }
        same = !cancel && finite && !back->Failed() && back->Rate() == f.rate && gotFrames == f.frames;
    }
    if (same && !apeTag.empty()) {
        FileSource check(out.Path());
        std::string tail;
        same = check.Size() >= apeTag.size() && check.Read(check.Size() - apeTag.size(), apeTag.size(), tail) && tail == apeTag;
        check.Close();
    }
    if (!same || cancel) {
        error = cancel ? L"Cancelled." : L"The TTA audio or tags didn't verify. Nothing was exported.";
        return false;
    }
    if (!out.Commit(to)) { error = L"Couldn't publish the TTA file; existing files are never overwritten."; return false; }
    error.clear();
    return true;
}

static bool ExportWavPack(const std::wstring& from, const std::wstring& to, std::wstring& error, const std::atomic<bool>& cancel) {
    error.clear();
    if (cancel) { error = L"Cancelled."; return false; }
    FileSource input(from);
    auto source = OpenPcmReader(from, error);
    if (!input.Valid() || !source) { if (error.empty()) error = L"Couldn't read this file."; return false; }
    const PcmFormat f = source->Format();
    if (!cordinal::encode::WavPackEncoder::Supports(f.rate, f.channels, f.bits, f.frames)) {
        error = L"WavPack supports 8-, 16-, 24- or 32-bit PCM, 1 to 8 channels, up to 768 kHz.";
        return false;
    }
    if (GetFileAttributesW(to.c_str()) != INVALID_FILE_ATTRIBUTES) {
        error = L"The destination already exists; move it first or choose another folder.";
        return false;
    }
    ExportTags tags;
    std::string unused;
    if (!Metadata(from, input, f, unused, &tags)) { error = L"The source's tags are damaged or unsupported."; return false; }
    std::string apeTag;
    if (!BuildApeV2Tag(tags, 0, apeTag)) { error = L"The tags are too large for APEv2."; return false; }

    cordinal::encode::WavPackEncoder encoder(f.rate, f.channels, f.bits, f.frames);
    constexpr uint32_t kBlock = cordinal::encode::WavPackEncoder::kBlockFrames;
    Output out(to);
    error = L"Couldn't write the WavPack file. Check free space and folder permissions.";

    std::vector<int32_t> pcm((size_t)kBlock * f.channels);
    std::string block;
    uint64_t writtenFrames = 0;
    while (!cancel) {
        uint32_t n = 0;
        while (n < kBlock) {
            const size_t got = source->Read(pcm.data() + (size_t)n * f.channels, kBlock - n);
            if (!got) break;
            n += (uint32_t)got;
        }
        if (!n) break;
        encoder.EncodeBlock(pcm.data(), n, writtenFrames, block);
        if (block.empty() || !out.Write(block)) return false;
        writtenFrames += n;
        if (n < kBlock) break;
    }
    if (cancel) { error = L"Cancelled."; return false; }
    if (source->Damaged() || writtenFrames != f.frames) {
        error = L"The source audio is damaged. Nothing was exported.";
        return false;
    }
    if ((!apeTag.empty() && !out.Write(apeTag)) || !out.Close()) return false;

    bool same = false;
    if (f.channels <= 2 && f.bits <= 24) {
        std::wstring readErr;
        if (auto back = OpenPcmReader(out.Path(), readErr)) {
            while (!cancel && back->Read(pcm.data(), 4096)) {}
            const PcmFormat& b = back->Format();
            same = !cancel && !back->Damaged() && back->Digest() == source->Digest() &&
                   b.frames == f.frames && b.rate == f.rate && b.bits == f.bits && b.channels == f.channels;
        }
    } else if (auto back = OpenWavPackDecoder(out.Path())) {
        std::vector<float> decoded(4096 * 2);
        uint64_t gotFrames = 0;
        bool finite = true;
        while (!cancel) {
            const size_t got = back->Read(decoded.data(), 4096);
            if (!got) break;
            gotFrames += got;
            for (size_t i = 0; i < got * 2; ++i) finite &= std::isfinite(decoded[i]);
        }
        same = !cancel && finite && !back->Failed() && back->Rate() == f.rate && gotFrames == f.frames;
    }
    if (same && !apeTag.empty()) {
        FileSource check(out.Path());
        std::string tail;
        same = check.Size() >= apeTag.size() && check.Read(check.Size() - apeTag.size(), apeTag.size(), tail) && tail == apeTag;
        check.Close();
    }
    if (!same || cancel) {
        error = cancel ? L"Cancelled." : L"The WavPack audio or tags didn't verify. Nothing was exported.";
        return false;
    }
    if (!out.Commit(to)) { error = L"Couldn't publish the WavPack file; existing files are never overwritten."; return false; }
    error.clear();
    return true;
}

static bool ExportApe(const std::wstring& from, const std::wstring& to, std::wstring& error, const std::atomic<bool>& cancel) {
    error.clear();
    if (cancel) { error = L"Cancelled."; return false; }
    FileSource input(from);
    auto source = OpenPcmReader(from, error);
    if (!input.Valid() || !source) { if (error.empty()) error = L"Couldn't read this file."; return false; }
    const PcmFormat f = source->Format();
    if (!cordinal::encode::ApeEncoder::Supports(f.rate, f.channels, f.bits, f.frames)) {
        error = L"Monkey's Audio supports 8-, 16- or 24-bit mono or stereo PCM, up to 768 kHz.";
        return false;
    }
    if (GetFileAttributesW(to.c_str()) != INVALID_FILE_ATTRIBUTES) {
        error = L"The destination already exists; move it first or choose another folder.";
        return false;
    }
    ExportTags tags;
    std::string unused;
    if (!Metadata(from, input, f, unused, &tags)) { error = L"The source's tags are damaged or unsupported."; return false; }
    std::string apeTag;
    if (!BuildApeV2Tag(tags, 0, apeTag)) { error = L"The tags are too large for APEv2."; return false; }

    cordinal::encode::ApeEncoder encoder(f.rate, f.channels, f.bits, f.frames);
    const size_t prefixBytes = encoder.PrefixBytes();
    std::string placeholder(prefixBytes, '\0');
    Output out(to);
    error = L"Couldn't write the Monkey's Audio file. Check free space and folder permissions.";
    if (!out.Write(placeholder)) return false;

    constexpr uint32_t kBlock = cordinal::encode::ApeEncoder::kBlocksPerFrame;
    std::vector<int32_t> pcm((size_t)kBlock * f.channels);
    std::vector<uint32_t> offsets;
    offsets.reserve(encoder.FrameCount());
    std::string frame;
    uint64_t audioBytes = 0;
    while (!cancel) {
        uint32_t n = 0;
        while (n < kBlock) {
            const size_t got = source->Read(pcm.data() + (size_t)n * f.channels, kBlock - n);
            if (!got) break;
            n += (uint32_t)got;
        }
        if (!n) break;
        const uint64_t pos = prefixBytes + audioBytes;
        if (pos > UINT32_MAX) { error = L"This file is too large for an APE seek table (4 GB limit)."; return false; }
        offsets.push_back((uint32_t)pos);
        encoder.EncodeFrame(pcm.data(), n, frame);
        if (frame.empty() || !out.Write(frame)) return false;
        audioBytes += frame.size();
        if (n < kBlock) break;
    }
    if (cancel) { error = L"Cancelled."; return false; }
    if (source->Damaged() || offsets.size() != encoder.FrameCount()) {
        error = L"The source audio is damaged. Nothing was exported.";
        return false;
    }
    if (!apeTag.empty() && !out.Write(apeTag)) return false;
    const std::string header = encoder.Header(offsets, audioBytes);
    if (!out.Finish(header)) return false;

    bool same = false;
    std::wstring readErr;
    if (auto back = OpenPcmReader(out.Path(), readErr)) {
        while (!cancel && back->Read(pcm.data(), 4096)) {}
        const PcmFormat& b = back->Format();
        same = !cancel && !back->Damaged() && back->Digest() == source->Digest() &&
               b.frames == f.frames && b.rate == f.rate && b.bits == f.bits && b.channels == f.channels;
    }
    if (same && !apeTag.empty()) {
        FileSource check(out.Path());
        std::string tail;
        same = check.Size() >= apeTag.size() && check.Read(check.Size() - apeTag.size(), apeTag.size(), tail) && tail == apeTag;
        check.Close();
    }
    if (!same || cancel) {
        error = cancel ? L"Cancelled." : L"The Monkey's Audio output or tags didn't verify. Nothing was exported.";
        return false;
    }
    if (!out.Commit(to)) { error = L"Couldn't publish the Monkey's Audio file; existing files are never overwritten."; return false; }
    error.clear();
    return true;
}

bool ExportAudio(const std::wstring& from, const std::wstring& to, CordExport format, std::wstring& error,
                 const std::atomic<bool>& cancel, unsigned threads) {
    if (format == CordExport::Flac) return ExportFlac(from, to, error, cancel);
    if (format == CordExport::Alac) return ExportAlac(from, to, error, cancel);
    if (format == CordExport::Tta) return ExportTta(from, to, error, cancel);
    if (format == CordExport::WavPack) return ExportWavPack(from, to, error, cancel);
    if (format == CordExport::Ape) return ExportApe(from, to, error, cancel);
    if (format == CordExport::None) return ExportCord(from, to, error, cancel, threads);
    error.clear();
    if (format >= CordExport::Count) { error = L"Choose a format."; return false; }
    const bool wave = format == CordExport::Wav;
    const bool aiff = format == CordExport::Aiff;
    const bool pcmOut = wave || aiff;
    if (cancel) { error = L"Cancelled."; return false; }
    FileSource input(from);
    // Lossy copies don't need exact samples: lossless sources still verify exact integrity first,
    // while lossy sources open once here to read their native rate and let the encoder do the single
    // full-file decode (checking source integrity and reporting exact 48 kHz frames).
    auto source = OpenPcmReader(from, error);
    if (!input.Valid() || (!source && pcmOut)) { if (error.empty()) error = L"Couldn't read this file."; return false; }
    PcmFormat f;
    if (source) f = source->Format();
    else {
        auto decoder = OpenTrackDecoder(from, 48000, error);
        if (!decoder || !decoder->Rate()) { if (error.empty()) error = L"Couldn't decode this file."; return false; }
        f.rate = decoder->Rate();
    }
    double expected = source ? (double)f.frames / f.rate : 0.0;
    error.clear();
    if (GetFileAttributesW(to.c_str()) != INVALID_FILE_ATTRIBUTES) {
        error = L"The destination already exists; move it first or choose another folder.";
        return false;
    }
    ExportTags tags;
    std::string unused;
    if (!Metadata(from, input, f, unused, &tags)) { error = L"The source's tags are damaged or unsupported."; return false; }
    const bool aacLc = format == CordExport::Aac128 || format == CordExport::Aac192;
    const bool heAac = format == CordExport::HeAac64 || format == CordExport::HeAac48;
    const bool aac = aacLc || heAac;
    const bool webm = format == CordExport::Webm128 || format == CordExport::Webm192;
    const bool oggOpus = format == CordExport::Opus128 || format == CordExport::Opus192;
    const bool oggVorbis = format == CordExport::Vorbis128 || format == CordExport::Vorbis192;
    const bool oggAny = oggOpus || oggVorbis;
    const bool ac3 = format == CordExport::Ac3_192;
    const bool eac3 = format == CordExport::Eac3_192;
    const bool ac3Any = ac3 || eac3;
    const bool wma = format == CordExport::Wma128 || format == CordExport::Wma192;
    const bool mpc = format == CordExport::Mpc160 || format == CordExport::Mpc224;
    std::string metadata, webmTags, webmAttach, mpcTag;
    std::vector<std::string> oggComments, asfMeta;
    if (webm) {
        if (!WebmMetadata(tags, f.rate, webmTags, webmAttach)) {
            error = L"The tags are too large for this export format.";
            return false;
        }
    } else if (oggAny) {
        if (!OggComments(tags, f.rate, oggComments)) {
            error = L"The tags are too large for this export format.";
            return false;
        }
    } else if (wma) {
        if (!BuildAsfMetadata(tags, f.rate, asfMeta)) {
            error = L"The tags are too large for this export format.";
            return false;
        }
    } else if (mpc) {
        if (!BuildApeV2Tag(tags, f.rate, mpcTag)) {
            error = L"The tags are too large for this export format.";
            return false;
        }
    } else {
        metadata = Tags(tags, aac, pcmOut ? 0 : f.rate);
        if (metadata.empty() && (!tags.comments.empty() || !tags.pictures.empty())) {
            error = L"The tags are too large for this export format.";
            return false;
        }
    }
    if (source && f.frames > (UINT64_MAX - metadata.size() - 256) / (4 * f.channels)) {
        error = L"This file is too long to export.";
        return false;
    }
    std::string head;
    if (wave) head = WaveHeader(f, metadata);
    else if (aiff) {
        if (!AiffHeader(f, metadata, head)) {
            error = L"This file is too large for AIFF (4 GB limit).";
            return false;
        }
    } else if (!aac && !webm && !oggAny && !ac3Any && !wma && !mpc) head = metadata;
    Output out(to);
    std::vector<int32_t> pcm(4096 * std::max(1u, f.channels));
    error = L"Couldn't write the export. Check free space and folder permissions.";
    if (!out.Write(head)) return false;
    const unsigned bytes = (f.bits + 7) / 8;
    std::string block;
    while (source && !cancel) {
        const size_t n = source->Read(pcm.data(), 4096);
        if (!n) break;
        if (pcmOut) {
            block.clear();
            for (size_t i = 0; i < n * f.channels; ++i) {
                if (wave) {
                    const uint32_t value = ((uint32_t)pcm[i] << (bytes * 8 - f.bits)) + (bytes == 1 ? 128u : 0u);
                    cord::PutLe(block, value, bytes);
                } else {
                    const uint32_t value = (uint32_t)pcm[i] << (bytes * 8 - f.bits);
                    Be(block, value, bytes);
                }
            }
            if (!out.Write(block)) return false;
        }
    }
    if (cancel || (source && source->Damaged())) {
        error = cancel ? L"Cancelled." : L"The source audio is damaged. Nothing was exported.";
        return false;
    }
    error.clear();
    bool finished = false;
    uint64_t encodedFrames = 0;
    if (pcmOut) finished = (!((f.frames * f.channels * bytes) & 1) || out.Write(std::string_view("\0", 1))) && out.Close();
    else if (aacLc) {
        finished = out.Close() && EncodeM4a(from, out.Path(), kCordExports[(unsigned)format].kbps, cancel, error, metadata, &encodedFrames);
    } else if (heAac) {
        finished = out.Close() && EncodeHeAacM4a(from, out.Path(), kCordExports[(unsigned)format].kbps,
                                                 format == CordExport::HeAac48, cancel, error, metadata, &encodedFrames);
    } else if (webm) {
        finished = out.Close() && EncodeWebm(from, out.Path(), kCordExports[(unsigned)format].kbps, cancel, error, webmTags, webmAttach, &encodedFrames);
    } else if (oggOpus) {
        finished = out.Close() && EncodeOggOpus(from, out.Path(), kCordExports[(unsigned)format].kbps, cancel, error, oggComments, &encodedFrames);
    } else if (oggVorbis) {
        finished = out.Close() && EncodeOggVorbis(from, out.Path(), kCordExports[(unsigned)format].kbps, cancel, error, oggComments, &encodedFrames);
    } else if (ac3Any) {
        // Omit an empty 10-byte ID3 header on untagged raw AC-3 / E-AC-3 so files start at 0x0B77.
        head = metadata.size() > 10 ? metadata : std::string{};
        finished = out.Close() && EncodeAc3(from, out.Path(), kCordExports[(unsigned)format].kbps, eac3, cancel, error, head, &encodedFrames);
    } else if (wma) {
        finished = out.Close() && EncodeWma(from, out.Path(), kCordExports[(unsigned)format].kbps, cancel, error, asfMeta, &encodedFrames);
    } else if (mpc) {
        finished = out.Close() && EncodeMpc(from, out.Path(), kCordExports[(unsigned)format].kbps, cancel, error, mpcTag, &encodedFrames);
    } else {
        // A placeholder for the Info frame goes after the ID3 tag; it is written for real once the
        // frame count and the length are known.
        const unsigned kbps = kCordExports[(unsigned)format].kbps, frameBytes = kbps * 3;  // 144 * kbps / 48 kHz
        const size_t tagBytes = head.size();
        head.append(frameBytes, '\0');
        uint32_t audioFrames = 0;
        uint64_t audioBytes = 0;
        uint8_t first[4] = {};
        finished = out.Write(std::string(frameBytes, '\0')) &&
                   EncodeLossyAudio(from, kbps, true, cancel,
                                    [&](const char* p, size_t n) {
                                        if (!audioFrames++ && n >= 4) memcpy(first, p, 4);
                                        audioBytes += n;
                                        return out.Write({p, n});
                                    },
                                    encodedFrames, error, 0, ::aac::kMp3Latency);
        // A decoder keeps frames * 1152 - delay - padding samples after skipping delay + 529.
        const uint64_t padding = (uint64_t)audioFrames * 1152 - ::aac::kMp3Delay - encodedFrames;
        if (finished) {
            if (first[0] != 0xFF || padding < 529 || padding > 4095 || frameBytes + audioBytes > UINT32_MAX) {
                error = L"The MP3 encoder's output couldn't be described for gapless playback.";
                finished = false;
            } else {
                head.replace(tagBytes, frameBytes, Mp3InfoFrame(first, frameBytes, audioFrames,
                                                                 (uint32_t)(frameBytes + audioBytes),
                                                                 kbps, ::aac::kMp3Delay, (unsigned)padding));
                finished = out.Finish(head);
            }
        }
    }
    if (!source) expected = (double)encodedFrames / 48000.0;
    if (!finished) {
        if (error.empty()) error = L"Couldn't finish writing the export. Check free space and folder permissions.";
        return false;
    }
    bool same = false;
    if (pcmOut) {
        if (auto back = OpenPcmExact(out.Path())) {
            while (!cancel && back->Read(pcm.data(), 4096)) {}
            const PcmFormat& b = back->Format();
            same = !back->Damaged() && back->Digest() == source->Digest() && b.frames == f.frames &&
                   b.rate == f.rate && b.bits == f.bits && b.channels == f.channels &&
                   (aiff || b.channelMask == f.channelMask);
        }
    } else if (auto back = OpenDecoder(out.Path(), 48000, error)) {
        std::vector<float> decoded(4096 * 2);
        uint64_t frames = 0;
        bool finite = true;
        while (!cancel) {
            const size_t n = back->Read(decoded.data(), 4096);
            if (!n) break;
            frames += n;
            for (size_t i = 0; i < n * 2; ++i) finite &= std::isfinite(decoded[i]);
        }
        const double duration = (double)frames / back->Rate();
        const bool lenOk = ac3Any ? (duration >= expected && duration <= expected + 2048.0 / 48000.0)
                         : wma    ? (duration >= expected && duration <= expected + 4096.0 / 48000.0)
                                  : (std::fabs(duration - expected) <= 1.0 / 48000);
        same = finite && frames && !back->Failed() && back->Rate() == 48000 && lenOk;
    }
    FileSource check(out.Path());
    if (aac && same && !metadata.empty()) {
        same = false;
        // The M4A writer puts all export items together in moov's ilst, ahead of iTunSMPB.
        for (uint64_t at = 0; check.Size() - at >= 8;) {
            std::string atom;
            if (!check.Read(at, 8, atom)) break;
            const auto* p = (const uint8_t*)atom.data();
            const uint64_t n = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
            if (n < 8 || n > check.Size() - at) break;
            if (atom.substr(4) == "moov") {
                same = n <= (64u << 20) && check.Read(at, (size_t)n, atom) && atom.find(metadata) != atom.npos;
                break;
            }
            at += n;
        }
    } else if (webm && same && (!webmTags.empty() || !webmAttach.empty())) {
        const size_t headerScan = (size_t)std::min<uint64_t>(check.Size(), webmTags.size() + webmAttach.size() + 4096);
        std::string chunk;
        same = check.Read(0, headerScan, chunk) &&
               (webmTags.empty() || chunk.find(webmTags) != chunk.npos) &&
               (webmAttach.empty() || chunk.find(webmAttach) != chunk.npos);
    } else if (oggAny && same && !oggComments.empty()) {
        std::string pkt1;
        const std::string_view magic = oggOpus ? std::string_view("OpusTags", 8) : std::string_view("\x03vorbis", 7);
        same = ReadOggPacket1(check, pkt1) && pkt1.starts_with(magic);
        for (const auto& c : oggComments) {
            if (!same) break;
            same = pkt1.find(c) != pkt1.npos;
        }
    } else if (wma && same && !asfMeta.empty()) {
        size_t totalMeta = 0;
        for (const auto& obj : asfMeta) totalMeta += obj.size();
        std::string hdr;
        same = check.Read(0, (size_t)std::min<uint64_t>(check.Size(), totalMeta + 1024), hdr);
        for (const auto& obj : asfMeta) {
            if (!same) break;
            same = hdr.find(obj) != hdr.npos;
        }
    } else if (mpc && same && !mpcTag.empty()) {
        std::string tail;
        same = check.Size() >= mpcTag.size() && check.Read(check.Size() - mpcTag.size(), mpcTag.size(), tail) && tail == mpcTag;
    } else {
        for (size_t at = 0; same && at < head.size();) {
            const size_t n = std::min<size_t>(65536, head.size() - at);
            same = check.Read(at, n, block) && block == std::string_view(head).substr(at, n);
            at += n;
        }
    }
    check.Close();
    if (!same || cancel) {
        error = cancel ? L"Cancelled." : L"The exported audio or tags didn't verify. Nothing was exported.";
        return false;
    }
    if (!out.Commit(to)) { error = L"Couldn't publish the export; existing files are never overwritten."; return false; }
    error.clear();
    return true;
}
