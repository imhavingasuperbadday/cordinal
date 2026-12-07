// Tag checks of the self test (see selftest.cpp): tag reading, ReplayGain tags, chapters and
// lyrics, Steam soundtracks, crash dumps and ListenBrainz.
#include "selftest_common.h"
#include "chapters_user.h"
#include "lyrics.h"
#include "tag_parse.h"
#include "tag_values.h"

#include "tests/tag_suggest_checks.h"

// The tag editor's completion values, shared with the Linux core test (tag_suggest_checks.h).
void TestTagSuggestions() {
    for (const auto& group : tag_suggest_checks::All()) {
        std::wstring detail;
        for (const auto& failure : group.failures) {
            if (!detail.empty()) detail += L" | ";
            detail += FromUtf8(failure);
        }
        const std::wstring name = FromUtf8(group.name);
        Check(group.Passed(), L"%ls%ls", name.c_str(), detail.empty() ? L"" : (L": " + detail).c_str());
    }
}

// Reads tags from every media fixture and checks codec, duration (~8 s), rate, channels and the
// standard title/artist/album/track tags (WAV and Opus carry no tags by design).
void TestTags(const std::wstring& dir) {
    std::vector<std::wstring> files;
    if (!Ready(CollectAudioFiles(dir, files) && !files.empty(), L"the media fixtures can be enumerated"))
        return;
    std::wstring bad;
    for (auto& f : files) {
        TagData t;
        bool ok = ReadTags(f, t);
        std::wstring ext = ExtOf(f);
        bool tagged = ext != L"wav" && ext != L"opus";
        bool good = ok && std::fabs(t.duration - 8.0) < 0.15 && t.sampleRate >= 44100 && t.channels == 2 &&
                    (!tagged || (t.title == "Sine \xC3\x9Cn\xC3\xAF" "code" && t.artist == "Test Artist" &&
                                 t.album == "Test Album" && t.track == 7));
        if (!good) bad += std::wstring(L" ") + FileNameOf(f) + L"(codec=" + CodecName(t.codec) + L" dur=" +
                            std::to_wstring(t.duration) + L")";
    }
    Check(bad.empty(), L"TAGS all %zu media files read their codec, duration, rate, channels and tags%ls", files.size(),
          bad.c_str());

    // Video containers with an audio stream must report their audio codec (e.g. AAC), not H.264.
    {
        auto box = [](const char type[4], const std::string& body) {
            uint32_t sz = (uint32_t)(8 + body.size());
            std::string b(8, '\0');
            b[0] = (char)(sz >> 24); b[1] = (char)(sz >> 16); b[2] = (char)(sz >> 8); b[3] = (char)sz;
            memcpy(&b[4], type, 4);
            return b + body;
        };
        auto trak = [&](const char hdlr[4], const char fmt[4]) {
            std::string h(16, '\0');
            memcpy(&h[8], hdlr, 4);
            std::string entry(40, '\0');
            entry[3] = 40;
            memcpy(&entry[4], fmt, 4);
            entry[25] = 2;             // channels = 2
            entry[32] = '\xBB'; entry[33] = '\x80'; entry[34] = 0; entry[35] = 0;  // 48000 Hz
            std::string stsd(8, '\0');
            stsd[7] = 1;
            stsd += entry;
            std::string mdhd(24, '\0');
            mdhd[14] = 0x03; mdhd[15] = '\xE8';  // scale 1000
            mdhd[18] = 0x13; mdhd[19] = '\x88';  // duration 5000 (5s)
            return box("trak", box("mdia", box("mdhd", mdhd) + box("hdlr", h) + box("minf", box("stbl", box("stsd", stsd)))));
        };
        std::string ftyp = box("ftyp", std::string("isom\0\0\0\0isom", 12));
        std::string avMp4 = ftyp + box("moov", trak("vide", "avc1") + trak("soun", "mp4a"));
        std::string voMp4 = ftyp + box("moov", trak("vide", "avc1"));
        const std::wstring avPath = dir + L"\\..\\scratch-av.mp4";
        const std::wstring voPath = dir + L"\\..\\scratch-vo.mp4";
        TagData avTag, voTag;
        bool avOk = WriteTestBytes(avPath, avMp4) && ReadTags(avPath, avTag);
        bool voOk = WriteTestBytes(voPath, voMp4) && ReadTags(voPath, voTag);
        DeleteFileW(avPath.c_str());
        DeleteFileW(voPath.c_str());
        Check(avOk && avTag.video && avTag.codec == Codec::AAC && avTag.sampleRate == 48000 &&
                  voOk && voTag.video && voTag.codec == Codec::H264,
              L"TAGS MP4 with H.264 video + AAC audio reports AAC (got %ls); video-only still reports H.264 (got %ls)",
              CodecName(avTag.codec), CodecName(voTag.codec));
    }

    // Offline tag splitter (tag_parse.h) and user-pasted mix chapters (chapters_user.h).
    {
#ifndef CORDINAL_NO_LIBEXTRAS
        Library lib;
        TrackId a = lib.Add(L"C:\\music\\David Bowie - Heroes - 2017 Remaster.mp3");
        lib[a].title = lib.Intern("David Bowie - Heroes - 2017 Remaster");
        TrackId b = lib.Add(L"C:\\music\\02. Artist \xE2\x80\x93 Song (2024).flac");
        lib[b].title = lib.Intern("Artist \xE2\x80\x93 Song (2024)");
        lib[b].artist = lib.Intern("Existing Artist");
        TagEdit e1, e2, e3;
        std::wstring s1, s2, s3;
        bool ok1 = tagparse::MatchPattern(L"David Bowie - Heroes - 2017 Remaster", L"%artist% - %title%", lib, a, false, e1, s1) &&
                   e1.artist == "David Bowie" && e1.title == "Heroes - 2017 Remaster";
        bool ok2 = tagparse::MatchPattern(L"Artist \x2013 Song (2024)", L"%artist% - %title% (%year%)", lib, b, false, e2, s2) &&
                   !e2.artist.has_value() && e2.title == "Song" && e2.date == "2024";
        bool ok3 = tagparse::MatchPattern(L"Artist \x2013 Song (2024)", L"%artist% - %title% (%year%)", lib, b, true, e3, s3) &&
                   e3.artist == "Artist" && e3.title == "Song" && e3.date == "2024";
        Check(ok1 && ok2 && ok3, L"tag_parse: splits Artist - Title, respects overwrite flag, and handles en-dashes");
#endif

        auto ch = userchapters::ParseTracklist(L"0:00 Intro\n4:12 - Boss Theme\n1:23:45 [Finale]\nOutro 2:00:00\n9:00:00 Too Late", 7500.0);
        auto round = userchapters::Decode(userchapters::Encode(ch));
        Check(ch.size() == 4 && round.size() == 4 &&
                  ch[0].start == 0.0 && ch[0].title == "Intro" &&
                  ch[1].start == 252.0 && ch[1].title == "Boss Theme" &&
                  ch[2].start == 5025.0 && ch[2].title == "Finale" &&
                  ch[3].start == 7200.0 && ch[3].title == "Outro" &&
                  round[2].title == "Finale" && std::fabs(round[2].start - 5025.0) < 0.01,
              L"chapters_user: parses tracklist timestamps, clamps past duration, and round-trips INI encoding");
    }
}

// The tags2/ "full" fixtures: composer, comment, grouping, label, track/disc totals, BPM,
// compilation and lyrics, across FLAC, MP3, M4A and Ogg (M4A has no label, MP3 no USLT lyrics).
void TestExtendedTags(const std::wstring& dir) {
    std::wstring bad;
    for (const wchar_t* name : {L"full.flac", L"full.mp3", L"full.m4a", L"full.ogg"}) {
        TagData t;
        std::string lyrics;
        bool tagsOk = ReadTags(dir + L"\\" + name, t);
        bool lyricsOk = ReadLyrics(dir + L"\\" + name, lyrics);
        // M4A doesn't have standard label support in ffmpeg; MP3 doesn't support USLT via ffmpeg metadata
        bool isM4a = (std::wstring(name) == L"full.m4a");
        bool isMp3 = (std::wstring(name) == L"full.mp3");
        bool good = tagsOk && t.composer == "Test Composer" && t.comment == "Test Comment" &&
                    t.grouping == "Test Group" && (isM4a || t.label == "Test Label") &&
                    t.track == 3 && t.trackTotal == 12 &&
                    t.disc == 2 && t.discTotal == 3 &&
                    t.bpm == 128 && t.compilation && (isMp3 || (lyricsOk && lyrics == "La la la"));
        if (!good) bad += std::wstring(L" ") + name;
    }
    Check(bad.empty(), L"EXT TAGS  composer, comment, grouping, label, track/disc totals, BPM, compilation and lyrics in FLAC, MP3, M4A and Ogg%ls",
          bad.c_str());

    // Multi-value splitting and exception list.
    testlog::Cases mv;
    mv.Add(SplitTagValues("AC/DC", TagFieldKind::Artist) == std::vector<std::string>{"AC/DC"}, L"AC/DC preserved");
    mv.Add(SplitTagValues("Earth, Wind & Fire", TagFieldKind::Artist) == std::vector<std::string>{"Earth, Wind & Fire"},
           L"Earth, Wind & Fire preserved");
    mv.Add(SplitTagValues("Simon & Garfunkel", TagFieldKind::Artist) == std::vector<std::string>{"Simon & Garfunkel"},
           L"Simon & Garfunkel preserved");
    mv.Add(SplitTagValues("Daft Punk feat. Pharrell Williams", TagFieldKind::Artist) ==
               std::vector<std::string>{"Daft Punk", "Pharrell Williams"},
           L"feat. split");
    mv.Add(SplitTagValues("Daft Punk (feat. Pharrell Williams & Nile Rodgers)", TagFieldKind::Artist) ==
               std::vector<std::string>{"Daft Punk", "Pharrell Williams", "Nile Rodgers"},
           L"(feat. A & B) split");
    mv.Add(SplitTagValues("Daft Punk feat. Simon & Garfunkel", TagFieldKind::Artist) ==
               std::vector<std::string>{"Daft Punk", "Simon & Garfunkel"},
           L"feat. exception preserved");
    mv.Add(SplitTagValues("Artist A / Artist B", TagFieldKind::Artist) ==
               std::vector<std::string>{"Artist A", "Artist B"},
           L"slash split");
    mv.Add(SplitTagValues("Rock, Electronic / Ambient; Jazz", TagFieldKind::Genre) ==
               std::vector<std::string>{"Rock", "Electronic", "Ambient", "Jazz"},
           L"multi-genre split");
    Check(mv.Passed(), L"multi-value splitting respects band exceptions and delimiters%ls", mv.failed.c_str());

    // ID3v2.4 NUL-separated values, TIPL/TMCL credits, and GRP1/MVNM/MVIN work/movement.
    auto syncsafe = [](uint32_t v) {
        std::string b(4, '\0');
        b[0] = (char)((v >> 21) & 0x7F);
        b[1] = (char)((v >> 14) & 0x7F);
        b[2] = (char)((v >> 7) & 0x7F);
        b[3] = (char)(v & 0x7F);
        return b;
    };
    auto id3Frame = [&](const char* id, const std::string& body) {
        return std::string(id, 4) + syncsafe((uint32_t)body.size()) + std::string("\0\0", 2) + body;
    };
    std::string frames;
    frames += id3Frame("TPE1", std::string("\x03", 1) + "Daft Punk" + '\0' + "Pharrell Williams");
    frames += id3Frame("TCON", std::string("\x03", 1) + "Electronic" + '\0' + "Funk");
    frames += id3Frame("GRP1", std::string("\x03", 1) + "Symphony No. 5");
    frames += id3Frame("MVNM", std::string("\x03", 1) + "I. Allegro con brio");
    frames += id3Frame("MVIN", std::string("\x03", 1) + "1/4");
    frames += id3Frame("TIPL", std::string("\x03", 1) + "producer" + '\0' + "Pharrell Williams");
    frames += id3Frame("TMCL", std::string("\x03", 1) + "guitar" + '\0' + "Nile Rodgers");
    std::string mp3 = std::string("ID3\x04\x00\x00", 6) + syncsafe((uint32_t)frames.size()) + frames;
    mp3 += std::string("\xFF\xFB\x90\x00", 4) + std::string(413, '\0');
    const std::wstring id3Path = dir + L"\\..\\scratch-mv.mp3";
    if (WriteTestBytes(id3Path, mp3)) {
        TagData td;
        bool ok = ReadTags(id3Path, td);
        DeleteFileW(id3Path.c_str());
        bool hasProd = false, hasGuitar = false;
        for (const auto& c : td.credits) {
            if (c.role == "Producer" && c.name == "Pharrell Williams") hasProd = true;
            if (c.role == "Guitar" && c.name == "Nile Rodgers") hasGuitar = true;
        }
        Check(ok && td.artist == "Daft Punk; Pharrell Williams" && td.genre == "Electronic; Funk" &&
                  td.work == "Symphony No. 5" && td.movement == "I. Allegro con brio" &&
                  td.movementNo == 1 && td.movementTotal == 4 && hasProd && hasGuitar,
              L"ID3v2.4 multi-value frames, TIPL/TMCL credits, and work/movement tags");
    }

    // Vorbis comments: multi-value ARTIST/GENRE, WORK/MOVEMENT, and PRODUCER/PERFORMER credits.
    auto le32 = [](uint32_t v) {
        std::string b(4, '\0');
        for (int i = 0; i < 4; ++i, v >>= 8) b[i] = (char)(v & 0xFF);
        return b;
    };
    auto vcEntry = [&](std::string_view s) { return le32((uint32_t)s.size()) + std::string(s); };
    std::string vc = vcEntry("test") + le32(8);
    vc += vcEntry("ARTIST=Ludwig van Beethoven");
    vc += vcEntry("ARTIST=Berliner Philharmoniker");
    vc += vcEntry("GENRE=Classical");
    vc += vcEntry("GENRE=Symphony");
    vc += vcEntry("WORK=Symphony No. 9");
    vc += vcEntry("MOVEMENTNAME=IV. Finale");
    vc += vcEntry("MOVEMENTNUMBER=4/4");
    vc += vcEntry("PERFORMER=Herbert von Karajan (conductor)");
    std::string flac = "fLaC";
    // STREAMINFO (type 0, 34 bytes)
    std::string si(34, '\0');
    si[10] = 0x0A; si[11] = '\xC4'; si[12] = 0x42;  // 44100 Hz, 2ch, 16-bit
    flac += std::string("\x00\x00\x00\x22", 4) + si;
    // VORBIS_COMMENT (type 4 + last block 0x84)
    flac += std::string(1, '\x84') + std::string(1, (char)((vc.size() >> 16) & 255)) +
            std::string(1, (char)((vc.size() >> 8) & 255)) + std::string(1, (char)(vc.size() & 255)) + vc;
    const std::wstring flacPath = dir + L"\\..\\scratch-mv.flac";
    if (WriteTestBytes(flacPath, flac)) {
        TagData td;
        bool ok = ReadTags(flacPath, td);
        DeleteFileW(flacPath.c_str());
        bool hasPerf = false;
        for (const auto& c : td.credits)
            if (c.role == "Performer (conductor)" && c.name == "Herbert von Karajan") hasPerf = true;
        Check(ok && td.artist == "Ludwig van Beethoven; Berliner Philharmoniker" &&
                  td.genre == "Classical; Symphony" && td.work == "Symphony No. 9" &&
                  td.movement == "IV. Finale" && td.movementNo == 4 && td.movementTotal == 4 && hasPerf,
              L"Vorbis multi-value comments, credits, and work/movement tags");
    }
}

namespace {

std::string Be32(uint32_t v) {
    std::string b(4, '\0');
    for (int i = 3; i >= 0; --i, v >>= 8) b[i] = (char)(v & 255);
    return b;
}

std::string Mp4Box(const char* type, const std::string& body) {
    std::string box = Be32((uint32_t)(8 + body.size()));
    box.append(type, 4);
    box += body;
    return box;
}

std::string Mp4Data(uint32_t kind, const std::string& payload) {
    return Mp4Box("data", Be32(kind) + std::string(4, '\0') + payload);
}

std::string Mp4Item(const char* type, uint32_t kind, const std::string& payload) {
    return Mp4Box(type, Mp4Data(kind, payload));
}

std::string Utf16Be(std::wstring_view text) {
    std::string out;
    for (wchar_t c : text) {
        out += (char)((uint16_t)c >> 8);
        out += (char)((uint16_t)c & 255);
    }
    return out;
}

std::string Mp4Key(const char* key) {
    std::string name(key);
    return Be32((uint32_t)(8 + name.size())) + "mdta" + name;
}

}  // namespace

// Every container signature, cut off anywhere inside the first 12 bytes the reader probes. A 4-byte
// "RIFF" or "FORM" once threw std::out_of_range from a form-type comparison, which ended the
// player during a library scan.
void TestShortTagHeaders(const std::wstring& scratch) {
    testlog::Cases shortFiles;
    const std::wstring path = scratch + L"\\short-header.mp3";
    static const std::string_view kMagics[] = {
        {"", 0}, {"RIFF", 4}, {"RF64", 4}, {"BW64", 4}, {"FORM", 4}, {"FORM\0\0\0\0AIFF", 12}, {"FORM\0\0\0\0" "8SVX", 12},
        {"OggS", 4}, {"fLaC", 4}, {"caff", 4}, {".snd", 4}, {"dns.", 4}, {"DSD ", 4}, {"FRM8", 4},
        {"MPCK", 4}, {"MP+\x07", 4}, {"ID3\x04", 4}, {"\x1A\x45\xDF\xA3", 4}, {"Creative Voice File\x1A", 20},
        {"\0\0\0\0ftyp", 8},
    };
    for (std::string_view magic : kMagics) {
        for (size_t size = 0; size < std::max<size_t>(magic.size() + 1, 12); ++size) {
            std::string bytes(magic.substr(0, size));
            bytes.resize(size, '\0');
            if (!Ready(WriteTestBytes(path, bytes), L"the short media header is prepared")) return;
            TagData tags;
            std::string image, lyrics;
            std::vector<Chapter> chapters;
            int64_t loopStart = 0, loopEnd = 0;
            bool tagsOk = ReadTags(path, tags);
            bool artOk = ReadEmbeddedArt(path, image);
            bool lyricsOk = ReadLyrics(path, lyrics);
            bool chaptersOk = ReadChapters(path, chapters);
            bool loopsOk = ReadLoopPoints(path, loopStart, loopEnd);
            std::wstring name(magic.begin(), magic.begin() + std::min<size_t>(magic.size(), 4));
            for (wchar_t& c : name) if (c < 32 || c > 126) c = L'.';
            shortFiles.Add(!tagsOk && !artOk && !lyricsOk && !chaptersOk && !loopsOk,
                           L"\"" + name + L"\" in " + std::to_wstring(size) + L" bytes");
        }
    }
    Check(shortFiles.Passed(), L"short media headers fail safely for tags, covers, lyrics, chapters and loops%ls",
          shortFiles.failed.c_str());

    // Matroska stores the duration and the sampling frequency as floats. A damaged file's may be NaN,
    // infinite or out of range, which converted to the sample rate was undefined (found by fuzz-tags)
    // and as the duration reached the library. Each reads as unknown instead.
    auto element = [](std::string_view id, const std::string& body) {
        return std::string(id) + (char)(0x80 | body.size()) + body;  // a one-byte size: bodies stay short
    };
    auto float8 = [](double value) {
        uint64_t bits;
        memcpy(&bits, &value, 8);
        std::string out;
        for (int i = 7; i >= 0; --i) out += (char)(bits >> 8 * i);
        return out;
    };
    testlog::Cases badFloats;
    const std::wstring mka = scratch + L"\\bad-float.mka";
    const double kDamaged[] = {std::nan(""), HUGE_VAL, -HUGE_VAL, -1.0, 1e20};
    for (double value : kDamaged) {
        const std::string info = element("\x15\x49\xA9\x66", element("\x44\x89", float8(value)));
        const std::string audio = element("\xE1", element("\xB5", float8(value)) + element("\x9F", "\x02"));
        const std::string tracks = element("\x16\x54\xAE\x6B", element("\xAE", element("\x83", "\x02") + audio));
        const std::string file = element("\x1A\x45\xDF\xA3", "") + element("\x18\x53\x80\x67", info + tracks);
        if (!Ready(WriteTestBytes(mka, file), L"the Matroska file with a damaged float is prepared")) return;
        TagData tags;
        const bool ok = ReadTags(mka, tags);
        // 1e20 is out of the rate's range, but as a duration only absurd: it stays, finite.
        const bool durationOk = std::isfinite(value) && value > 0 ? std::isfinite(tags.duration) : tags.duration == 0;
        badFloats.Add(ok && tags.sampleRate == 0 && tags.channels == 2 && durationOk,
                      std::to_wstring(value) + L": rate " + std::to_wstring(tags.sampleRate) + L", duration " +
                          std::to_wstring(tags.duration));
    }
    // AIFF's rate is an 80-bit float: the largest exponent is infinity, and 2^40 is out of range.
    const std::wstring aiff = scratch + L"\\bad-rate.aiff";
    for (uint16_t exponent : {(uint16_t)0x7FFF, (uint16_t)(16383 + 40)}) {
        std::string comm("\0\x02\0\0\0\x10\0\x10", 8);  // two channels, 16 frames, 16 bits
        comm += (char)(exponent >> 8);
        comm += (char)exponent;
        comm += std::string("\x80\0\0\0\0\0\0\0", 8);
        const std::string file = std::string("FORM\0\0\0\x1E" "AIFFCOMM\0\0\0\x12", 16) + comm;
        if (!Ready(WriteTestBytes(aiff, file), L"the AIFF file with a damaged rate is prepared")) return;
        TagData tags;
        ReadTags(aiff, tags);  // a file with no sound data may count as unreadable; only the rate matters
        badFloats.Add(tags.sampleRate == 0 && tags.duration == 0,
                      L"AIFF exponent " + std::to_wstring(exponent) + L": rate " + std::to_wstring(tags.sampleRate));
    }
    // An MP4 movie lasting one 4294967295th of a second: its bitrate over the file would be beyond
    // uint32_t (found by fuzz-aac), so it reads as unknown.
    {
        auto box = [](std::string_view type, const std::string& body) {
            const uint32_t size = (uint32_t)(8 + body.size());
            std::string out{(char)(size >> 24), (char)(size >> 16), (char)(size >> 8), (char)size};
            return out + std::string(type) + body;
        };
        std::string mvhd(100, '\0');
        mvhd[12] = mvhd[13] = mvhd[14] = mvhd[15] = '\xFF';  // timescale 4294967295
        mvhd[19] = 1;                                            // duration 1
        const std::wstring mp4 = scratch + L"\\tiny-duration.m4a";
        const std::string file = box("ftyp", std::string("M4A \0\0\0\0", 8)) + box("moov", box("mvhd", mvhd));
        if (!Ready(WriteTestBytes(mp4, file), L"the MP4 file with a tiny duration is prepared")) return;
        TagData tags;
        const bool ok = ReadTags(mp4, tags);
        badFloats.Add(ok && tags.duration > 0 && tags.bitrate == 0,
                      L"MP4 of " + std::to_wstring(tags.duration) + L" s: " + std::to_wstring(tags.bitrate) + L" kbps");
    }
    // A WAV whose INFO list has an entry claiming nearly 4 GiB: the entry's step wrapped to zero and the
    // reader looped for ever (found by fuzz-tags). The entry before it still reads.
    {
        auto le32 = [](uint32_t v) { return std::string{(char)v, (char)(v >> 8), (char)(v >> 16), (char)(v >> 24)}; };
        const std::string fmt = std::string("fmt ", 4) + le32(16) + std::string("\x01\0\x02\0", 4) + le32(44100) +
                                le32(176400) + std::string("\x04\0\x10\0", 4);
        const std::string info = std::string("INFOINAM", 8) + le32(6) + std::string("Title\0", 6) + "IART" + le32(0xFFFFFFF7) + "Seed";
        const std::string list = "LIST" + le32((uint32_t)info.size()) + info;
        const std::string data = "data" + le32(4) + std::string(4, '\0');
        const std::string body = "WAVE" + fmt + list + data;
        const std::string file = "RIFF" + le32((uint32_t)body.size()) + body;
        const std::wstring wav = scratch + L"\\huge-info.wav";
        if (!Ready(WriteTestBytes(wav, file), L"the WAV file with an oversized INFO entry is prepared")) return;
        TagData tags;
        const bool ok = ReadTags(wav, tags);
        badFloats.Add(ok && tags.title == "Title" && tags.artist.empty() && tags.sampleRate == 44100,
                      L"WAV INFO entry of 4294967287 bytes: title " + std::to_wstring(tags.title.size()) + L" bytes");
    }
    Check(badFloats.Passed(), L"a Matroska duration, a Matroska or AIFF sample rate or a bitrate that is NaN, infinite or out of range reads as unknown%ls",
          badFloats.failed.c_str());
}

// MP4 text atoms say whether they are UTF-8 (1), UTF-16BE (2) or implicit; mdta metadata refers
// to fields by key index. A file cut off after ftyp is not a successful read with empty tags.
void TestMp4Metadata(const std::wstring& scratch) {
    std::string ftyp = Mp4Box("ftyp", std::string("M4A \0\0\0\0M4A mp42isom", 20));
    std::string ilst = Mp4Box("ilst", Mp4Item("\xA9nam", 2, Utf16Be(L"\u00DCnicode \u2713")) +
                                       Mp4Item("\xA9" "ART", 2, Utf16Be(L"Art\u00EDst")));
    std::string moov = Mp4Box("moov", Mp4Box("udta", Mp4Box("meta", std::string(4, '\0') + ilst)));
    const std::wstring utf16 = scratch + L"\\mp4-utf16.mp4";
    Ready(WriteTestBytes(utf16, ftyp + moov), L"the UTF-16 MP4 fixture is prepared");
    TagData t;
    bool utf16Ok = ReadTags(utf16, t);
    testlog::Batch batch;
    batch.Next(L"MP4 text atoms decode in their stated encoding, mdta metadata resolves its numeric keys, and a "
               L"truncated file is unreadable rather than empty tags");
    Check(utf16Ok && t.title == "\xC3\x9Cnicode \xE2\x9C\x93" && t.artist == "Art\xC3\xADst",
          L"MP4 UTF-16BE text atoms decode to the title and artist the file names");

    const char* keyTitle = "com.apple.quicktime.title";
    const char* keyArtist = "com.apple.quicktime.artist";
    std::string keys = Mp4Box("keys", std::string(4, '\0') + Be32(2) + Mp4Key(keyTitle) + Mp4Key(keyArtist));
    std::string numeric = Mp4Box("ilst", Mp4Item("\0\0\0\1", 1, "QuickTime title") +
                                          Mp4Item("\0\0\0\2", 1, "QuickTime artist"));
    std::string mdta = Mp4Box("moov", Mp4Box("udta", Mp4Box("meta", std::string(4, '\0') + keys + numeric)));
    const std::wstring quicktime = scratch + L"\\mp4-mdta.mp4";
    Ready(WriteTestBytes(quicktime, ftyp + mdta), L"the mdta MP4 fixture is prepared");
    TagData q;
    bool mdtaOk = ReadTags(quicktime, q);
    Check(mdtaOk && q.title == "QuickTime title" && q.artist == "QuickTime artist",
          L"MP4 mdta metadata resolves its numeric keys to title and artist");

    const std::wstring truncated = scratch + L"\\mp4-truncated.mp4";
    Ready(WriteTestBytes(truncated, ftyp), L"the truncated MP4 fixture is prepared");
    TagData cut;
    Check(!ReadTags(truncated, cut), L"a truncated MP4 is reported as unreadable, not as empty tags");
}

// An ID3v2 tag of up to 64 KiB is read whole and parsed in memory; a larger one (a big APIC) is streamed
// frame by frame. Both must give the same text, the cover byte for byte, and the MPEG stream after them.
void TestId3ReadPaths(const std::wstring& scratch) {
    auto frame = [](const char* id, const std::string& body) {  // an ID3v2.3 frame: id, size, two flag bytes
        return std::string(id, 4) + Be32((uint32_t)body.size()) + std::string(2, '\0') + body;
    };
    // MPEG-1 Layer III frames (128 kb/s, 44.1 kHz, 417 bytes each): each one's sync confirms the one before.
    std::string audio;
    for (int i = 0; i < 3; ++i) audio += std::string("\xFF\xFB\x90\x00", 4) + std::string(413, '\0');
    testlog::Cases paths;
    for (size_t coverBytes : {size_t(2000), size_t(150000)}) {
        std::string cover = "\x89PNG";
        for (size_t i = cover.size(); i < coverBytes; ++i) cover += (char)(i * 31 % 251);
        std::string frames = frame("TIT2", std::string("\0Id3 title", 10)) +
                             frame("TPE1", std::string("\0Id3 artist", 11)) + frame("TRCK", std::string("\0" "5/9", 4)) +
                             frame("APIC", std::string("\0image/png\0\x03\0", 13) + cover);
        frames.append(512, '\0');  // padding, as taggers leave it
        const uint32_t n = (uint32_t)frames.size();
        std::string tag = std::string("ID3\x03\0\0", 6);  // version 2.3, no flags, then the syncsafe size
        for (int shift : {21, 14, 7, 0}) tag += (char)(n >> shift & 127);
        const std::wstring path = scratch + L"\\id3-" + std::to_wstring(coverBytes) + L".mp3";
        if (!Ready(WriteTestBytes(path, tag + frames + audio), L"the ID3 fixture is prepared")) return;
        TagData t;
        std::string image;
        const bool ok = ReadTags(path, t) && ReadEmbeddedArt(path, image);
        paths.Add(ok && t.title == "Id3 title" && t.artist == "Id3 artist" && t.track == 5 && t.trackTotal == 9 &&
                      t.codec == Codec::MP3 && t.sampleRate == 44100 && image == cover,
                  (coverBytes < 65536 ? L"a tag read whole" : L"a streamed tag"));
    }
    Check(paths.Passed(), L"ID3v2 reads the same tags and cover whether the tag is read whole or streamed%ls",
          paths.failed.c_str());
    // Crafted RF64 ds64 chunk with data size near UINT64_MAX must break out instead of looping forever.
    {
        std::string rf64("RF64\xFF\xFF\xFF\xFFWAVE", 12);
        rf64 += std::string("ds64\x1C\0\0\0", 8);
        rf64.append(8, '\xFF');  // riffSize
        rf64 += std::string("\xF8\xFF\xFF\xFF\xFF\xFF\xFF\xFF", 8);  // dataSize near UINT64_MAX
        rf64.append(12, '\0');
        rf64 += std::string("data\xFF\xFF\xFF\xFF", 8);
        const std::wstring rf64Path = scratch + L"\\crafted-rf64.wav";
        WriteTestBytes(rf64Path, rf64);
        TagData t;
        const bool ok = !ReadTags(rf64Path, t);
        // Non-finite / out-of-range TBPM must not produce UB or garbage BPM.
        std::string badBpmFrames = frame("TBPM", std::string("\0" "1e20", 5));
        const uint32_t bn = (uint32_t)badBpmFrames.size();
        std::string badBpmTag = std::string("ID3\x03\0\0", 6);
        for (int shift : {21, 14, 7, 0}) badBpmTag += (char)(bn >> shift & 127);
        const std::wstring bpmPath = scratch + L"\\bad-bpm.mp3";
        WriteTestBytes(bpmPath, badBpmTag + badBpmFrames + audio);
        TagData bt;
        ReadTags(bpmPath, bt);
        Check(ok && bt.bpm == 0, L"crafted RF64 ds64 terminates cleanly and out-of-range TBPM is ignored");
    }
}

// ReplayGain tags across FLAC/MP3/Ogg (+ Opus's native R128), then an export round trip on copies:
// writing the four gain/peak fields reads back exactly, and clearing them removes every tag again.
void TestReplayGainTags(const std::wstring& root, const std::wstring& scratchDir) {
    const std::wstring dir = root + L"\\rg";
    bool rgTags = true;
    for (const wchar_t* name : {L"rg.flac", L"rg.mp3", L"rg.ogg"}) {
        TagData t;
        ReadTags(dir + L"\\" + name, t);
        rgTags &= std::fabs(t.rgTrackGain + 6.5f) < 0.01f && std::fabs(t.rgTrackPeak - 0.988f) < 0.001f &&
                  std::fabs(t.rgAlbumGain + 7.25f) < 0.01f;
    }
    testlog::Batch batch;
    batch.Next(L"ReplayGain tags read back in FLAC, MP3 and Ogg, and written gains and peaks read back and clear "
               L"again on FLAC, MP3, Ogg, Opus (with its R128) and M4A copies");
    Check(rgTags, L"RG TAGS flac, mp3 and ogg track gain -6.50 dB, peak 0.988 and album gain -7.25 dB");
    // The native R128 -> track gain of rg.opus is checked on an edited copy by the tag-writing-ogg suite.

    // Export round trip: write these values to copies and read them back. Opus also gets its
    // native R128 tags; clearing the fields removes every tag again.
    std::wstring out = scratchDir + L"\\rg-export";
    CreateDirectoryW(out.c_str(), nullptr);
    const std::wstring sources[] = {dir + L"\\rg.flac", dir + L"\\rg.mp3", dir + L"\\rg.ogg", dir + L"\\rg.opus",
                                    root + L"\\gap2\\a.m4a"};
    testlog::Cases written, cleared;
    for (const std::wstring& src : sources) {
        if (GetFileAttributesW(src.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
        std::wstring name = src.substr(src.find_last_of(L'\\') + 1);
        bool opus = name == L"rg.opus";
        std::wstring dst = out + L"\\" + name;
        if (!CopyFileW(src.c_str(), dst.c_str(), FALSE)) {
            written.Add(false, name + L" could not be copied");
            continue;
        }
        TagEdit e;
        e.rgTrackGain = "+1.25 dB";
        e.rgTrackPeak = "0.987654";
        e.rgAlbumGain = "-2.50 dB";
        e.rgAlbumPeak = "1.012345";
        e.r128TrackGain = "-960";   // +1.25 dB relative to -18 is -3.75 relative to -23
        e.r128AlbumGain = "-1920";  // -2.50 dB relative to -18 is -7.50 relative to -23
        std::wstring error;
        const bool wrote = WriteTags(dst, e, error);
        TagData r;
        ReadTags(dst, r);
        bool ok = wrote && std::fabs(r.rgTrackGain - 1.25f) < 0.01f && std::fabs(r.rgTrackPeak - 0.987654f) < 0.001f &&
                  std::fabs(r.rgAlbumGain + 2.50f) < 0.01f && std::fabs(r.rgAlbumPeak - 1.012345f) < 0.001f;
        if (opus) ok = ok && r.r128TrackGain == -960 && r.r128AlbumGain == -1920;
        wchar_t detail[128];
        swprintf_s(detail, L"%ls wrote=%d track=%.2f peak=%.4f album=%.2f r128=%d", name.c_str(), wrote, r.rgTrackGain,
                   r.rgTrackPeak, r.rgAlbumGain, r.r128TrackGain);
        written.Add(ok, detail);

        TagEdit clear;
        clear.rgTrackGain = clear.rgTrackPeak = clear.rgAlbumGain = clear.rgAlbumPeak = "";
        clear.r128TrackGain = clear.r128AlbumGain = "";
        std::wstring error2;
        WriteTags(dst, clear, error2);
        TagData gone;
        ReadTags(dst, gone);
        cleared.Add(std::isnan(gone.rgTrackGain) && std::isnan(gone.rgAlbumGain), name);
        DeleteFileW(dst.c_str());
    }
    Check(written.Passed(), L"RG EXPORT FLAC, MP3, Ogg, Opus (with R128) and M4A copies read back the written gains and "
          L"peaks%ls", written.failed.c_str());
    Check(cleared.Passed(), L"RG EXPORT clearing the fields removes every ReplayGain tag again%ls", cleared.failed.c_str());
    RemoveDirectoryW(out.c_str());
}

// Steam library folders: both the 2021+ VDF format (escaped backslashes, nested apps blocks) and
// the older numbered-key format, plus discovery of music albums and in-game soundtracks from a
// synthetic Steam tree (SFX-only folders and stray wavs must not be mistaken for soundtracks).
#ifndef CORDINAL_NO_SCROBBLE
void TestSteam(const std::wstring& scratch) {
    // Two libraries as Steam 2021+ writes them, with escaped backslashes and a nested apps block.
    const std::string vdf =
        "\"libraryfolders\"\n"
        "{\n"
        "\t\"contentstatsid\"\t\t\"-1234567890\"\n"
        "\t\"0\"\n"
        "\t{\n"
        "\t\t\"path\"\t\t\"C:\\\\Program Files (x86)\\\\Steam\"\n"
        "\t\t\"label\"\t\t\"\"\n"
        "\t\t\"apps\"\n"
        "\t\t{\n"
        "\t\t\t\"228980\"\t\t\"123456\"\n"
        "\t\t}\n"
        "\t}\n"
        "\t\"1\"\n"
        "\t{\n"
        "// extra library on another drive\n"
        "\t\t\"path\"\t\t\"D:\\\\SteamLibrary\"\n"
        "\t\t\"apps\"\n"
        "\t\t{\n"
        "\t\t\t\"570\"\t\t\"987\"\n"
        "\t\t}\n"
        "\t}\n"
        "}\n";
    auto libs = ParseSteamLibraryFolders(vdf);
    testlog::Batch batch;
    batch.Next(L"Steam's 2021+ and older library-folder formats both read their libraries, and empty or "
               L"truncated input does not crash");
    Check(libs.size() == 2 && libs[0] == L"C:\\Program Files (x86)\\Steam" && libs[1] == L"D:\\SteamLibrary",
          L"STEAM vdf two libraries: %zu, first %ls, second %ls", libs.size(), libs.empty() ? L"" : libs[0].c_str(),
          libs.size() < 2 ? L"" : libs[1].c_str());

    // Old format: numbered keys hold the folder directly; forward slashes and a trailing slash.
    auto old = ParseSteamLibraryFolders("\"LibraryFolders\"\n{\n\t\"TimeNextStatsReport\"\t\"1\"\n"
                                        "\t\"1\"\t\t\"E:\\\\Old Games\"\n\t\"2\"\t\t\"F:/Games/Steam/\"\n}\n");
    Check(old.size() == 2 && old[0] == L"E:\\Old Games" && old[1] == L"F:\\Games\\Steam",
          L"STEAM vdf old format: %zu folders", old.size());
    Check(ParseSteamLibraryFolders("\"libraryfolders\" { }").empty() && ParseSteamLibraryFolders("").empty() &&
              ParseSteamLibraryFolders("\"libraryfolders\" { \"0\" { \"path\" \"C:\\\\Dangling").size() == 1,
          L"STEAM vdf empty and truncated input do not crash");

    // Downloads once landed inside a game install because it was the first library folder; Steam
    // folders are read for music but never saved into.
    const std::wstring gameAudio = L"C:\\Program Files (x86)\\Steam\\steamapps\\common\\Costume Quest\\Win\\Audio";
    Check(IsSteamFolder(gameAudio) && IsSteamFolder(L"D:\\SteamLibrary\\SteamApps\\music") &&
              IsSteamFolder(L"/home/me/.local/share/Steam/steamapps/common/Game") &&
              !IsSteamFolder(L"C:\\Users\\me\\Music") && !IsSteamFolder(L"D:\\steamapps-backup\\Music") &&
              !IsSteamFolder(L"D:\\My steamapps"),
          L"STEAM folders inside steamapps are recognised, look-alike names are not");
    Check(FirstSaveFolder({gameAudio, L"D:\\SteamLibrary\\steamapps\\music", L"C:\\Users\\me\\Music"}) ==
                  L"C:\\Users\\me\\Music" &&
              FirstSaveFolder({L"E:\\Rips", L"C:\\Users\\me\\Music"}) == L"E:\\Rips" &&
              FirstSaveFolder({gameAudio}).empty() && FirstSaveFolder({}).empty(),
          L"STEAM saved music goes to the first library folder outside Steam, or nowhere");

    // An uninstalled game's library folder was reported like an unplugged drive, with no offer to
    // remove it. Only a game whose install folder is gone while steamapps remains counts.
    Check(SteamGameFolder(gameAudio) == L"C:\\Program Files (x86)\\Steam\\steamapps\\common\\Costume Quest" &&
              SteamGameFolder(L"D:\\SteamLibrary\\SteamApps\\music\\Some OST\\FLAC") ==
                  L"D:\\SteamLibrary\\SteamApps\\music\\Some OST" &&
              SteamGameFolder(L"/home/me/.steam/steamapps/common/Game/mus") == L"/home/me/.steam/steamapps/common/Game" &&
              SteamGameFolder(L"D:\\SteamLibrary\\steamapps\\common").empty() &&
              SteamGameFolder(L"C:\\Users\\me\\Music\\common\\x").empty(),
          L"STEAM a folder's game install is the folder under steamapps\\common or steamapps\\music");
    const std::wstring steamLib = scratch + L"\\steam-uninstall", common = steamLib + L"\\steamapps\\common";
    CreateDirectoryW(steamLib.c_str(), nullptr);
    CreateDirectoryW((steamLib + L"\\steamapps").c_str(), nullptr);
    CreateDirectoryW(common.c_str(), nullptr);
    CreateDirectoryW((common + L"\\Installed").c_str(), nullptr);
    Check(Ready(GetFileAttributesW((common + L"\\Installed").c_str()) != INVALID_FILE_ATTRIBUTES,
                L"a synthetic Steam library is prepared") &&
              SteamGameUninstalled(common + L"\\Removed\\mus") && SteamGameUninstalled(common + L"\\Removed") &&
              !SteamGameUninstalled(common + L"\\Installed\\mus") &&
              !SteamGameUninstalled(scratch + L"\\unplugged-drive\\steamapps\\common\\Game\\mus") &&
              !SteamGameUninstalled(scratch + L"\\not-steam\\Game\\mus"),
          L"STEAM a game counts as uninstalled only when its folder is gone and its Steam library is not");

    auto music = FindSteamMusicFolders();
    if (g_log) fwprintf(g_log, L"STEAM music folders on this machine: %zu%ls\n", music.size(),
                        music.empty() ? L"" : (L" (" + music[0] + L")").c_str());

    // A synthetic Steam library: an album under steamapps\music, a soundtrack inside a game, an
    // SFX-only folder and a stray wav that must not be mistaken for a soundtrack.
    const std::wstring lib = scratch + L"\\steamtest_lib";
    DeleteTestFolder(lib);
    const std::wstring album = lib + L"\\steamapps\\music\\Album Name";
    const std::wstring game = lib + L"\\steamapps\\common\\Some Game";
    const std::wstring ost = game + L"\\Soundtrack";
    const std::wstring sfx = game + L"\\sfx";
    const std::wstring stray = lib + L"\\steamapps\\common\\Lone Game";
    const std::wstring placeholders = game + L"\\loadedsoundeffects";
    const std::wstring emptyMusic = stray + L"\\Music";
    // Real clips in effects folders whose names alone give them away (Project Zomboid's media\sound,
    // Rain World's loadedsoundeffects\<group>): left out unless sound effects are asked for.
    const std::wstring sound = game + L"\\media\\sound";
    const std::wstring effectGroup = placeholders + L"\\Ambient";
    std::error_code ec;
    for (const std::wstring& d : {album, ost, sfx, stray, placeholders, emptyMusic, sound, effectGroup})
        std::filesystem::create_directories(d, ec);
    const std::string wav = MakeSineWav(0.01, 0.5);
    bool wrote = WriteTestBytes(album + L"\\song.wav", wav) && WriteTestBytes(ost + L"\\track1.wav", wav) &&
                 WriteTestBytes(ost + L"\\broken.mp3", "") && WriteTestBytes(sfx + L"\\hit.wav", wav) &&
                 WriteTestBytes(stray + L"\\stray.wav", wav) && WriteTestBytes(emptyMusic + L"\\empty.wav", "");
    for (int i = 0; i < 8; ++i) {
        wrote &= WriteTestBytes(placeholders + L"\\" + std::to_wstring(i) + L".wav", "");
        wrote &= WriteTestBytes(sfx + L"\\" + std::to_wstring(i) + L".wav", wav);
        wrote &= WriteTestBytes(sound + L"\\" + std::to_wstring(i) + L".wav", wav);
        wrote &= WriteTestBytes(effectGroup + L"\\" + std::to_wstring(i) + L".wav", wav);
    }
    if (!Ready(wrote, L"STEAM fixture written")) {
        DeleteTestFolder(lib);
        return;
    }
    batch.Next(L"a synthetic Steam library finds the music album root and an in-game soundtrack while effects, "
               L"empty placeholders and stray wavs stay out, cancellation discards everything, and the soundtrack scans");

    auto found = FindSteamMusicFoldersIn(lib);
    auto has = [&](const std::wstring& p) {
        return std::any_of(found.begin(), found.end(), [&](const std::wstring& f) { return _wcsicmp(f.c_str(), p.c_str()) == 0; });
    };
    Check(has(lib + L"\\steamapps\\music") && has(lib + L"\\steamapps\\common\\Some Game\\Soundtrack"),
          L"STEAM library: found music album root and in-game soundtrack (%zu roots)", found.size());
    Check(!has(sfx) && !has(sound) && !has(effectGroup) && !has(stray) && !has(placeholders) && !has(emptyMusic) &&
              found.size() == 2,
          L"STEAM library: effects, empty placeholders and stray wavs are not soundtracks (%zu roots)", found.size());
    found = FindSteamMusicFoldersIn(lib, nullptr, true);
    Check(has(sfx) && has(sound) && has(effectGroup) && !has(placeholders) && !has(stray) && found.size() == 5,
          L"STEAM library with sound effects: effects folders with real clips join the soundtracks (%zu roots)",
          found.size());
    std::atomic<bool> cancelled{true};
    Check(FindSteamMusicFoldersIn(lib, &cancelled).empty(), L"STEAM cancellation discards all discovered roots");
    std::vector<ScanFile> files;
    bool imported = ListAudioFiles(ost, files) && files.size() == 1;
    int read = 0, rejected = 0;
    for (const auto& file : files) {
        TagData tags;
        if (ReadTags(file.path, tags)) ++read; else ++rejected;
    }
    Check(imported && read == 1 && rejected == 0,
          L"STEAM a soundtrack scan keeps valid audio and leaves out its empty placeholder");
    const std::wstring copy = ost + L"\\track1-copy.wav";
    if (!Ready(WriteTestBytes(copy, wav), L"the copied soundtrack file is prepared")) return;
    Library library;
    library[library.Add(copy)].flags |= Track::kInLibrary;
    TrackId original = library.Add(album + L"\\song.wav");
    library[original].flags |= Track::kInLibrary;
    library[original].playCount = 7;
    SteamImport plan;
    plan.folders = {ost};
    Check(PrepareSteamImport(plan, SnapshotSteamSongs(library)) && plan.oneCopy.size() == 2 &&
              plan.eachFormat.size() == 2 && SkipSteamDuplicates(library, plan, false) == 2 &&
              library[original].InLibrary() && library[original].playCount == 7 &&
              !library[library.Find(copy)].InLibrary() && ReadTestBytes(copy) == wav,
          L"STEAM copied files stay out of the Library while the existing song, history and files survive");
    plan.eachFormat.clear();
    SkipSteamDuplicates(library, plan, true);
    Check(library.Contains(library.Find(copy)) && library[library.Find(copy)].InLibrary(),
          L"STEAM choosing additional formats later can include an automatically skipped copy again");
    DeleteTestFolder(lib);
}
#endif

// ID3 CHAP frames, as yt-dlp writes them into an MP3, and MP4's two kinds of chapters.
void TestChapters(const std::wstring& scratch) {
    auto be32 = [](uint32_t v) {
        return std::string{(char)(v >> 24), (char)(v >> 16), (char)(v >> 8), (char)v};
    };
    auto chap = [&](const char* element, uint32_t startMs, uint32_t endMs, const std::string& title) {
        std::string tit2 = std::string("\0", 1) + title;
        std::string body = std::string(element) + std::string("\0", 1) + be32(startMs) + be32(endMs) + be32(0xFFFFFFFF) +
                           be32(0xFFFFFFFF) + "TIT2" + be32((uint32_t)tit2.size()) + std::string("\0\0", 2) + tit2;
        return "CHAP" + be32((uint32_t)body.size()) + std::string("\0\0", 2) + body;
    };
    // Out of order on purpose: chapters come back sorted by start.
    std::string frames = chap("ch1", 95500, 300000, "Second part") + chap("ch0", 0, 95500, "Intro");
    uint32_t n = (uint32_t)frames.size();
    std::string tag = std::string("ID3\x03\0\0", 6) + std::string{(char)((n >> 21) & 0x7F), (char)((n >> 14) & 0x7F),
                                                                  (char)((n >> 7) & 0x7F), (char)(n & 0x7F)} + frames;
    std::wstring path = scratch + L"\\chapters.mp3";
    WriteTestBytes(path, tag + std::string(4096, '\0'));
    std::vector<Chapter> chapters;
    bool read = ReadChapters(path, chapters);
    Check(read && chapters.size() == 2 && chapters[0].title == "Intro" && chapters[0].start == 0 &&
              chapters[1].title == "Second part" && std::abs(chapters[1].start - 95.5) < 1e-9 &&
              ChapterTextAt(chapters, 0) == L"Chapter 1/2: Intro" &&
              ChapterTextAt(chapters, 95.5) == L"Chapter 2/2: Second part" && ChapterStartAfter(chapters, 0) == 95.5,
          L"CHAPTERS ID3 CHAP frames: %zu read, sorted, with titles", chapters.size());
    DeleteFileW(path.c_str());

    // MP4: a Nero chpl box (as FFmpeg and yt-dlp write it), and a QuickTime chapter text track named by
    // the audio track's tref/chap (as Apple's audiobooks have it), which wins when a file has both.
    auto box = [&](const char* type, const std::string& payload) { return be32((uint32_t)payload.size() + 8) + type + payload; };
    auto full = [&](const char* type, char version, const std::string& payload) {
        return box(type, std::string{version, 0, 0, 0} + payload);
    };
    auto zeros = [](size_t count) { return std::string(count, '\0'); };
    auto nero = [&](std::initializer_list<std::pair<uint64_t, std::string>> marks) {
        std::string body = zeros(4) + std::string(1, (char)marks.size());
        for (const auto& [start, title] : marks) body += be32((uint32_t)(start >> 32)) + be32((uint32_t)start) + (char)title.size() + title;
        return box("udta", full("chpl", 1, body));
    };
    auto track = [&](uint32_t id, const char* handler, const std::string& stbl, const std::string& tref) {
        return box("trak", full("tkhd", 0, zeros(8) + be32(id) + zeros(68)) + tref +
                               box("mdia", full("mdhd", 0, zeros(8) + be32(1000) + be32(300000) + zeros(4)) +
                                               full("hdlr", 0, zeros(4) + handler + zeros(13)) +
                                               box("minf", box("stbl", stbl))));
    };
    const std::string samples = std::string("\0\x05Intro", 7) + std::string("\0\x0BSecond part", 13);
    // `corrupt` gives the chapter track tables whose counts claim billions of entries their boxes don't hold.
    auto mp4 = [&](bool textTrack, const std::string& udta, bool corrupt = false) {
        auto moov = [&](uint32_t sampleOffset) {
            std::string audio = track(1, "soun", full("stsd", 0, be32(1) + be32(36) + "mp4a" + zeros(28)),
                                      textTrack ? box("tref", box("chap", be32(2))) : "");
            const std::string tables =
                corrupt ? full("stts", 0, be32(0xFFFFFFFF) + be32(1) + be32(95500)) +
                              full("stsc", 0, be32(1) + be32(1) + be32(0) + be32(1)) +
                              full("stsz", 0, be32(0) + be32(2) + be32(7) + be32(13)) +
                              full("stco", 0, be32(0xFFFFFFF0) + be32(sampleOffset))
                        : full("stts", 0, be32(2) + be32(1) + be32(95500) + be32(1) + be32(204500)) +
                              full("stsc", 0, be32(1) + be32(1) + be32(2) + be32(1)) +
                              full("stsz", 0, be32(0) + be32(2) + be32(7) + be32(13)) +
                              full("stco", 0, be32(1) + be32(sampleOffset));
            std::string text = textTrack ? track(2, "text", full("stsd", 0, be32(1) + be32(16) + "text" + zeros(8)) + tables, "")
                                         : "";
            return box("moov", full("mvhd", 0, zeros(8) + be32(1000) + be32(300000) + zeros(80)) + audio + text + udta);
        };
        std::string ftyp = box("ftyp", std::string("M4A ") + zeros(4) + "M4A isom");
        const uint32_t offset = (uint32_t)(ftyp.size() + moov(0).size() + 8);
        return ftyp + moov(offset) + box("mdat", samples + zeros(4096));
    };
    testlog::Cases mp4Cases;
    std::wstring m4a = scratch + L"\\chapters.m4a";
    WriteTestBytes(m4a, mp4(false, nero({{0, "Nero intro"}, {600000000ull, "Nero two"}})));
    read = ReadChapters(m4a, chapters);
    mp4Cases.Add(read && chapters.size() == 2 && chapters[0].title == "Nero intro" && chapters[0].start == 0 &&
                     chapters[1].title == "Nero two" && std::abs(chapters[1].start - 60.0) < 1e-9,
                 L"Nero chpl");
    WriteTestBytes(m4a, mp4(true, nero({{0, "Nero intro"}})));
    read = ReadChapters(m4a, chapters);
    mp4Cases.Add(read && chapters.size() == 2 && chapters[0].title == "Intro" && chapters[0].start == 0 &&
                     chapters[1].title == "Second part" && std::abs(chapters[1].start - 95.5) < 1e-9,
                 L"chapter track ahead of chpl");
    WriteTestBytes(m4a, mp4(false, ""));
    read = ReadChapters(m4a, chapters);
    mp4Cases.Add(!read && chapters.empty(), L"no chapters");
    WriteTestBytes(m4a, mp4(true, "", true));
    const ULONGLONG started = GetTickCount64();
    read = ReadChapters(m4a, chapters);
    const ULONGLONG took = GetTickCount64() - started;
    mp4Cases.Add(!read && chapters.empty() && took < 1000,
                 L"chapter track with corrupt counts (" + std::to_wstring(took) + L" ms)");
    DeleteFileW(m4a.c_str());
    Check(mp4Cases.Passed(), L"CHAPTERS MP4 chpl boxes and QuickTime chapter tracks%s", mp4Cases.failed.c_str());
}

// LRC lyrics: timestamps, [ar:]/[offset:] metadata, a line with several stamps, Enhanced LRC
// word-by-word timing, simultaneous/duet lines, instrumental breaks, live offset rewriting,
// ID3v2 SYLT synced tags, and plain lyrics untouched.
void TestLyrics(const std::wstring& scratch) {
    testlog::Batch batch;
    batch.Next(L"LRC stamps, metadata and offsets parse into timed lines, and plain lyrics pass through untouched");
    bool timed = false;
    auto lines = app::ParseLyrics(L"[ar:Toby Fox]\r\n[offset:+500]\r\n[00:12.50]Second\r\n[00:01.00][01:02:50]First and last\r\n"
                                  L"[00:30.00]  Third\r\n", timed);
    Check(timed && lines.size() == 4 && lines[0].second == L"First and last" && std::abs(lines[0].first - 0.5) < 1e-9 &&
              lines[1].second == L"Second" && std::abs(lines[1].first - 12.0) < 1e-9 && lines[2].second == L"Third" &&
              std::abs(lines[3].first - 62.0) < 1e-9,
          L"LYRICS LRC: stamps, metadata, offset and repeated lines");
    lines = app::ParseLyrics(L"[Chorus]\nLa la la\n\n", timed);
    Check(!timed && lines.size() == 2 && lines[0].second == L"[Chorus]" && lines[0].first < 0,
          L"LYRICS plain lyrics stay as they are");

    batch.Next(L"Enhanced LRC word timing, simultaneous duet lines, instrumental breaks and offset rewriting");
    const std::string enhanced =
        "[00:06.00]<00:06.00>Hello <00:06.50>world<00:07.00>\n"
        "[00:06.00]Hola mundo\n"
        "[00:10.00]\n"
        "[00:22.00]<00:22.00>Back <00:22.50>again<00:23.00>\n";
    lyrics::Document doc = lyrics::Parse(enhanced);
    Check(doc.synced && doc.wordSynced && doc.lines.size() == 4 && doc.LineText(0) == "Hello world" &&
              doc.lines[0].wordCount == 2 && doc.lines[2].instrumental,
          L"LYRICS enhanced LRC parses clean text, word spans and instrumental markers");

    // Intro break before first vocal at 6.0 s.
    lyrics::LiveState intro = lyrics::Evaluate(doc, 2.0, 0.0, 30.0);
    Check(intro.inBreak && intro.activeFirst < 0 && intro.breakAnchor == 0 && intro.breakProgress > 0.25 &&
              intro.breakProgress < 0.45,
          L"LYRICS intro break reports animated break state before first vocal");

    // Simultaneous lines at 6.0 s highlight together; word sweep tracks mid-word progress.
    lyrics::LiveState duet = lyrics::Evaluate(doc, 6.25, 0.0, 30.0);
    lyrics::WordSweep sw = lyrics::EvaluateWords(doc, 0, 6.25);
    Check(!duet.inBreak && duet.activeFirst == 0 && duet.activeLast == 1 && sw.completedBytes == 0 &&
              sw.activeOffset == 0 && sw.activeLength == 6 && sw.activeFraction > 0.4 && sw.activeFraction < 0.6,
          L"LYRICS simultaneous lines highlight together and word sweep tracks sub-word progress");

    // Explicit instrumental break between 10.0 s and 22.0 s.
    lyrics::LiveState gap = lyrics::Evaluate(doc, 16.0, 0.0, 30.0);
    Check(gap.inBreak && gap.activeFirst < 0 && gap.breakAnchor == 3 && gap.breakProgress > 0.45 && gap.breakProgress < 0.55,
          L"LYRICS mid-song instrumental gap reports break state");

    // Live timing offset shifts active position and rewrites [offset:] cleanly.
    lyrics::LiveState nudged = lyrics::Evaluate(doc, 5.5, +0.6, 30.0);
    std::string reOffset = lyrics::ApplyOffsetToLrc("[offset:+500]\n[00:06.00]Line\n", -0.25);
    std::string newOffset = lyrics::ApplyOffsetToLrc("[00:06.00]Line\n", +0.5);
    const std::string bomLrc = "\xEF\xBB\xBF[00:01.00]A\n[00:02.00]B\n[00:03.00]C\n";
    std::string bomOffset = lyrics::ApplyOffsetToLrc("\xEF\xBB\xBF[offset:+100]\n[00:01.00]A\n", +0.2);
    Check(nudged.activeFirst == 0 && reOffset.find("[offset:+250]") == 0 && newOffset.find("[offset:+500]\n") == 0 &&
              lyrics::LooksSynced(bomLrc) && bomOffset == "\xEF\xBB\xBF[offset:+300]\n[00:01.00]A\n" &&
              lyrics::PlainText(doc) == "Hello world\nHola mundo\n\nBack again",
          L"LYRICS live timing offset shifts playback, handles UTF-8 BOM, rewrites [offset:] and strips plain text");

    batch.Next(L"ID3v2 SYLT synced lyrics decode to LRC and take precedence over plain USLT");
    // Build a minimal ID3v2.3 file containing a SYLT frame (ms timestamps) followed by plain USLT.
    auto be32 = [](uint32_t v) {
        return std::string{(char)(v >> 24), (char)(v >> 16), (char)(v >> 8), (char)v};
    };
    auto frame = [&](const char id[4], const std::string& body) {
        return std::string(id, 4) + be32((uint32_t)body.size()) + std::string("\0\0", 2) + body;
    };
    std::string syltBody = std::string("\x03" "eng\x02\x01\0", 7);  // UTF-8, eng, ms, lyrics, empty desc
    syltBody += std::string("First line\0", 11) + be32(1500);
    syltBody += std::string("Second line\0", 12) + be32(4250);
    syltBody += std::string("Third line\0", 11) + be32(8000);
    std::string usltBody = std::string("\x03" "eng\0Plain fallback", 19);
    std::string frames = frame("SYLT", syltBody) + frame("USLT", usltBody);
    uint32_t sz = (uint32_t)frames.size();
    std::string ss{(char)((sz >> 21) & 0x7F), (char)((sz >> 14) & 0x7F), (char)((sz >> 7) & 0x7F), (char)(sz & 0x7F)};
    std::string mp3 = std::string("ID3\x03\0\0", 6) + ss + frames;
    std::wstring tmpPath = scratch + L"\\sylt-check.mp3";
    bool wrote = WriteTestBytes(tmpPath, mp3);
    std::string readBack;
    bool got = wrote && ReadLyrics(tmpPath, readBack);
    lyrics::Document syltDoc = lyrics::Parse(readBack);
    DeleteFileW(tmpPath.c_str());
    Check(got && syltDoc.synced && syltDoc.lines.size() == 3 && syltDoc.LineText(0) == "First line" &&
              std::abs(syltDoc.lines[0].time - 1.5) < 0.02 && syltDoc.LineText(2) == "Third line",
          L"LYRICS ID3v2 SYLT decodes synced lyrics and is not overwritten by plain USLT");
}

void TestCrashDump(const std::wstring& scratch) {
    testlog::Batch batch;
    batch.Next(L"a crash dump is written and pruning keeps the newest five, and the newest dump is reported once");
    // No real crash: the writer runs on this thread. Seven dumps must leave the newest five.
    const std::wstring dir = scratch + L"\\crashes";
    bool written = true;
    std::wstring last;
    for (int i = 0; i < 7; ++i) {
        std::wstring path;
        written = WriteCrashDumpNow(dir, nullptr, &path) && written;
        last = path;
    }
    int count = 0;
    WIN32_FIND_DATAW fd;
    if (HANDLE h = FindFirstFileW((dir + L"\\cordinal-*.dmp").c_str(), &fd); h != INVALID_HANDLE_VALUE) {
        do ++count;
        while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    Check(written && GetFileAttributesW(last.c_str()) != INVALID_FILE_ATTRIBUTES && count == 5,
          L"CRASH dump written %ls, pruning keeps %d of the newest dumps", last.c_str(), count);

    // Install the handlers, then the UI's "closed unexpectedly" check reports the newest dump once.
    InstallCrashHandler(dir);
    std::wstring reported;
    bool first = TakeNewCrashDump(reported);
    bool again = TakeNewCrashDump(reported);
    Check(first && !again && reported == last, L"CRASH new dump reported once (first=%d again=%d)", first, again);
}

#ifndef CORDINAL_NO_SCROBBLE
// ListenBrainz: JSON escaping and UTF-8 handling, rejection of artistless listens, the encrypted
// token, the on-disk queue surviving a restart, and that nothing is sent while it is off. Sending is
// disabled for the test, so no request ever leaves the machine.
void TestListenBrainz(const std::wstring& scratch) {
    using namespace listenbrainz;
    const std::string info = "\"media_player\":\"cordinal\",\"submission_client\":\"cordinal\","
                             "\"submission_client_version\":\"0.1.22\"";

    Listen a;
    a.listenedAt = 1700000000;
    a.artist = "A \"quoted\" \\ band";
    a.title = "Line\nBreak";
    a.durationMs = 215000;
    a.trackNumber = 3;
    std::string want = "{\"listened_at\":1700000000,\"track_metadata\":{\"artist_name\":\"A \\\"quoted\\\" \\\\ band\","
                       "\"track_name\":\"Line\\u000aBreak\",\"additional_info\":{\"duration_ms\":215000,"
                       "\"tracknumber\":3," + info + "}}}";
    std::string got = ListenJson(a, true);
    testlog::Batch batch;
    batch.Next(L"ListenBrainz JSON escapes quotes, backslashes and newlines, passes UTF-8 through, "
               L"replaces invalid bytes with U+FFFD, skips artistless listens and omits zero fields");
    Check(got == want, L"LISTENBRAINZ json escapes quotes, backslash and newline: %ls", got == want ? L"ok" : L"MISMATCH");

    Listen e;  // UTF-8 passes through; no timestamp, release present, zero fields omitted
    e.artist = "Band \xF0\x9F\x8E\xB5";
    e.title = "Song";
    e.release = "Album";
    std::string wantE = "{\"track_metadata\":{\"artist_name\":\"Band \xF0\x9F\x8E\xB5\",\"track_name\":\"Song\","
                        "\"release_name\":\"Album\",\"additional_info\":{" + info + "}}}";
    Check(ListenJson(e, false) == wantE, L"LISTENBRAINZ UTF-8 passes through and playing-now has no timestamp");
    Listen bad = e;
    bad.title = "Caf\xE9 \xFF";  // Latin-1 bytes, not UTF-8
    std::string badJson = ListenJson(bad, false);
    Check(badJson.find("Caf\xEF\xBF\xBD \xEF\xBF\xBD") != std::string::npos, L"LISTENBRAINZ invalid UTF-8 becomes U+FFFD");

    Listen m;
    m.listenedAt = 5;
    m.title = "B";
    Listen n = m;
    n.artist = "A";
    Check(ListenJson(m, true).empty() && ListenJson(n, true) ==
              "{\"listened_at\":5,\"track_metadata\":{\"artist_name\":\"A\",\"track_name\":\"B\","
              "\"additional_info\":{" + info + "}}}",
          L"LISTENBRAINZ listens without an artist are skipped; zero fields are omitted");

    // Queue round trip and token encryption, with sending disabled so no request leaves the machine.
    const std::wstring dir = scratch + L"\\listenbrainz";
    CreateDirectoryW(dir.c_str(), nullptr);
    DeleteFileW((dir + L"\\listenbrainz-queue.txt").c_str());
    DeleteFileW((dir + L"\\listenbrainz.token").c_str());
    SetSendingDisabledForTest(true);
    Start(dir, nullptr, 0);
    const std::wstring fakeToken = L"fake-token-0123456789";
    SetToken(fakeToken);
    std::string tokenBytes = ReadTestBytes(dir + L"\\listenbrainz.token");
    batch.Next(L"the ListenBrainz token is stored encrypted, the queue survives a restart, and nothing is queued "
               L"while sending is off");
    Check(Enabled() && !tokenBytes.empty() && tokenBytes.find("fake-token") == std::string::npos,
          L"LISTENBRAINZ token stored encrypted (%zu bytes on disk)", tokenBytes.size());

    Listen s;
    s.artist = "Artist";
    s.title = "Track";
    for (uint32_t t = 1; t <= 3; ++t) {
        s.listenedAt = 1700000000 + t;
        Submit(s);
    }
    Listen noTime = s;
    noTime.listenedAt = 0;
    Submit(noTime);  // no timestamp: refused
    PlayingNow(s);   // never queued
    Check(GetStatus().queued == 3, L"LISTENBRAINZ queue holds 3 listens (queued=%zu)", GetStatus().queued);
    Stop();

    Start(dir, nullptr, 0);  // the queue survives a restart
    Check(GetStatus().queued == 3 && Enabled(), L"LISTENBRAINZ queue and token reload from disk (queued=%zu)",
          GetStatus().queued);
    SetToken(L"");
    Submit(s);  // off: nothing is queued
    Check(!Enabled() && GetStatus().queued == 3 && GetFileAttributesW((dir + L"\\listenbrainz.token").c_str()) ==
                            INVALID_FILE_ATTRIBUTES,
          L"LISTENBRAINZ token cleared, sending off, nothing queued while off");
    Stop();
    SetSendingDisabledForTest(false);
}
#endif
