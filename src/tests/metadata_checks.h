// Checks of the online metadata core (metadata_fetch.h, coverfetch.h) that need neither the network nor
// a window: every provider's reply parser on canned JSON, the cover scoring, the image checks, the atomic
// folder write, the batch review writing only what was checked, stale-result rejection and embedding a
// cover with undo. The Windows self-test (selftest_metadata.cpp, suite "metadata") and the Linux core
// test (core_test.cpp, "metadata") both run them, so the portable core is held to one standard.
#pragma once
#include "album_tagger.h"
#include "backup.h"
#include "coverfetch.h"
#include "coverupload.h"
#include "customcover.h"
#include "discovery.h"
#include "library.h"
#include "metadata_fetch.h"
#include "online_search.h"
#include "release_radar.h"
#include "tags.h"
#include "tagundo.h"
#include "tagwriter.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cwctype>
#include <string>
#include <vector>

namespace metadata_checks {

struct Group {
    std::string name;
    int cases = 0;
    std::vector<std::string> failures;
    void Add(bool ok, const std::string& what) {
        ++cases;
        if (!ok) failures.push_back(what);
    }
    bool Passed() const { return cases > 0 && failures.empty(); }
};

inline std::string Hex(const char* hex) {
    std::string out;
    for (size_t i = 0; hex[i] && hex[i + 1]; i += 2) out += (char)std::stoi(std::string(hex + i, 2), nullptr, 16);
    return out;
}

// A 16 x 12 JPEG and an 8 x 8 PNG, made with FFmpeg's color source.
inline std::string Jpeg() {
    return Hex("ffd8ffe000104a46494600010200000100010000fffe000f4c61766336332e312e31303100ffdb004300081010131013"
               "1616161616161a181a1b1b1b1a1a1a1a1b1b1b1d1d1d2222221d1d1d1b1b1d1d20202222252625232322232626282828"
               "30302e2e38383a454553ffc4004b00010100000000000000000000000000000005010100000000000000000000000000"
               "000006100100000000000000000000000000000000110100000000000000000000000000000000ffc0001108000c0010"
               "03012200021100031100ffda000c03010002110311003f008201d8e3ffd9");
}
inline std::string Png() {
    return Hex("89504e470d0a1a0a0000000d49484452000000080000000808020000004b6d29dc000000097048597300000001000000"
               "01004f25c4d60000001449444154789c633c9562c8800db060151db412001ca2017d3e4d71720000000049454e44ae42"
               "6082");
}
// The same picture with one byte of its comment changed: another valid JPEG.
inline std::string OtherJpeg() {
    std::string bytes = Jpeg();
    bytes[24] = 'X';
    return bytes;
}

inline bool Exists(const std::wstring& path) { return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; }
inline std::string Read(const std::wstring& path) {
    std::string bytes;
    return backup::ReadBytes(path, bytes) ? bytes : std::string();
}

inline Group Parsers() {
    Group g{"provider replies: results, empty, malformed and missing artwork"};
    using online::CoverSource;
    auto deezer = online::ParseDeezerAlbums(
        R"({"data":[{"id":1,"title":"Blue Train","cover_xl":"https://cdn.example/1000x1000.jpg",)"
        R"("cover_big":"https://cdn.example/500x500.jpg","artist":{"name":"John Coltrane"}},)"
        R"({"id":2,"title":"No Art","artist":{"name":"X"}},)"
        R"({"id":3,"title":"Big Only","cover_big":"https://cdn.example/b500.jpg","artist":{"name":"Y"}},)"
        R"({"id":4,"title":"Plain","cover_xl":"http://insecure.example/1.jpg","artist":{"name":"Z"}}],"total":4})");
    g.Add(deezer.size() == 2 && deezer[0].source == CoverSource::Deezer && deezer[0].artist == "John Coltrane" &&
              deezer[0].album == "Blue Train" && deezer[0].width == 1000 && deezer[1].width == 500 &&
              deezer[1].url == "https://cdn.example/b500.jpg",
          "Deezer keeps the two albums with HTTPS artwork, the largest size first");
    g.Add(online::ParseDeezerAlbums(R"({"data":[],"total":0})").empty(), "Deezer empty result");
    g.Add(online::ParseDeezerAlbums(R"({"data":[{"title":)").empty(), "Deezer malformed JSON");
    g.Add(online::ParseDeezerAlbums(R"({"error":{"type":"Exception","message":"Quota limit exceeded","code":4}})").empty(),
          "Deezer error object");
    auto itunes = online::ParseItunesAlbums(
        R"({"resultCount":2,"results":[{"collectionName":"Blue Train","artistName":"John Coltrane",)"
        R"("artworkUrl100":"https://is1.example/image/thumb/source/100x100bb.jpg"},)"
        R"({"collectionName":"No Art","artistName":"X"}]})");
    g.Add(itunes.size() == 1 && itunes[0].url == "https://is1.example/image/thumb/source/1200x1200bb.jpg" &&
              itunes[0].source == CoverSource::ITunes && itunes[0].width == 1200,
          "iTunes asks for 1200-pixel artwork and skips results without any");
    g.Add(online::ParseItunesAlbums(R"({"resultCount":0,"results":[]})").empty(), "iTunes empty result");
    g.Add(online::ParseItunesAlbums("<html>Service unavailable</html>").empty(), "iTunes non-JSON reply");
    auto mb = online::ParseMusicBrainzReleases(
        R"({"releases":[{"id":"0a1b2c3d-1111-2222-3333-444455556666","score":100,"title":"Blue Train",)"
        R"("artist-credit":[{"name":"John Coltrane"}]},)"
        R"({"id":"0a1b2c3d-1111-2222-3333-444455556667","score":60,"title":"Low score"},)"
        R"({"id":"../../etc/passwd","score":100,"title":"Bad id"},)"
        R"({"id":"0a1b2c3d-1111-2222-3333-444455556668","score":95,"title":"No front","cover-art-archive":{"front":false}}]})");
    g.Add(mb.size() == 1 && mb[0].artist == "John Coltrane" &&
              mb[0].url == "https://coverartarchive.org/release/0a1b2c3d-1111-2222-3333-444455556666/front-1200",
          "MusicBrainz keeps confident releases with a usable id and a front image");
    g.Add(online::ParseMusicBrainzReleases(R"({"releases":[]})").empty() &&
              online::ParseMusicBrainzReleases(R"({"releases":[{"id":)").empty(),
          "MusicBrainz empty and malformed replies");
    return g;
}

inline Group Scoring() {
    Group g{"cover scoring: matches, compilations, generic titles and image size"};
    using online::CoverCandidate;
    using online::CoverSource;
    online::CoverQuery q{"John Coltrane", "Blue Train"};
    g.Add(online::MatchScore(q, "john coltrane", "BLUE TRAIN") == 1.0, "artist and album match ignoring case: +1");
    g.Add(online::MatchScore(q, "John Coltrane", "Giant Steps") == 0.5, "only the artist matches: +0.5");
    g.Add(online::MatchScore(q, "Miles Davis", "Kind of Blue") == -1.5, "both differ: -1.5");
    online::CoverQuery loose{"John Coltrane", ""};
    g.Add(online::MatchScore(loose, "Various Artists", "Jazz Compilation") == -5, "no album: a compilation by others, -5");
    g.Add(online::MatchScore(loose, "John Coltrane", "Greatest Hits") == -3, "no album: a generic title, -3");
    g.Add(online::MatchScore(loose, "John Coltrane", "Original Motion Picture Soundtrack") == -0.5,
          "no album: a soundtrack, -0.5");
    g.Add(online::MatchScore(loose, "John Coltrane", "Blue Train") == 0, "no album: a plain album by the artist, 0");
    g.Add(std::fabs(online::ImageScore(1000, 1000) - 3) < 1e-9 && std::fabs(online::ImageScore(500, 500) - 2) < 1e-9 &&
              online::ImageScore(1000, 500) < online::ImageScore(800, 800) && online::ImageScore(0, 0) == online::ImageScore(500, 500),
          "bigger and squarer images score higher; an unknown size counts as 500 pixels");
    std::vector<CoverCandidate> c(3);
    c[0] = {CoverSource::ITunes, "Miles Davis", "Kind of Blue", "https://a", 1200, 1200, 0};
    c[1] = {CoverSource::MusicBrainz, "John Coltrane", "Blue Train", "https://b", 0, 0, 0};
    c[2] = {CoverSource::Deezer, "John Coltrane", "Blue Train", "https://c", 1000, 1000, 0};
    online::RankCovers(q, c, {CoverSource::Deezer, CoverSource::ITunes, CoverSource::MusicBrainz});
    g.Add(c[0].source == CoverSource::Deezer && c[1].source == CoverSource::MusicBrainz && c[2].source == CoverSource::ITunes &&
              c[0].score > c[1].score && c[1].score > c[2].score,
          "ranking puts the right album first and a larger wrong one last");
    CoverCandidate good{CoverSource::Deezer, "John Coltrane", "Blue Train", "https://c", 1000, 1000, 0};
    CoverCandidate tiny = good, wide = good, wrong = good;
    tiny.width = tiny.height = 300;
    wide.height = 500;
    wrong.album = "Giant Steps";
    g.Add(online::ConfidentCover(q, good) && !online::ConfidentCover(q, tiny) && !online::ConfidentCover(q, wide) &&
              !online::ConfidentCover(q, wrong) && !online::ConfidentCover(loose, good),
          "only an exact, large, square match starts checked");
    return g;
}

inline Group Images() {
    Group g{"downloaded images: complete JPEG and PNG only, capped in size"};
    int w = 0, h = 0;
    g.Add(online::InspectImage(Jpeg(), w, h) == online::ImageType::Jpeg && w == 16 && h == 12, "a JPEG and its size");
    g.Add(online::InspectImage(Png(), w, h) == online::ImageType::Png && w == 8 && h == 8, "a PNG and its size");
    std::string jpeg = Jpeg(), png = Png();
    g.Add(online::InspectImage(jpeg.substr(0, jpeg.size() / 2), w, h) == online::ImageType::None && !w && !h,
          "a truncated JPEG");
    g.Add(online::InspectImage(png.substr(0, png.size() - 12), w, h) == online::ImageType::None, "a PNG cut before IEND");
    g.Add(online::InspectImage("<html><body>Not found. This page is not an image at all.</body></html>", w, h) ==
              online::ImageType::None,
          "an HTML error page");
    std::string huge(online::kMaxImageBytes + 1, '\0');
    huge.replace(0, jpeg.size() - 2, jpeg.substr(0, jpeg.size() - 2));
    huge[huge.size() - 2] = '\xFF';
    huge[huge.size() - 1] = '\xD9';
    g.Add(online::InspectImage(huge, w, h) == online::ImageType::None, "an image over the size cap");
    return g;
}

inline Group FolderWrites(const std::wstring& scratch) {
    Group g{"folder covers: atomic write, never over an existing cover unless asked"};
    const wchar_t sep = kPathSep;
    std::wstring dir = scratch + sep + L"covers-write", other = scratch + sep + L"covers-folder",
                 bad = scratch + sep + L"covers-bad";
    for (const auto& d : {dir, other, bad}) CreateDirectoryW(d.c_str(), nullptr);
    std::wstring cover = dir + sep + L"cover.jpg", error;
    DeleteFileW(cover.c_str());
    DeleteFileW((dir + sep + L"cover.png").c_str());
    g.Add(online::WriteFolderCover(dir, Jpeg(), false, error) == online::FolderWrite::Written && Read(cover) == Jpeg(),
          "a new cover.jpg holds exactly the image");
    std::wstring temp = dir + sep + L".cordinal-cover-" + std::to_wstring(GetCurrentProcessId()) + L".tmp";
    g.Add(!Exists(temp), "no temporary file is left behind");
    g.Add(online::WriteFolderCover(dir, OtherJpeg(), false, error) == online::FolderWrite::Exists && Read(cover) == Jpeg(),
          "an existing cover stays byte-identical when replacing is off");
    g.Add(online::WriteFolderCover(dir, Png(), true, error) == online::FolderWrite::Failed && Read(cover) == Jpeg() &&
              !Exists(dir + sep + L"cover.png"),
          "a PNG is refused where an old JPEG would still be shown first");
    g.Add(online::WriteFolderCover(dir, OtherJpeg(), true, error) == online::FolderWrite::Written && Read(cover) == OtherJpeg(),
          "replacing, when asked, swaps in the new image whole");
    std::wstring folderJpg = other + sep + L"folder.jpg";
    backup::WriteBytes(folderJpg, "existing");
    DeleteFileW((other + sep + L"cover.jpg").c_str());
    g.Add(online::WriteFolderCover(other, Jpeg(), false, error) == online::FolderWrite::Exists &&
              !Exists(other + sep + L"cover.jpg") && Read(folderJpg) == "existing",
          "folder.jpg counts as a cover the album already has");
    DeleteFileW((bad + sep + L"cover.jpg").c_str());
    g.Add(online::WriteFolderCover(bad, "not an image, only some text pretending", false, error) == online::FolderWrite::Failed &&
              !Exists(bad + sep + L"cover.jpg") && !error.empty(),
          "something that isn't an image is never written");
    return g;
}

inline Group Review(const std::wstring& scratch) {
    Group g{"batch review: only the checked covers are written"};
    std::vector<coverfetch::Proposal> proposals(3);
    for (int i = 0; i < 3; ++i) {
        std::wstring dir = scratch + kPathSep + L"covers-review" + std::to_wstring(i);
        CreateDirectoryW(dir.c_str(), nullptr);
        DeleteFileW((dir + kPathSep + L"cover.jpg").c_str());
        proposals[(size_t)i].album.dir = dir;
        proposals[(size_t)i].album.tracks = {(TrackId)(10 + i)};
        proposals[(size_t)i].album.album = "Album " + std::to_string(i);
        proposals[(size_t)i].cover.image = Jpeg();
    }
    auto choices = coverfetch::CheckedChoices(proposals, {true, false, true});
    auto result = coverfetch::SaveToFolders(choices, false);
    g.Add(choices.size() == 2 && result.written == 2 && result.failed == 0, "two of three checked, two written");
    g.Add(Exists(proposals[0].album.dir + kPathSep + L"cover.jpg") && !Exists(proposals[1].album.dir + kPathSep + L"cover.jpg") &&
              Exists(proposals[2].album.dir + kPathSep + L"cover.jpg"),
          "the unchecked album's folder is untouched");
    g.Add(result.changed == std::vector<TrackId>{10, 12}, "the changed tracks are those of the written albums");
    g.Add(coverfetch::CheckedChoices(proposals, {false, false, false}).empty() &&
              coverfetch::CheckedChoices(proposals, {true}).size() == 1,
          "nothing checked writes nothing, and a short list never reaches past its end");
    return g;
}

inline Group Generations() {
    Group g{"stale results: a newer search drops what an older one sends"};
    online::Generation generation;
    g.Add(!generation.Accepts(0), "an untagged result is never applied");
    uint64_t first = generation.Next();
    g.Add(generation.Accepts(first), "the current search's result is applied");
    uint64_t second = generation.Next();
    g.Add(!generation.Accepts(first) && generation.Accepts(second), "after a new search the old result is dropped");
    return g;
}

// Embeds a cover into copies of `media` (formats the tag writer supports) as one journal, then
// undoes it. The copies must already exist; `journal` is an empty folder for the undo record.
inline Group EmbedUndo(const std::vector<std::wstring>& copies, const std::wstring& journalDir) {
    Group g{"embedded covers: one undo record restores every file"};
    std::vector<std::string> before;
    for (const auto& path : copies) before.push_back(Read(path));
    TagEdit edit;
    edit.cover = Jpeg();
    TagJournal journal;
    bool captured = true;
    for (const auto& path : copies) {
        journal.files.emplace_back();
        captured = captured && CaptureTagUndo(path, edit, journal.files.back());
    }
    std::wstring error, file;
    bool saved = captured && SaveTagJournal(journalDir, journal, error);
    bool written = saved;
    for (const auto& path : copies) written = written && WriteTags(path, edit, error);
    bool embedded = written;
    for (const auto& path : copies) {
        std::string art;
        embedded = embedded && ReadEmbeddedArt(path, art) && art == Jpeg();
    }
    g.Add(embedded, "the cover is embedded in every file");
    uint32_t count = 0;
    TagJournal back;
    bool loaded = FindNewestTagJournal(journalDir, file, count) && count == copies.size() && LoadTagJournal(file, back) &&
                  back.files.size() == copies.size();
    g.Add(loaded, "a single undo record covers every file");
    bool restored = loaded;
    for (const auto& undo : back.files) restored = restored && WriteTags(undo.path, undo.old, error);
    for (size_t i = 0; i < copies.size(); ++i) {
        std::string art;
        std::string name = ToUtf8(FileNameOf(copies[i]));
        g.Add(restored && !(ReadEmbeddedArt(copies[i], art) && !art.empty()), "undo removes the cover from " + name);
        // An MP3's ID3v2 block may keep the padding the write added; everything after it, and every
        // byte of the other formats, must come back exactly.
        auto body = [](const std::string& bytes) {
            if (bytes.size() < 10 || bytes.compare(0, 3, "ID3")) return bytes;
            size_t size = 10;
            for (int k = 6; k < 10; ++k) size += (size_t)((unsigned char)bytes[(size_t)k] & 0x7F) << (7 * (9 - k));
            return size <= bytes.size() ? bytes.substr(size) : std::string();
        };
        std::string after = Read(copies[i]);
        g.Add(restored && !after.empty() && body(after) == body(before[i]),
              "undo leaves " + name + " byte-identical outside its ID3 padding (" + std::to_string(before[i].size()) +
                  " bytes before, " + std::to_string(after.size()) + " after)");
    }
    if (loaded) DeleteTagJournal(file);
    return g;
}

inline Group Lyrics() {
    Group g{"lyrics replies and scoring: synced first, another song never"};
    using online::LyricsSource;
    const std::string synced = "[00:01.00] First line of the song\n[00:04.50] Second line of the song\n"
                               "[00:08.00] Third line of the song";
    auto lrclib = online::ParseLrcLib(
        R"({"id":1,"trackName":"Blue Train","artistName":"John Coltrane","albumName":"Blue Train","duration":643,)"
        R"("instrumental":false,"plainLyrics":"First line of the song\nSecond line of the song\nThird line of the song",)"
        R"("syncedLyrics":"[00:01.00] First line of the song\n[00:04.50] Second line of the song\n[00:08.00] Third line of the song"})");
    g.Add(lrclib.size() == 1 && lrclib[0].synced && lrclib[0].text == synced && lrclib[0].title == "Blue Train" &&
              lrclib[0].source == LyricsSource::LrcLib,
          "LrcLib prefers the synced lyrics");
    auto plain = online::ParseLrcLib(
        R"([{"trackName":"Song","artistName":"A","plainLyrics":"Only plain words here","syncedLyrics":null},)"
        R"({"trackName":"Interlude","artistName":"A","instrumental":true,"plainLyrics":null,"syncedLyrics":null},)"
        R"({"trackName":"Empty","artistName":"A","plainLyrics":"   ","syncedLyrics":""}])");
    g.Add(plain.size() == 1 && !plain[0].synced && plain[0].text == "Only plain words here",
          "LrcLib falls back to plain lyrics and leaves out instrumental and empty entries");
    g.Add(online::ParseLrcLib(R"({"code":404,"name":"TrackNotFound","message":"Failed to find specified track"})").empty() &&
              online::ParseLrcLib(R"({"trackName":)").empty(),
          "LrcLib not-found and malformed replies");
    online::LyricsQuery q{"John Coltrane", "Blue Train", "Blue Train", 643};
    auto ovh = online::ParseLyricsOvh(R"({"lyrics":"Line one\r\nLine two\r\nLine three"})", q);
    g.Add(ovh.size() == 1 && ovh[0].text == "Line one\nLine two\nLine three" && ovh[0].artist == "John Coltrane" &&
              ovh[0].source == LyricsSource::LyricsOvh,
          "lyrics.ovh credits the asked-for song and drops carriage returns");
    g.Add(online::ParseLyricsOvh(R"({"error":"No lyrics found"})", q).empty() && online::ParseLyricsOvh("not json", q).empty(),
          "lyrics.ovh error and malformed replies");
    online::LyricsFound f{LyricsSource::LrcLib, "john coltrane", "BLUE TRAIN", "Blue Train", synced, true, 0};
    g.Add(online::LyricsScore(q, f) == 2.5, "artist, album and title match and long text: 2.5");
    f.text = "short";
    g.Add(online::LyricsScore(q, f) == 1.5, "short text loses the length point");
    online::LyricsFound other{LyricsSource::LrcLib, "Miles Davis", "Kind of Blue", "So What", synced, true, 0};
    g.Add(online::LyricsScore(q, other) == -0.5, "artist and title both differ: -1.5");
    online::LyricsFound best;
    g.Add(!online::BestLyrics(q, {other}, best), "another song's lyrics are never used");
    online::LyricsFound sameArtist{LyricsSource::LrcLib, "John Coltrane", "Blue Train", "Moment's Notice", synced, true, 0};
    g.Add(!online::BestLyrics(q, {sameArtist}, best), "the artist's other song is not used either");
    online::LyricsFound plainOvh = ovh.empty() ? online::LyricsFound{} : ovh[0];
    plainOvh.text = "A plain verse that is long enough to count as real lyrics for this song.";
    online::LyricsFound timed{LyricsSource::LrcLib, "John Coltrane", "", "Blue Train", synced, true, 0};
    g.Add(online::BestLyrics(q, {plainOvh, timed}, best) && best.synced && best.source == LyricsSource::LrcLib,
          "synced lyrics win over plain ones");
    // Edition tags match loosely, and duration proximity breaks ties / rejects mismatched live versions.
    online::LyricsFound remaster{LyricsSource::LrcLib, "John Coltrane", "", "Blue Train (2012 Remaster)", synced, true, 0, 645};
    online::LyricsFound liveLong{LyricsSource::LrcLib, "John Coltrane", "Blue Train", "Blue Train", synced, true, 0, 900};
    g.Add(online::BestLyrics(q, {liveLong, remaster}, best) && best.duration == 645,
          "loose edition title matches and wildly different synced durations are rejected");
    online::LyricsFound closeDur{LyricsSource::LrcLib, "John Coltrane", "", "Blue Train", synced, true, 0, 642};
    online::LyricsFound fartherDur{LyricsSource::LrcLib, "John Coltrane", "", "Blue Train", synced, true, 0, 654};
    g.Add(online::BestLyrics(q, {fartherDur, closeDur}, best) && best.duration == 642,
          "closer duration wins ties between synced LrcLib search results");
    return g;
}

inline Group LrcWrite(const std::wstring& scratch) {
    Group g{".lrc files: atomic, never over an existing one"};
    std::wstring dir = scratch + kPathSep + L"lyrics-write";
    CreateDirectoryW(dir.c_str(), nullptr);
    std::wstring audio = dir + kPathSep + L"01 Song.flac", lrc = dir + kPathSep + L"01 Song.lrc", error;
    DeleteFileW(lrc.c_str());
    g.Add(online::WriteLrcFile(audio, "[00:01.00] words", error) == online::FolderWrite::Written &&
              Read(lrc) == "[00:01.00] words",
          "a new .lrc holds exactly the lyrics");
    g.Add(online::WriteLrcFile(audio, "other words", error) == online::FolderWrite::Exists && Read(lrc) == "[00:01.00] words",
          "an existing .lrc stays byte-identical");
    g.Add(!Exists(lrc + L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp"), "no temporary file is left behind");
    g.Add(online::WriteLrcFile(dir + kPathSep + L"noextension", "words", error) == online::FolderWrite::Failed,
          "a path without a file extension is refused");
    return g;
}

inline Group Artist() {
    Group g{"artist info: one unambiguous artist, links and the article"};
    const char* one = R"j({"artists":[{"id":"5b11f4ce-a62d-471e-81fc-a69a8278c7da","name":"Nirvana","score":100},)j"
                      R"j({"id":"aaaaaaaa-1111-2222-3333-444444444444","name":"Nirvana Tribute","score":95},)j"
                      R"j({"id":"bbbbbbbb-1111-2222-3333-444444444444","name":"NIRVANA","score":60}]})j";
    g.Add(online::ParseArtistSearch(one, "nirvana") == "5b11f4ce-a62d-471e-81fc-a69a8278c7da",
          "the one confident artist with exactly this name is chosen");
    const char* two = R"j({"artists":[{"id":"5b11f4ce-a62d-471e-81fc-a69a8278c7da","name":"Nirvana","score":100},)j"
                      R"j({"id":"cccccccc-1111-2222-3333-444444444444","name":"Nirvana","score":100}]})j";
    g.Add(online::ParseArtistSearch(two, "Nirvana").empty(), "two artists of that name are ambiguous: nothing is chosen");
    g.Add(online::ParseArtistSearch(R"j({"artists":[{"id":"5b11f4ce-a62d-471e-81fc-a69a8278c7da","name":"Nirvana UK","score":100}]})j",
                                    "Nirvana").empty(),
          "a different name is never chosen");
    g.Add(online::ParseArtistSearch(R"j({"artists":[{"id":"../x","name":"Nirvana","score":100}]})j", "Nirvana").empty() &&
              online::ParseArtistSearch(R"j({"artists":[)j", "Nirvana").empty() &&
              online::ParseArtistSearch(R"j({"artists":[]})j", "Nirvana").empty(),
          "bad ids, malformed and empty replies");
    online::ArtistInfo info;
    bool parsed = online::ParseArtistLookup(
        R"j({"id":"5b11f4ce-a62d-471e-81fc-a69a8278c7da","name":"Nirvana","relations":[)j"
        R"j({"type":"wikidata","url":{"resource":"https://www.wikidata.org/wiki/Q11649"}},)j"
        R"j({"type":"official homepage","url":{"resource":"https://www.nirvana.com/"}},)j"
        R"j({"type":"wikipedia","url":{"resource":"https://de.wikipedia.org/wiki/Nirvana_(US-amerikanische_Band)"}},)j"
        R"j({"type":"social network","url":{"resource":"javascript:alert(1)"}}]})j", info);
    g.Add(parsed && info.name == "Nirvana" && info.wikidata == "Q11649" && info.official == "https://www.nirvana.com/" &&
              info.wikipedia.empty() && info.musicbrainz == "https://musicbrainz.org/artist/5b11f4ce-a62d-471e-81fc-a69a8278c7da",
          "the lookup keeps web links only, and the English Wikipedia only");
    online::ArtistInfo bad;
    g.Add(!online::ParseArtistLookup(R"j({"id":"x","name":"Nirvana"})j", bad) &&
              online::ParseArtistLookup(R"j({"id":"5b11f4ce-a62d-471e-81fc-a69a8278c7da","name":"N"})j", bad) && bad.official.empty(),
          "a lookup without a usable id fails; one without relations has no links");
    g.Add(online::ParseWikidataTitle(R"j({"entities":{"Q11649":{"id":"Q11649","sitelinks":{"enwiki":{"site":"enwiki","title":"Nirvana (band)"}}}}})j",
                                     "Q11649") == "Nirvana (band)" &&
              online::ParseWikidataTitle(R"j({"entities":{"Q11649":{"sitelinks":{}}}})j", "Q11649").empty(),
          "Wikidata gives the English article's title, or nothing");
    std::string extract, page;
    g.Add(online::ParseWikipediaSummary(R"j({"type":"standard","title":"Nirvana (band)","extract":"Nirvana was an American rock band.",)j"
                                        R"j("content_urls":{"desktop":{"page":"https://en.wikipedia.org/wiki/Nirvana_(band)"}}})j",
                                        extract, page) &&
              extract == "Nirvana was an American rock band." && page == "https://en.wikipedia.org/wiki/Nirvana_(band)",
          "the summary's text and page");
    g.Add(!online::ParseWikipediaSummary(R"j({"type":"disambiguation","extract":"Nirvana may refer to:"})j", extract, page) &&
              !online::ParseWikipediaSummary("<html>", extract, page),
          "a disambiguation page or a malformed reply gives no summary");
    return g;
}

// Pasted or dropped text: a data: URL holds the image itself; anything but an image address is
// refused without a request (an https address would be downloaded, so none is tried here).
inline Group TextImages() {
    Group g{"pasted text: data: URLs give their image, other text none"};
    online::Cancel cancel;
    std::string image;
    const std::string png64 = "iVBORw0KGgoAAAANSUhEUgAAAAgAAAAICAIAAABLbSncAAAACXBIWXMAAAABAAAAAQBPJcTWAAAAFElEQVR4nGM8lWLIgA2wYBUd"
                              "tBIAHKIBfT5NcXIAAAAASUVORK5CYII=";
    g.Add(online::ImageFromText("  data:image/png;base64," + png64 + "\r\n", cancel, image) == online::TextImage::Got &&
              image == Png(),
          "a base64 PNG data: URL, with spaces around it, gives the PNG byte for byte");
    g.Add(online::ImageFromText("data:image/png;base64,bm90IGFuIGltYWdl", cancel, image) == online::TextImage::Failed &&
              image.empty(),
          "a data: URL holding something else is refused");
    g.Add(online::ImageFromText("data:image/svg+xml,<svg/>", cancel, image) == online::TextImage::Failed,
          "a data: URL that isn't base64 is refused");
    g.Add(online::ImageFromText("Blue Train cover", cancel, image) == online::TextImage::NotImage && image.empty(),
          "plain text isn't an image");
    g.Add(online::ImageFromText("http://example.com/cover.jpg", cancel, image) == online::TextImage::Failed,
          "a plain http address is refused");
    return g;
}

// The user's own upload tool: it names a cover Discord can show, and its output is read defensively because it is
// somebody else's program.
inline Group CoverUpload() {
    Group g{"cover upload: the user's own tool turns a local image into an address Discord can show"};
#ifdef _WIN32
    const std::wstring prints = L"cmd.exe /c echo https://example.com/cover.png";
    const std::wstring silent = L"cmd.exe /c exit 0";
    const std::wstring unsafe = L"cmd.exe /c echo http://example.com/cover.png";
#else
    const std::wstring prints = L"echo https://example.com/cover.png";
    const std::wstring silent = L"true";
    const std::wstring unsafe = L"echo http://example.com/cover.png";
#endif
    coverupload::SetCommand(prints);
    g.Add(coverupload::Configured() && coverupload::Run(L"/covers/image.png") == "https://example.com/cover.png",
          "the address the tool prints is taken, whatever it prints after it");
    coverupload::SetCommand(silent);
    g.Add(coverupload::Run(L"/covers/image.png").empty(), "a tool that prints no address yields none");
    coverupload::SetCommand(unsafe);
    g.Add(coverupload::Run(L"/covers/image.png").empty(), "an address Discord cannot render is refused");
    coverupload::SetCommand(L"");
    g.Add(!coverupload::Configured() && coverupload::Run(L"/covers/image.png").empty(),
          "with no command configured nothing runs at all");
    return g;
}

// Custom covers: per track, kept once per image, persisted, restored, and unused images removed.
inline Group CustomCovers(const std::wstring& scratch) {
    Group g{"custom covers: shown per track, persisted, restored without touching the tracks"};
    const wchar_t sep = kPathSep;
    std::wstring data = scratch + sep + L"custom-covers", covers = data + sep + L"covers";
    for (const wchar_t* name : {L"covers.txt", L"covers.txt.tmp"}) DeleteFileW((covers + sep + name).c_str());
    CreateDirectoryW(data.c_str(), nullptr);
    std::wstring a = data + sep + L"Album" + sep + L"01 One.flac", b = data + sep + L"Album" + sep + L"02 Two.flac",
                 c = data + sep + L"Album" + sep + L"03 Three.flac";
    customcover::Start(data);
    CreateDirectoryW(covers.c_str(), nullptr);
    const std::string planted = std::string("1\npreset.jpg\t") + ToUtf8(c) + "\n";
    g.Add(backup::WriteBytes(covers + sep + L"covers.txt", planted) &&
              customcover::ImageFor(c) == covers + sep + L"preset.jpg" && customcover::Count({c}) == 1,
          "a covers.txt written after startup is read on the first lookup");
    g.Add(customcover::Clear({c}) == 1 && customcover::ImageFor(a).empty() && customcover::Count({a, b, c}) == 0,
          "no track starts with a custom cover");
    std::wstring error;
    g.Add(customcover::Set({a, b}, Jpeg(), error), "a JPEG is given to two tracks");
    std::wstring jpg = customcover::ImageFor(a);
    g.Add(!jpg.empty() && jpg == customcover::ImageFor(b) && Read(jpg) == Jpeg() && customcover::ImageFor(c).empty(),
          "both tracks show one stored copy of it; the third keeps its own");
#ifdef _WIN32
    std::wstring upper = a;
    for (wchar_t& ch : upper) ch = (wchar_t)towupper(ch);
    g.Add(customcover::ImageFor(upper) == jpg, "Windows paths match without case");
#endif
    g.Add(customcover::Set({b}, Png(), error), "one track then gets a PNG");
    std::wstring png = customcover::ImageFor(b);
    g.Add(png != jpg && Read(png) == Png() && customcover::ImageFor(a) == jpg && Exists(jpg),
          "only that track changes; the JPEG stays for the other");
    g.Add(!customcover::Set({c}, "not an image, only some text pretending", error) && !error.empty() &&
              customcover::ImageFor(c).empty(),
          "something that isn't an image is refused and nothing changes");
    g.Add(customcover::Set({std::wstring(L"bad\tpath")}, Jpeg(), error) && customcover::Count({L"bad\tpath"}) == 0,
          "a path the list can't hold is left out");
    customcover::Start(data);
    g.Add(customcover::ImageFor(a) == jpg && customcover::ImageFor(b) == png && customcover::Count({a, b, c}) == 2,
          "the choices are read back after a restart");
    g.Add(customcover::Set({a}, Png(), error) && customcover::ImageFor(a) == png && !Exists(jpg),
          "an image no track uses any more is deleted");
    g.Add(customcover::Clear({a, c}) == 1 && customcover::ImageFor(a).empty() && Exists(png),
          "restoring one track keeps the image the other still uses");
    g.Add(customcover::Clear({b}) == 1 && !Exists(png) && Read(covers + sep + L"covers.txt") == "1\n" &&
              !Exists(covers + sep + L"covers.txt.tmp"),
          "restoring the last one removes the image and leaves an empty list behind");
    // The address a downloaded cover came from travels with it, for the Discord status; a picture the user picked
    // from a file has none, and an address Discord could not render is not kept.
    const std::string address = "https://e-cdns-images.dzcdn.net/images/cover/abc/1000x1000-000000-80-0-0.jpg";
    g.Add(customcover::Set({a}, Jpeg(), error, address) && customcover::SourceUrlFor(a) == FromUtf8(address) &&
              customcover::SourceUrlFor(b).empty(),
          "a downloaded cover keeps the address it came from, for the track given it");
    g.Add(customcover::Set({b}, Png(), error, "http://example.com/insecure.png") && customcover::SourceUrlFor(b).empty(),
          "an address Discord could not take is not kept; the cover still is");
    customcover::Start(data);
    g.Add(customcover::SourceUrlFor(a) == FromUtf8(address) && customcover::SourceUrlFor(b).empty(),
          "the address is read back after a restart");
    g.Add(customcover::Clear({a, b}) == 2 && customcover::SourceUrlFor(a).empty(),
          "restoring the covers forgets their addresses too");
    customcover::Start(L"");  // nothing else in the test run sees these choices
    return g;
}

// The Discord status's cover lookup: stores' edition notes and credits compare loosely, and a track with no album
// finds its song's album cover.
inline Group CoverAddresses() {
    Group g{"cover addresses: loose names and song searches"};
    using online::LooseTitle;
    g.Add(LooseTitle("Abbey Road (Remastered)") == LooseTitle("abbey road") &&
          LooseTitle("Rumours [2004 Remaster]") == "rumours" &&
          LooseTitle("Back in Black - 2003 Remaster") == "back in black", "edition notes are left out");
    g.Add(LooseTitle("Simon & Garfunkel") == LooseTitle("Simon and Garfunkel") &&
          LooseTitle("Don't Stop Me Now") == LooseTitle("Dont Stop Me Now") &&
          LooseTitle("AC/DC") == LooseTitle("AC DC"), "\"&\", apostrophes and punctuation do not matter");
    g.Add(LooseTitle("Daft Punk feat. Pharrell Williams") == "daft punk", "a featured artist is left out");
    g.Add(LooseTitle("Pumpkin Waltz (1 hour)") == "pumpkin waltz" && LooseTitle("(untitled)") == "(untitled)" &&
          LooseTitle("Mr. Brightside - The Killers") == "mr brightside the killers",
          "a title of nothing but notes keeps them, and a dash without an edition note stays");
    g.Add(LooseTitle("Sigur R\xC3\xB3s") == "sigur r\xC3\xB3s" && LooseTitle("Abbey Road") != LooseTitle("Let It Be"),
          "accented letters stay and different names differ");
    auto deezer = online::ParseDeezerTracks(
        R"({"data":[{"title":"Pumpkin Waltz","artist":{"name":"Peter Palmer"},"album":{"title":"Autumn",)"
        R"("cover_xl":"https://cdn-images.dzcdn.net/images/cover/x/1000x1000.jpg"}},)"
        R"({"title":"No Art","artist":{"name":"A"},"album":{"title":"B"}}]})");
    g.Add(deezer.size() == 1 && deezer[0].title == "Pumpkin Waltz" && deezer[0].album == "Autumn" &&
          deezer[0].artist == "Peter Palmer" && deezer[0].width == 1000 && deezer[0].url.ends_with("1000x1000.jpg"),
          "Deezer song results carry their album's cover; ones without art are left out");
    auto itunes = online::ParseItunesTracks(
        R"({"resultCount":1,"results":[{"trackName":"Song","artistName":"Artist","collectionName":"Album",)"
        R"("artworkUrl100":"https://is1-ssl.mzstatic.com/image/thumb/a/100x100bb.jpg"}]})");
    g.Add(itunes.size() == 1 && itunes[0].title == "Song" && itunes[0].url.ends_with("/1200x1200bb.jpg"),
          "iTunes song results ask for the 1200-pixel artwork");
    g.Add(online::ParseDeezerTracks(R"({"error":{"code":4}})").empty() && online::ParseItunesTracks("not json").empty(),
          "an error or malformed reply yields nothing");
    return g;
}

// Artist info's discography: MusicBrainz's release groups, sorted by year, and which of them the
// library already has.
inline Group Discography() {
    Group g{"discography: an artist's albums and EPs, and the ones the library has"};
    const char* page =
        R"j({"release-group-count":250,"release-groups":[)j"
        R"j({"id":"1b022e01-4da6-387b-8658-8678046e4cef","title":"Nevermind","primary-type":"Album","secondary-types":[],"first-release-date":"1991-09-24"},)j"
        R"j({"id":"f1afec0b-26dd-3db5-9aa1-c91229a74a24","title":"Bleach","primary-type":"Album","first-release-date":"1989-06-15"},)j"
        R"j({"id":"2e1b2a6c-3d4f-4c5d-8e9f-0a1b2c3d4e5f","title":"MTV Unplugged\tin New York","primary-type":"Album","secondary-types":["Live"],"first-release-date":"1994-11"},)j"
        R"j({"id":"3e1b2a6c-3d4f-4c5d-8e9f-0a1b2c3d4e5f","title":"Hormoaning","primary-type":"EP","first-release-date":""},)j"
        R"j({"id":"../../../etc/passwd/aaaaaaaaaaaaaaaaaaa","title":"Bad id","primary-type":"Album"},)j"
        R"j({"id":"4e1b2a6c-3d4f-4c5d-8e9f-0a1b2c3d4e5f","title":"","primary-type":"Album"}]})j";
    int total = 0;
    auto groups = online::ParseReleaseGroups(page, &total);
    g.Add(total == 250 && groups.size() == 4, "valid entries are kept, a bad id or an empty title is not, and the total is read");
    g.Add(groups.size() == 4 && groups[0].type == "Album" && groups[0].year == 1991 && groups[2].type == "Live" &&
              groups[2].year == 1994 && groups[2].title == "MTV Unplugged in New York" && groups[3].type == "EP" &&
              groups[3].year == 0,
          "a secondary type names the kind, an unknown date has no year, and control characters become spaces");
    online::SortReleaseGroups(groups);
    g.Add(groups.size() == 4 && groups[0].title == "Bleach" && groups[1].title == "Nevermind" && groups[3].title == "Hormoaning",
          "earliest first, an unknown year last");
    Library lib;
    auto add = [&](const wchar_t* path, const char* artist, const char* albumArtist, const char* album) {
        TrackId id = lib.Add(path);
        lib[id].artist = lib.Intern(artist);
        lib[id].albumArtist = lib.Intern(albumArtist);
        lib[id].album = lib.Intern(album);
    };
    add(L"C:\\music\\a.flac", "Nirvana", "", "Nevermind (Deluxe Edition)");
    add(L"C:\\music\\b.flac", "Nirvana", "", "Nevermind (Deluxe Edition)");
    add(L"C:\\music\\c.flac", "Kurt Cobain", "NIRVANA", "Hormoaning");
    add(L"C:\\music\\d.flac", "Nirvana UK", "", "Bleach");
    add(L"C:\\music\\e.flac", "Nirvana", "", "");
    auto owned = online::LibraryAlbumsBy(lib, "Nirvana");
    g.Add(owned.size() == 2, "the library's albums by the artist or album artist, each once, and no namesake's");
    online::MarkOwned(groups, owned);
    g.Add(groups.size() == 4 && !groups[0].owned && groups[1].owned && !groups[2].owned && groups[3].owned,
          "an edition note doesn't hide an owned album, and another artist's album of the same title isn't counted");
    g.Add(!groups.empty() && groups[0].Url() == "https://musicbrainz.org/release-group/f1afec0b-26dd-3db5-9aa1-c91229a74a24",
          "a release group opens its MusicBrainz page");
    g.Add(online::ParseReleaseGroups("<html>", &total).empty() && total == 0 &&
              online::ParseReleaseGroups(R"j({"release-groups":{}})j").empty() && online::LibraryAlbumsBy(lib, "").empty(),
          "a malformed reply gives nothing; an empty artist owns nothing");
    {
        Library trackLib;
        auto addT = [&](const wchar_t* path, const char* artist, const char* album, uint8_t disc, uint16_t no,
                        uint8_t flags = Track::kInLibrary) {
            TrackId id = trackLib.Add(path);
            trackLib[id].artist = trackLib.Intern(artist);
            trackLib[id].album = trackLib.Intern(album);
            trackLib[id].disc = disc;
            trackLib[id].trackNo = no;
            trackLib[id].flags = flags;
            return id;
        };
        const TrackId d2 = addT(L"C:\\m\\2-01.flac", "Nirvana", "Nevermind", 2, 1);
        const TrackId d1b = addT(L"C:\\m\\1-02.flac", "Nirvana", "Nevermind", 1, 2);
        const TrackId d1a = addT(L"C:\\m\\1-01.flac", "Nirvana", "Nevermind", 1, 1);
        addT(L"C:\\m\\gone.flac", "Nirvana", "Nevermind", 1, 3, Track::kInLibrary | Track::kMissing);
        addT(L"C:\\m\\dlx.flac", "Nirvana", "Nevermind (Deluxe Edition)", 1, 1);
        const auto albumTracks = online::LibraryAlbumTracks(trackLib, "Nirvana", "Nevermind");
        g.Add(albumTracks.size() == 3 && albumTracks[0] == d1a && albumTracks[1] == d1b && albumTracks[2] == d2,
              "owned album tracks sort by disc and track, prefer exact album title, and skip missing tracks");
    }

    // Paging: 250 release groups over three pages. A page that fails leaves the list incomplete, so it
    // is not cached as the whole discography.
    auto pageOf = [](int offset, int count, int total) {
        std::string body = "{\"release-group-count\":" + std::to_string(total) + ",\"release-groups\":[";
        for (int i = 0; i < count; ++i) {
            char id[40];
            snprintf(id, sizeof id, "00000000-0000-0000-0000-%012d", offset + i);
            body += std::string(i ? "," : "") + "{\"id\":\"" + id + "\",\"title\":\"T" + std::to_string(offset + i) +
                    "\",\"primary-type\":\"Album\"}";
        }
        return body + "]}";
    };
    std::vector<online::ReleaseGroup> paged;
    bool complete = false;
    std::vector<int> asked;
    bool reached = online::CollectReleaseGroups(
        [&](int offset, std::string& body) {
            asked.push_back(offset);
            body = pageOf(offset, std::min(100, 250 - offset), 250);
            return true;
        },
        paged, complete);
    g.Add(reached && complete && paged.size() == 250 && asked == std::vector<int>{0, 100, 200},
          "every page of a long discography is asked for once and the list is complete");
    reached = online::CollectReleaseGroups(
        [&](int offset, std::string& body) {
            if (offset >= 100) return false;
            body = pageOf(offset, 100, 250);
            return true;
        },
        paged, complete);
    g.Add(reached && !complete && paged.size() == 100, "a later page that fails leaves the list marked incomplete");
    reached = online::CollectReleaseGroups([](int, std::string&) { return false; }, paged, complete);
    g.Add(!reached && !complete && paged.empty(), "no page at all is not an answer");
    reached = online::CollectReleaseGroups(
        [&](int offset, std::string& body) {
            body = pageOf(offset, 0, 0);
            return true;
        },
        paged, complete);
    g.Add(reached && complete && paged.empty(), "an artist with no albums is a complete, empty answer");
    reached = online::CollectReleaseGroups(
        [&](int offset, std::string& body) {
            body = pageOf(offset, 100, 1000);
            return true;
        },
        paged, complete);
    g.Add(reached && complete && paged.size() == 300, "at most 300 are asked for");
    return g;
}

// Tagging a whole album from MusicBrainz (album_tagger.h): the search and release replies, matching
// local tracks by title, duration and position, ranking pressings, and the edits proposed.
inline Group AlbumTagger() {
    using namespace albumtag;
    Group g{"album tagger"};
    const auto found = ParseReleaseSearch(R"({"releases":[
        {"id":"11111111-1111-4111-8111-111111111111","score":100,"title":"Two Sides","date":"2005-01-03",
         "country":"GB","track-count":4,"artist-credit":[{"name":"Ann","joinphrase":" & "},{"artist":{"name":"Bo"}}],
         "release-group":{"id":"aaaaaaaa-1111-4111-8111-111111111111"},"label-info":[{"label":{"name":"Rough"}}],
         "media":[{"format":"CD"},{"format":"CD"}]},
        {"id":"not-an-id","score":99,"title":"Two Sides"},
        {"id":"22222222-2222-4222-8222-222222222222","score":80,"title":"Two Sides","track-count":5}]})");
    g.Add(found.size() == 2 && found[0].artist == "Ann & Bo" && found[0].score == 100 && found[0].trackCount == 4 &&
              found[0].label == "Rough" && found[0].format == "CD" && found[0].discs == 2 &&
              found[0].groupId == "aaaaaaaa-1111-4111-8111-111111111111" && found[1].trackCount == 5,
          "search replies give each release's credit, score, size, label and format, and skip bad ids");

    // Two discs of two tracks; the second track takes its length from the recording, the third its
    // artist from the release's credit.
    auto releaseJson = [](const char* id, const char* group, int shift) {
        return std::string(R"({"id":")") + id + R"(","title":"Two Sides","date":"2005-01-03","artist-credit":[{"name":"Ann"}],
            "release-group":{"id":")" + group + R"("},"label-info":[{"label":{"name":"Rough"}}],"media":[
            {"position":1,"format":"CD","tracks":[
              {"position":1,"title":"Opening","length":)" + std::to_string(200000 + 1000 * shift) + R"(,"artist-credit":[{"name":"Ann"}]},
              {"position":2,"title":"Second Song","length":null,"recording":{"length":)" + std::to_string(181000 + 1000 * shift) + R"(}}]},
            {"position":2,"format":"CD","tracks":[
              {"position":1,"title":"Flip","length":)" + std::to_string(240000 + 1000 * shift) + R"j(},
              {"position":2,"title":"Last One (Live)","length":)j" +std::to_string(300000 + 1000 * shift) + R"(}]}]})";
    };
    Release right, wrong, other;
    const bool parsed = ParseRelease(releaseJson("11111111-1111-4111-8111-111111111111", "aaaaaaaa-1111-4111-8111-111111111111", 0), right) &&
                        ParseRelease(releaseJson("33333333-3333-4333-8333-333333333333", "aaaaaaaa-1111-4111-8111-111111111111", 30), wrong) &&
                        ParseRelease(releaseJson("44444444-4444-4444-8444-444444444444", "bbbbbbbb-1111-4111-8111-111111111111", 0), other);
    g.Add(parsed && right.tracks.size() == 4 && right.discs == 2 && right.tracks[1].seconds == 181 &&
              right.tracks[2].disc == 2 && right.tracks[2].position == 1 && right.tracks[2].discTracks == 2 &&
              right.tracks[2].artist == "Ann" && right.tracks[3].title == "Last One (Live)",
          "a release lookup gives every disc's tracks with positions, lengths and credits");

    // The local album: out of order, one title spelled differently, one track the release lacks.
    std::vector<LocalTrack> local(5);
    local[0] = {1, "flip", "Ann", "Two Sides", "", "2005", "", "", "", 1, 0, 0, 0, 241.4};
    local[1] = {2, "Opening", "Ann", "Two Sides", "", "2004", "", "", "", 1, 0, 0, 0, 199.0};
    local[2] = {3, "Last One", "Ann", "Two Sides", "", "", "", "", "", 4, 0, 0, 0, 300.2};
    local[3] = {4, "Second Song", "Ann", "Two Sides", "Ann", "2005-01-03", "Rough", right.id, right.groupId, 2, 2, 1, 2, 181.0};
    local[4] = {5, "Hidden Bonus", "Ann", "Two Sides", "", "", "", "", "", 9, 0, 0, 0, 30.0};
    const Match all = MatchRelease(local, right);
    const std::vector<LocalTrack> album(local.begin(), local.begin() + 4);
    const Match m = MatchRelease(album, right);
    g.Add(all.pick == std::vector<int>{2, 0, 3, 1, -1} && m.timed == 4 && m.close == 4 && m.confidence >= kConfident &&
              all.confidence < kConfident,
          "local tracks find their release tracks by title, length and position; a stray track finds none and "
          "makes the match less certain");

    SearchResult ranked;
    ranked.candidates = {{wrong, MatchRelease(album, wrong)}, {right, m}};
    Rank(ranked);
    g.Add(ranked.confident && ranked.candidates[0].release.id == right.id &&
              ranked.candidates[1].match.confidence < m.confidence,
          "lengths pick the right pressing of a release");
    SearchResult tied;
    tied.candidates = {{right, m}, {other, MatchRelease(album, other)}};
    Rank(tied);
    g.Add(!tied.confident, "two release groups that match equally well are left for the listener to choose");

    std::vector<Change> changes;
    const auto edits = Propose(local, right, all, &changes);
    auto changed = [&](size_t track, const std::string& field, const std::string& after) {
        return std::any_of(changes.begin(), changes.end(),
                           [&](const Change& c) { return c.track == track && c.field == field && c.after == after; });
    };
    const TagEdit* flip = edits.empty() ? nullptr : &edits[0].second;
    g.Add(edits.size() == 3 && edits[0].first == 1 && flip && flip->title == std::optional<std::string>("Flip") &&
              flip->disc == std::optional<uint32_t>(2) && flip->discTotal == std::optional<uint32_t>(2) && !flip->date &&
              flip->musicBrainzRelease == std::optional<std::string>(right.id) && changed(1, "Date", "2005-01-03") &&
              changed(2, "Title", "Last One (Live)") && changed(2, "Track", "2") && changed(0, "Album artist", "Ann") &&
              std::none_of(edits.begin(), edits.end(), [](const auto& e) { return e.first == 4 || e.first == 5; }),
          "proposals change only what differs, keep a date already in the release's year, and skip unmatched tracks");

    // Sidecar EAC/XLD rip log and CUE sheet disc-id parsing, plus exact disc-id Search on untagged tracks.
    const std::string eacLog =
        "Exact Audio Copy V1.6\r\n"
        "TOC of the extracted CD\r\n"
        "     Track |   Start  |  Length  | Start sector | End sector \r\n"
        "    ---------------------------------------------------------\r\n"
        "        1  |  0:00.00 |  3:20.00 |         0    |    14999   \r\n"
        "        2  |  3:20.00 |  3:00.00 |     15000    |    28499   \r\n"
        "        3  |  9:00.00 |  2:00.00 |     40500    |    49499   \r\n";  // Enhanced CD data track after session gap
    DiscLayout logLayout;
    const bool logOk = ParseRipLogLayout(eacLog, logLayout);
    // Same TOC as UTF-16 LE with BOM (EAC default on Windows).
    std::string utf16Log = "\xFF\xFE";
    for (char ch : eacLog) { utf16Log += ch; utf16Log += '\0'; }
    DiscLayout utf16Layout;
    const bool utf16Ok = ParseRipLogLayout(utf16Log, utf16Layout);
    const std::string cueSingle =
        "FILE \"album.flac\" WAVE\r\n"
        "  TRACK 01 AUDIO\r\n"
        "    INDEX 01 00:00:00\r\n"
        "  TRACK 02 AUDIO\r\n"
        "    INDEX 01 03:20:00\r\n";
    DiscLayout cueLayout;
    const bool cueOk = ParseCueLayout(cueSingle, {200.0, 180.0}, cueLayout);
    g.Add(logOk && utf16Ok && cueOk && logLayout.tracks == 2 && logLayout.discId == utf16Layout.discId &&
              logLayout.discId == cueLayout.discId && logLayout.tocParam == "1+2+28650+150+15150",
          "EAC/XLD rip logs (UTF-8 and UTF-16 LE, ignoring Enhanced CD data session) and CUE sheets produce the exact MusicBrainz disc id");

    std::vector<LocalTrack> untagged(2);
    untagged[0] = {10, "", "", "", "", "", "", "", "", 1, 0, 0, 0, 200.0};
    untagged[1] = {11, "", "", "", "", "", "", "", "", 2, 0, 0, 0, 180.0};
    online::Cancel cancel;
    std::string hitUrl;
    const std::string discReply =
        "{\"releases\":[{\"id\":\"aaaaaaaa-aaaa-4aaa-aaaa-aaaaaaaaaaaa\",\"title\":\"Exact Pressing\",\"date\":\"2005\","
        "\"artist-credit\":[{\"name\":\"Ann\"}],\"media\":[{\"position\":1,\"track-count\":2,\"discs\":[{\"id\":\"" +
        logLayout.discId +
        "\"}],\"tracks\":[{\"position\":1,\"title\":\"Opening\",\"length\":200000},"
        "{\"position\":2,\"title\":\"Second\",\"length\":180000}]}]}]}";
    const SearchResult byDisc = Search(
        untagged, cancel,
        [&](const std::string& url) -> online::Reply {
            hitUrl = url;
            return {200, discReply};
        },
        &logLayout);
    g.Add(byDisc.byDiscId && byDisc.candidates.size() == 1 &&
              byDisc.candidates[0].release.title == "Exact Pressing" &&
              hitUrl.find("/ws/2/discid/" + logLayout.discId + "?toc=" + logLayout.tocParam) != std::string::npos,
          "Search uses the sidecar disc id before title/artist search and matches even untagged rips");
    return g;
}

// Release Radar: the artists worth checking, their recent releases, owned filtering and the album
// tracklist behind one, all from canned MusicBrainz replies.
inline Group ReleaseRadar() {
    Group g{"release radar: top artists, recent releases, owned albums and a tracklist"};
    Library lib;
    auto add = [&](const wchar_t* path, const char* artist, const char* albumArtist, unsigned plays, bool heart) {
        TrackId id = lib.Add(path);
        lib[id].artist = lib.Intern(artist);
        lib[id].albumArtist = lib.Intern(albumArtist);
        lib[id].flags |= Track::kInLibrary;
        lib[id].playCount = plays;
        lib.SetFavorite(id, heart);
    };
    add(L"C:\\m\\a.flac", "Nirvana", "", 5, true);
    add(L"C:\\m\\b.flac", "Nirvana", "", 1, false);
    add(L"C:\\m\\c.flac", "Blur", "", 7, false);
    add(L"C:\\m\\d.flac", "Guest", "Host", 9, false);
    auto top = radar::TopArtists(lib, 4);
    g.Add(top.size() == 3 && top[0].name == "Nirvana" && top[0].weight == 12 && top[1].name == "Host" &&
              top[1].weight == 9 && top[2].name == "Blur",
          "hearts weigh most, plays add, and a track counts for its album artist");

    std::tm when{};
    when.tm_year = 2026 - 1900;
    when.tm_mon = 10;
    when.tm_mday = 21;
    when.tm_hour = 12;
    g.Add(radar::SinceDate(std::mktime(&when), 6) == "2026-05-01" && radar::SinceDate(std::mktime(&when), 0) == "2026-11-01",
          "the window starts at the first of the month, the given number of months back");

    auto fetch = [](const std::string& url) {
        online::Reply reply;
        reply.status = 200;
        if (url.find("/ws/2/artist?") != std::string::npos) {
            reply.body = R"j({"artists":[{"id":"5b11f4ce-a62d-471e-81fc-a69a8278c7da","name":"Nirvana","score":100}]})j";
        } else if (url.find("release-group?artist=") != std::string::npos) {
            reply.body =
                R"j({"release-group-count":3,"release-groups":[)j"
                R"j({"id":"11111111-1111-1111-1111-111111111111","title":"New One","primary-type":"Album","first-release-date":"2026-10-01"},)j"
                R"j({"id":"22222222-2222-2222-2222-222222222222","title":"Old One","primary-type":"Album","first-release-date":"1991-09-24"},)j"
                R"j({"id":"33333333-3333-3333-3333-333333333333","title":"Soon","primary-type":"EP","first-release-date":"2026-05"}]})j";
        } else {
            reply.status = 0;
        }
        return reply;
    };
    online::Cancel cancel;
    std::vector<radar::Item> recent;
    g.Add(radar::RecentReleases("Nirvana", "2026-01-01", recent, cancel, fetch) && recent.size() == 2 &&
              recent[0].title == "New One" && recent[1].title == "Soon" &&
              recent[0].groupId == "11111111-1111-1111-1111-111111111111",
          "only releases first out inside the window, newest first");
    recent.clear();
    g.Add(radar::RecentReleases("Nobody", "2026-01-01", recent, cancel, fetch) && recent.empty(),
          "an artist MusicBrainz does not know by that exact name has nothing to offer");
    std::vector<radar::Item> items{{"Nirvana", "1", "New One", "Album", "2026-10-01"},
                                   {"Nirvana", "2", "Old One (Deluxe Edition)", "Album", "1991-09-24"}};
    radar::MarkOwned(items, {"old one"});
    g.Add(!items[0].owned && items[1].owned, "an owned album is recognised through an edition note");

    radar::Item item{"Nirvana", "11111111-1111-1111-1111-111111111111", "New One", "Album", "2026-10-01"};
    const char* browse =
        R"j({"releases":[)j"
        R"j({"id":"44444444-4444-4444-4444-444444444444","title":"New One","date":"2026-10-01","artist-credit":[{"name":"Nirvana","joinphrase":""}],"media":[{"position":1,"track-count":2,"tracks":[{"position":1,"number":"1","title":"First","length":180000},{"position":2,"number":"2","title":"Second","length":210000}]}]},)j"
        R"j({"id":"55555555-5555-5555-5555-555555555555","title":"New One","date":"2026-10-02","artist-credit":[{"name":"Nirvana","joinphrase":""}],"media":[{"position":1,"track-count":3,"tracks":[{"position":1,"number":"1","title":"First","length":180000},{"position":2,"number":"2","title":"Second","length":210000},{"position":3,"number":"3","title":"Third","length":240000}]}]}]})j";
    radar::Album album;
    g.Add(radar::ParseAlbum(browse, item, album) && album.title == "New One" && album.releaseId ==
                  "55555555-5555-5555-5555-555555555555" && album.tracks.size() == 3 &&
              album.tracks[0].title == "First" && album.tracks[1].position == 2 && album.tracks[2].durationSec == 240,
          "the fullest official tracklist is the album, with positions and lengths");
    radar::Album fetched;
    g.Add(radar::FetchAlbum(item, fetched, cancel, [browse](const std::string& url) {
              online::Reply reply;
              if (url.find("ws/2/release?release-group=") == std::string::npos) return reply;
              reply.status = 200;
              reply.body = browse;
              return reply;
          }) && fetched.tracks.size() == 3 &&
              fetched.groupId == "11111111-1111-1111-1111-111111111111",
          "the album's tracklist is read from the release-group browse");

    // Multi-disc conversion to WebFetchTrackList and fallback when status=official has no releases.
    const char* multiBrowse =
        R"j({"releases":[{"id":"66666666-6666-6666-6666-666666666666","title":"Double","date":"2025-04-10","artist-credit":[{"name":"Mira","joinphrase":""}],)j"
        R"j("media":[{"position":1,"tracks":[{"position":1,"title":"Side A","length":150000}]},)j"
        R"j({"position":2,"tracks":[{"position":1,"title":"Side B","length":200000},{"position":2,"title":"Outro","length":90000}]}]}]})j";
    radar::Item multiItem{"Mira", "22222222-2222-2222-2222-222222222222", "Double", "Album", "2025-04-10"};
    radar::Album multi;
    int browseCalls = 0;
    g.Add(radar::FetchAlbum(multiItem, multi, cancel, [multiBrowse, &browseCalls](const std::string& url) {
              ++browseCalls;
              online::Reply reply;
              reply.status = 200;
              reply.body = url.find("status=official") != std::string::npos ? R"j({"releases":[]})j" : multiBrowse;
              return reply;
          }) && browseCalls == 2 && multi.discs == 2 && multi.tracks.size() == 3,
          "when status=official returns nothing, FetchAlbum falls back to any release in the group");
    const WebFetchTrackList list = radar::AlbumToWebFetchList(multi);
    g.Add(!list.playlist && list.title == "Double" && list.albumArtist == "Mira" && list.date == "2025-04-10" &&
              list.releaseId == "66666666-6666-6666-6666-666666666666" &&
              list.releaseGroupId == "22222222-2222-2222-2222-222222222222" && list.tracks.size() == 3 &&
              list.tracks[0].site == "musicbrainz" && list.tracks[0].discNo == 1 && list.tracks[0].discTotal == 2 &&
              list.tracks[0].trackTotal == 1 && list.tracks[1].discNo == 2 && list.tracks[1].trackNo == 1 &&
              list.tracks[1].trackTotal == 2 &&
              list.tracks[0].artworkUrl == "https://coverartarchive.org/release/66666666-6666-6666-6666-666666666666/front-500",
          "AlbumToWebFetchList preserves disc/track totals, date, MusicBrainz ids and Cover Art Archive URL");
    return g;
}

inline Group Discovery() {
    Group g{"discover outside my library"};
    const auto relations = discovery::ParseArtistRelations(
        R"j({"relations":[)j"
        R"j({"type":"member of band","artist":{"id":"bbbbbbbb-1111-4111-8111-111111111111","name":"Related"}},)j"
        R"j({"type":"url","url":{"resource":"https://example.test"}},)j"
        R"j({"type":"member of band","artist":{"id":"bbbbbbbb-1111-4111-8111-111111111111","name":"Related"}}]})j");
    g.Add(relations.size() == 1 && relations[0].name == "Related" && relations[0].mbid ==
              "bbbbbbbb-1111-4111-8111-111111111111",
          "artist relations keep a related artist once and leave URL rows out");

    discovery::Snapshot owned;
    owned.Add("Seed Artist", "Owned Album", "Owned Song");
    g.Add(owned.HasArtist("seed artist") && owned.HasAlbum("Seed Artist", "Owned Album") &&
              owned.HasTrack("seed artist", "owned song") && !owned.HasArtist("Related"),
          "the library snapshot compares artists, albums and songs loosely");
    g.Add(discovery::ChooseRelatedArtist(relations, owned) == 0,
          "a related artist the library does not have is offered");

    std::vector<online::ReleaseGroup> groups = {
        {"cccccccc-1111-4111-8111-111111111111", "Owned Album", "Album", 2001, "2001-01-01", false},
        {"11111111-1111-4111-8111-111111111111", "New Album", "Album", 2024, "2024-05-01", false},
        {"22222222-1111-4111-8111-111111111111", "A Single", "Single", 2023, "2023-01-01", false},
    };
    g.Add(discovery::ChooseRelease(groups, "Seed Artist", owned) == 1,
          "an unowned album comes before a single, and an owned album is never offered");

    radar::Album album;
    album.title = "New Album";
    album.artist = "Seed Artist";
    album.releaseId = "dddddddd-1111-4111-8111-111111111111";
    album.tracks = {{"Owned Song", "Seed Artist", 1, 1, 200},
                    {"Fresh Song", "Seed Artist", 1, 2, 240},
                    {"Intro", "Seed Artist", 1, 3, 12}};
    g.Add(discovery::ChooseTrack(album, "Seed Artist", owned) == 1,
          "a song the library has, and a scrap under 20 seconds, are not offered");
    g.Add(discovery::ShouldDiscover(true, true, true, false, false, discovery::kFirstAfter) &&
              !discovery::ShouldDiscover(true, true, true, false, false, discovery::kFirstAfter - 1) &&
              !discovery::ShouldDiscover(false, true, true, false, false, 99),
          "discovery waits a couple of local tracks and stays off until the preference, radio and playback agree");
    return g;
}

inline Group OnlineSearch() {
    Group g{"unified online search: query check, parsers, dedupe, library filter, fallback and cache"};
    g.Add(!online::SearchableQuery(L"a") && online::SearchableQuery(L"ab") &&
              !online::SearchableQuery(L"missing:artist") && online::SearchableQuery(L"  hi  "),
          "SearchableQuery requires two non-space characters and skips missing:* filters");
    g.Add(online::NormalizeSearchQuery(L"  Hello   World  ") == "Hello World",
          "NormalizeSearchQuery trims and collapses whitespace");

    const auto dz = online::ParseDeezerSearchTracks(
        R"({"data":[)"
        R"({"id":101,"title":"Midnight City","duration":243,"artist":{"name":"M83"},"album":{"id":301,"title":"Hurry Up","cover_medium":"https://cdn.example/c.jpg"}},)"
        R"({"id":102,"title":"Bad Art","duration":180,"artist":{"name":"M83"},"album":{"title":"X","cover_medium":"http://insecure.example/c.jpg"}},)"
        R"({"id":103,"title":"","duration":100,"artist":{"name":"Nobody"}}]})");
    g.Add(dz.size() == 2 && dz[0].source == "deezer" && dz[0].id == "101" && dz[0].albumId == 301 &&
              dz[0].title == "Midnight City" && dz[0].artist == "M83" && dz[0].album == "Hurry Up" &&
              dz[0].artworkUrl == "https://cdn.example/c.jpg" && dz[0].durationSec == 243 &&
              dz[1].artworkUrl.empty(),
          "ParseDeezerSearchTracks parses metadata, albumId, drops insecure artwork URLs and skips empty titles");

    const auto it = online::ParseItunesSearchTracks(
        R"({"resultCount":2,"results":[)"
        R"({"kind":"song","trackId":201,"collectionId":401,"trackName":"Intro","artistName":"The xx","collectionName":"xx","trackTimeMillis":127920,"artworkUrl100":"https://is1.example/100x100bb.jpg"},)"
        R"({"kind":"music-video","trackId":202,"trackName":"Clip","artistName":"The xx"}]})");
    g.Add(it.size() == 1 && it[0].source == "itunes" && it[0].id == "201" && it[0].albumId == 401 &&
              it[0].durationSec == 128 && it[0].artworkUrl == "https://is1.example/600x600bb.jpg",
          "ParseItunesSearchTracks keeps songs, collectionId, and upgrades artwork to 600x600");

    const auto yts = online::FromYouTubeCandidates({yt::Candidate{"yt1", "Sunset", "Mira - Topic", 195}});
    g.Add(yts.size() == 1 && yts[0].source == "youtube" && yts[0].id == "yt1" && yts[0].durationSec == 195,
          "FromYouTubeCandidates keeps id, artist, title and length");

    std::vector<online::SearchTrack> merged{
        {"youtube", "y1", "Midnight City", "M83", "", "", 243},
        {"deezer", "101", "Midnight City (Remastered)", "m83", "Hurry Up", "https://cdn.example/c.jpg", 243},
        {"itunes", "201", "Wait", "M83", "Hurry Up", "", 343},
    };
    online::DedupeSearchTracks(merged, 2);
    g.Add(merged.size() == 2 && merged[0].source == "deezer",
          "DedupeSearchTracks collapses loose title duplicates and keeps richer provider metadata");

    import::OwnedIndex owned;
    owned.Add("M83", "Wait", L"C:\\Music\\wait.flac");
    online::FilterUnownedTracks(merged, owned);
    g.Add(merged.size() == 1 && merged[0].id == "101",
          "FilterUnownedTracks removes tracks already in the library");

    online::ClearSearchCache();
    online::Cancel cancel;
    int fetches = 0;
    const char* dzJson =
        R"({"data":[{"id":501,"title":"Unowned Song","duration":200,"artist":{"name":"Artist A"},"album":{"title":"Album A"}},)"
        R"({"id":502,"title":"Wait","duration":343,"artist":{"name":"M83"},"album":{"title":"Hurry Up"}}]})";
    auto fetchDz = [&](const std::string& url) {
        ++fetches;
        online::Reply r;
        if (url.find("api.deezer.com") != std::string::npos) {
            r.status = 200;
            r.body = dzJson;
        }
        return r;
    };
    auto r1 = online::SearchTracks("artist a song", owned, cancel, 15, fetchDz, {});
    auto r2 = online::SearchTracks("  Artist A  Song ", owned, cancel, 15, fetchDz, {});
    g.Add(r1.ok && !r1.fromCache && r1.tracks.size() == 1 && r1.tracks[0].id == "501" && r2.ok && r2.fromCache &&
              r2.tracks.size() == 1 && fetches == 2,
          "SearchTracks filters owned songs and hits the LRU cache on repeated queries");

    const auto dzAlb = online::ParseDeezerSearchAlbums(
        R"({"data":[{"id":1035417912,"title":"Reality Awaits","nb_tracks":9,"record_type":"album","cover_big":"https://cdn.example/ra.jpg","artist":{"name":"The Strokes"}}]})");
    g.Add(dzAlb.size() == 1 && dzAlb[0].isAlbum && dzAlb[0].albumId == 1035417912 &&
              dzAlb[0].title == "Reality Awaits" && dzAlb[0].artist == "The Strokes" &&
              dzAlb[0].trackCount == 9 && dzAlb[0].artworkUrl == "https://cdn.example/ra.jpg",
          "ParseDeezerSearchAlbums parses album results with trackCount and artwork");

    const auto itAlb = online::ParseItunesSearchAlbums(
        R"({"results":[{"wrapperType":"collection","collectionId":626609911,"collectionName":"Reality Awaits","artistName":"Purple Fog Side","trackCount":9,"artworkUrl100":"https://is1.example/100x100bb.jpg"}]})");
    g.Add(itAlb.size() == 1 && itAlb[0].isAlbum && itAlb[0].albumId == 626609911 &&
              itAlb[0].title == "Reality Awaits" && itAlb[0].artist == "Purple Fog Side" &&
              itAlb[0].artworkUrl == "https://is1.example/600x600bb.jpg",
          "ParseItunesSearchAlbums parses iTunes album results");

    std::vector<online::SearchTrack> albumAndSong{
        {"deezer", "album:1", "Is This It", "The Strokes", "Is This It", "", 0, 1, 11, true},
        {"deezer", "11", "Is This It", "The Strokes", "Is This It", "", 150, 1},
    };
    online::DedupeSearchTracks(albumAndSong, 10);
    import::OwnedIndex ownedTitle;
    ownedTitle.Add("The Strokes", "Is This It", L"C:\\Music\\isthisit.flac");
    online::FilterUnownedTracks(albumAndSong, ownedTitle);
    g.Add(albumAndSong.size() == 1 && albumAndSong[0].isAlbum,
          "DedupeSearchTracks and FilterUnownedTracks keep albums distinct from same-named tracks");

    online::ClearSearchCache();
    auto fetchAlbumMatch = [](const std::string& url) {
        online::Reply r;
        if (url.find("api.deezer.com/search/track") != std::string::npos) {
            r.status = 200;
            r.body = R"({"data":[{"id":901,"title":"Reality Awaits","duration":180,"artist":{"name":"Other Artist"},"album":{"id":801,"title":"Other Album"}}]})";
        } else if (url.find("api.deezer.com/search/album") != std::string::npos) {
            r.status = 200;
            r.body = R"({"data":[{"id":1035417912,"title":"Reality Awaits","nb_tracks":9,"record_type":"album","cover_big":"https://cdn.example/ra.jpg","artist":{"name":"The Strokes"}}]})";
        } else if (url == "https://api.deezer.com/album/1035417912/tracks?limit=15") {
            r.status = 200;
            r.body = R"({"data":[{"id":4170333132,"title":"Psycho Shit","duration":160,"artist":{"name":"The Strokes"}},{"id":4170333142,"title":"Dine N'Dash","duration":185,"artist":{"name":"The Strokes"}}]})";
        }
        return r;
    };
    auto rAlb = online::SearchTracks("Reality Awaits", owned, cancel, 15, fetchAlbumMatch, {});
    g.Add(rAlb.ok && rAlb.tracks.size() >= 4 && rAlb.tracks[1].isAlbum &&
              rAlb.tracks[1].title == "Reality Awaits" && rAlb.tracks[1].artist == "The Strokes" &&
              rAlb.tracks[2].title == "Psycho Shit" && rAlb.tracks[2].album == "Reality Awaits",
          "SearchTracks surfaces matching albums and expands their tracks when track search missed them");

    online::ClearSearchCache();
    auto fetchItunes = [](const std::string& url) {
        online::Reply r;
        if (url.find("api.deezer.com") != std::string::npos) {
            r.status = 200;
            r.body = R"({"data":[]})";
            return r;
        }
        if (url.find("itunes.apple.com") != std::string::npos) {
            r.status = 200;
            r.body = R"({"resultCount":1,"results":[{"kind":"song","trackId":88,"trackName":"Fallback Song","artistName":"Artist B","collectionName":"B","trackTimeMillis":180000}]})";
        }
        return r;
    };
    auto rIt = online::SearchTracks("fallback query itunes", owned, cancel, 15, fetchItunes, {});
    g.Add(rIt.ok && rIt.tracks.size() == 1 && rIt.tracks[0].source == "itunes" && rIt.tracks[0].id == "88",
          "SearchTracks falls back from empty Deezer to iTunes");

    online::ClearSearchCache();
    auto rYt = online::SearchTracks(
        "fallback query yt", owned, cancel, 15, [](const std::string&) { return online::Reply{}; },
        [](const std::string&, const std::atomic<bool>&, std::vector<yt::Candidate>& out, std::string&) {
            out.push_back({"yt99", "YT Fallback", "Artist C", 210});
            return true;
        });
    g.Add(rYt.ok && rYt.tracks.size() == 1 && rYt.tracks[0].source == "youtube" && rYt.tracks[0].id == "yt99",
          "SearchTracks falls back to YouTube when Deezer and iTunes are unavailable");

    cancel.Stop();
    auto rCancel = online::SearchTracks("cancelled query", owned, cancel, 15, fetchItunes, {});
    g.Add(!rCancel.ok && rCancel.tracks.empty(), "cancelled SearchTracks stops immediately");
    online::ClearSearchCache();

    // Intent classification for Spotify-style discovery queries without false positives on real titles.
    const auto qRap = online::AnalyzeSearchQuery("rap songs");
    const auto q80s = online::AnalyzeSearchQuery("best rock music from 1980s");
    const auto qChart = online::AnalyzeSearchQuery("top songs");
    const auto qArtist = online::AnalyzeSearchQuery("best Queen songs");
    const auto qSimilar = online::AnalyzeSearchQuery("songs like Daft Punk");
    const auto qSimilar2 = online::AnalyzeSearchQuery("music similar to Radiohead");
    const auto qActivity = online::AnalyzeSearchQuery("songs to cry to");
    const auto qRealAlbum = online::AnalyzeSearchQuery("Songs About Jane");
    const auto qRealTrack = online::AnalyzeSearchQuery("Rock With You");
    const auto qDirect = online::AnalyzeSearchQuery("Bohemian Rhapsody");
    g.Add(qRap.intent == online::SearchIntent::Browse && qRap.topic == "rap" && qRap.playlistQuery == "rap hits" &&
              q80s.intent == online::SearchIntent::Browse && q80s.decade == 1980 && q80s.topic == "80s rock" &&
              q80s.playlistQuery == "80s rock" && qChart.intent == online::SearchIntent::Chart &&
              qArtist.intent == online::SearchIntent::ArtistTop && qArtist.topic == "queen" &&
              qSimilar.intent == online::SearchIntent::Similar && qSimilar.topic == "daft punk" &&
              qSimilar2.intent == online::SearchIntent::Similar && qSimilar2.topic == "radiohead" &&
              qActivity.intent == online::SearchIntent::Browse && qActivity.topic == "cry" &&
              qRealAlbum.intent == online::SearchIntent::Direct && qRealTrack.intent == online::SearchIntent::Direct &&
              qDirect.intent == online::SearchIntent::Direct,
          "AnalyzeSearchQuery classifies genre/decade/chart/artist/similar/activity queries without misclassifying real titles");

    // Thumbnail URL downsizing keeps browsing lightweight while keeping full-res artworkUrl for tags.
    online::SearchTrack thumbDz;
    thumbDz.source = "deezer";
    thumbDz.artworkUrl = "https://cdn-images.dzcdn.net/images/cover/abc/1000x1000-000000-80-0-0.jpg";
    online::SearchTrack thumbIt;
    thumbIt.source = "itunes";
    thumbIt.artworkUrl = "https://is1-ssl.mzstatic.com/image/thumb/a/600x600bb.jpg";
    g.Add(thumbDz.ThumbnailUrl().find("250x250") != std::string::npos &&
              thumbIt.ThumbnailUrl().find("200x200") != std::string::npos,
          "SearchTrack::ThumbnailUrl downsizes Deezer and iTunes cover URLs for grid browsing");

    // Discovery search merges curated playlists by cross-playlist consensus, editorial rank, anti-junk and diversity.
    online::Cancel activeCancel;
    auto fetchDiscovery = [](const std::string& url) {
        online::Reply r;
        r.status = 200;
        if (url.find("/search/playlist") != std::string::npos) {
            r.body = R"({"data":[)"
                     R"({"id":9001,"title":"80s Rock Classics","nb_tracks":60,"user":{"name":"Deezer Rock Editor"}},)"
                     R"({"id":9002,"title":"Best 80s Rock Hits","nb_tracks":50,"user":{"name":"Music Fan"}},)"
                     R"({"id":9003,"title":"80s Rock Karaoke","nb_tracks":40,"user":{"name":"Karaoke Co"}}]})";
            return r;
        }
        if (url.find("/playlist/9001/tracks") != std::string::npos) {
            r.body = R"({"data":[)"
                     R"({"id":1,"title":"Deep Cut One","duration":210,"rank":300000,"artist":{"name":"Spam Band"},"album":{"id":10,"title":"A"}},)"
                     R"({"id":2,"title":"Deep Cut Two","duration":200,"rank":290000,"artist":{"name":"Spam Band"},"album":{"id":10,"title":"A"}},)"
                     R"({"id":3,"title":"Deep Cut Three","duration":205,"rank":280000,"artist":{"name":"Spam Band"},"album":{"id":10,"title":"A"}},)"
                     R"({"id":4,"title":"Livin On A Prayer","duration":249,"rank":920000,"artist":{"name":"Bon Jovi"},"album":{"id":11,"title":"Slippery When Wet"}},)"
                     R"({"id":5,"title":"Karaoke Rock Track","duration":200,"rank":950000,"artist":{"name":"Karaoke Band"},"album":{"id":12,"title":"K"}}]})";
            return r;
        }
        if (url.find("/playlist/9002/tracks") != std::string::npos) {
            r.body = R"({"data":[)"
                     R"({"id":4,"title":"Livin On A Prayer","duration":249,"rank":920000,"artist":{"name":"Bon Jovi"},"album":{"id":11,"title":"Slippery When Wet"}},)"
                     R"({"id":6,"title":"Sweet Child O Mine","duration":356,"rank":900000,"artist":{"name":"Guns N Roses"},"album":{"id":13,"title":"Appetite"}}]})";
            return r;
        }
        r.body = R"({"data":[]})";
        return r;
    };
    auto rDisc = online::SearchTracks("best rock music from 1980s", owned, activeCancel, 15, fetchDiscovery, {});
    const bool consensusFirst = rDisc.ok && rDisc.intent == online::SearchIntent::Browse &&
                                rDisc.modeLabel == "Picks for 80s rock" && rDisc.tracks.size() >= 4 &&
                                rDisc.tracks[0].title == "Livin On A Prayer";
    int spamInTop4 = 0;
    for (size_t i = 0; i < std::min<size_t>(4, rDisc.tracks.size()); ++i)
        if (rDisc.tracks[i].artist == "Spam Band") ++spamInTop4;
    const bool junkDemoted = !rDisc.tracks.empty() && rDisc.tracks.back().title == "Karaoke Rock Track" ||
                             (rDisc.tracks.size() >= 5 && rDisc.tracks[0].title != "Karaoke Rock Track" &&
                              rDisc.tracks[1].title != "Karaoke Rock Track");
    g.Add(consensusFirst && spamInTop4 <= 2 && junkDemoted,
          "SearchTracks discovery ranks cross-playlist consensus first, caps per-artist repeats and demotes karaoke");

    // Chart intent demotes unrequested holiday tracks and dedupes duplicate cover titles.
    online::ClearSearchCache();
    auto fetchChart = [](const std::string& url) {
        online::Reply r;
        r.status = 200;
        if (url.find("/chart/0/tracks") != std::string::npos) {
            r.body = R"({"data":[)"
                     R"({"id":71,"title":"White Christmas","duration":185,"rank":995000,"artist":{"name":"Bing Crosby"},"album":{"id":1,"title":"Holiday"}},)"
                     R"({"id":72,"title":"White Christmas","duration":175,"rank":985000,"artist":{"name":"Dean Martin"},"album":{"id":2,"title":"Holiday"}},)"
                     R"({"id":77,"title":"Chart Topper","duration":195,"rank":920000,"artist":{"name":"Top Star"},"album":{"id":7,"title":"Hit"}}]})";
            return r;
        }
        r.body = R"({"data":[]})";
        return r;
    };
    auto rChart = online::SearchTracks("top songs", owned, activeCancel, 15, fetchChart, {});
    g.Add(rChart.ok && rChart.intent == online::SearchIntent::Chart && rChart.tracks.size() == 2 &&
              rChart.tracks[0].title == "Chart Topper" && rChart.tracks[1].title == "White Christmas",
          "SearchTracks charts demote unrequested holiday songs and collapse duplicate cover titles");

    // Similar artist radio ("songs like Daft Punk") resolves artist id -> radio and surfaces peer artists.
    online::ClearSearchCache();
    auto fetchSimilar = [](const std::string& url) {
        online::Reply r;
        r.status = 200;
        if (url.find("/search/artist") != std::string::npos) {
            r.body = R"({"data":[{"id":27,"name":"Daft Punk"}]})";
            return r;
        }
        if (url.find("/artist/27/radio") != std::string::npos) {
            r.body = R"({"data":[)"
                     R"({"id":1,"title":"One More Time","duration":320,"rank":950000,"artist":{"name":"Daft Punk"},"album":{"id":10,"title":"Discovery"}},)"
                     R"({"id":2,"title":"Harder Better Faster","duration":224,"rank":940000,"artist":{"name":"Daft Punk"},"album":{"id":10,"title":"Discovery"}},)"
                     R"({"id":3,"title":"D.A.N.C.E.","duration":242,"rank":880000,"artist":{"name":"Justice"},"album":{"id":11,"title":"Cross"}},)"
                     R"({"id":4,"title":"Nightcall","duration":258,"rank":870000,"artist":{"name":"Kavinsky"},"album":{"id":12,"title":"OutRun"}}]})";
            return r;
        }
        r.body = R"({"data":[]})";
        return r;
    };
    auto rSim = online::SearchTracks("songs like Daft Punk", owned, activeCancel, 15, fetchSimilar, {});
    g.Add(rSim.ok && rSim.intent == online::SearchIntent::Similar && rSim.modeLabel == "Songs like Daft Punk" &&
              rSim.tracks.size() >= 3 && rSim.tracks[0].artist != "Daft Punk",
          "SearchTracks 'songs like <artist>' uses Deezer artist radio and leads with similar artists");

    // ArtistTop ("best Queen songs") resolves artist id -> /top and /albums cleanly.
    online::ClearSearchCache();
    auto fetchArtistTop = [](const std::string& url) {
        online::Reply r;
        r.status = 200;
        if (url.find("/search/artist") != std::string::npos) {
            r.body = R"({"data":[{"id":412,"name":"Queen"}]})";
            return r;
        }
        if (url.find("/artist/412/top") != std::string::npos) {
            r.body = R"({"data":[{"id":501,"title":"Bohemian Rhapsody","duration":355,"rank":980000,"artist":{"name":"Queen"},"album":{"id":50,"title":"A Night at the Opera"}}]})";
            return r;
        }
        if (url.find("/artist/412/albums") != std::string::npos) {
            r.body = R"({"data":[{"id":50,"title":"A Night at the Opera","nb_tracks":12,"cover_big":"https://cdn.example/queen.jpg"}]})";
            return r;
        }
        r.body = R"({"data":[]})";
        return r;
    };
    auto rArtTop = online::SearchTracks("best Queen songs", owned, activeCancel, 15, fetchArtistTop, {});
    g.Add(rArtTop.ok && rArtTop.intent == online::SearchIntent::ArtistTop &&
              rArtTop.modeLabel == "Top tracks for Queen" && rArtTop.tracks.size() == 2 &&
              rArtTop.tracks[0].title == "Bohemian Rhapsody" && rArtTop.tracks[1].isAlbum,
          "SearchTracks 'best <artist> songs' fetches the artist's real top tracks and albums");

    // iTunes discovery fallback boosts tracks released in the requested decade.
    online::ClearSearchCache();
    auto fetchItunesDecade = [](const std::string& url) {
        online::Reply r;
        if (url.find("api.deezer.com") != std::string::npos) return r;
        if (url.find("itunes.apple.com") != std::string::npos) {
            r.status = 200;
            r.body = R"({"results":[)"
                     R"({"kind":"song","trackId":1,"trackName":"Modern Track","artistName":"New Band","collectionName":"Now","releaseDate":"2023-05-01T07:00:00Z","trackTimeMillis":200000},)"
                     R"({"kind":"song","trackId":2,"trackName":"Back In Black","artistName":"AC/DC","collectionName":"Back In Black","releaseDate":"1980-07-25T07:00:00Z","trackTimeMillis":255000}]})";
        }
        return r;
    };
    auto rDecIt = online::SearchTracks("best rock music from 1980s", owned, activeCancel, 15, fetchItunesDecade, {});
    g.Add(rDecIt.ok && rDecIt.tracks.size() == 2 && rDecIt.tracks[0].title == "Back In Black" &&
              rDecIt.tracks[0].year == 1980,
          "SearchTracks iTunes discovery fallback boosts tracks from the requested decade");
    online::ClearSearchCache();

    // Full album lookup from a search result (Deezer / iTunes direct id and fallback search).
    WebFetchTrackList dzAlbum;
    const bool dzParsed = online::ParseDeezerAlbum(
        R"({"id":301,"title":"Hurry Up","release_date":"2011-10-18","cover_xl":"https://cdn.example/xl.jpg","artist":{"name":"M83"},"tracks":{"data":[{"id":1,"title":"FallbackOnly","duration":100}]}})",
        R"({"data":[{"id":10,"title":"Intro","duration":322,"track_position":1,"disk_number":1,"artist":{"name":"M83"}},)"
        R"({"id":11,"title":"Midnight City","duration":243,"track_position":1,"disk_number":2,"artist":{"name":"M83"}}]})",
        dz[0], dzAlbum);
    g.Add(dzParsed && !dzAlbum.playlist && dzAlbum.title == "Hurry Up" && dzAlbum.albumArtist == "M83" &&
              dzAlbum.date == "2011-10-18" && dzAlbum.tracks.size() == 2 &&
              dzAlbum.tracks[0].discNo == 1 && dzAlbum.tracks[0].discTotal == 2 &&
              dzAlbum.tracks[0].trackNo == 1 && dzAlbum.tracks[0].trackTotal == 1 &&
              dzAlbum.tracks[1].discNo == 2 && dzAlbum.tracks[1].artworkUrl == "https://cdn.example/xl.jpg",
          "ParseDeezerAlbum builds multi-disc WebFetchTrackList with artist, date and cover");

    WebFetchTrackList itAlbum;
    const bool itParsed = online::ParseItunesAlbum(
        R"({"resultCount":3,"results":[)"
        R"({"wrapperType":"collection","collectionId":401,"collectionName":"xx","artistName":"The xx","releaseDate":"2009-08-17T07:00:00Z","artworkUrl100":"https://is1.example/100x100bb.jpg"},)"
        R"({"wrapperType":"track","kind":"song","trackId":201,"trackName":"Intro","artistName":"The xx","collectionName":"xx","trackNumber":1,"trackCount":2,"discNumber":1,"discCount":1,"trackTimeMillis":127920},)"
        R"({"wrapperType":"track","kind":"song","trackId":202,"trackName":"VCR","artistName":"The xx","collectionName":"xx","trackNumber":2,"trackCount":2,"discNumber":1,"discCount":1,"trackTimeMillis":177000}]})",
        it[0], itAlbum);
    g.Add(itParsed && !itAlbum.playlist && itAlbum.title == "xx" && itAlbum.albumArtist == "The xx" &&
              itAlbum.date == "2009-08-17" && itAlbum.tracks.size() == 2 &&
              itAlbum.tracks[0].trackNo == 1 && itAlbum.tracks[1].trackTotal == 2 &&
              itAlbum.tracks[0].artworkUrl == "https://is1.example/600x600bb.jpg",
          "ParseItunesAlbum extracts collection metadata and numbered tracks");

    online::Cancel albumCancel;
    WebFetchTrackList fetchedAlbum;
    std::string albumErr;
    const bool fetchedById = online::FetchSearchAlbum(
        dz[0], albumCancel, fetchedAlbum, albumErr,
        [](const std::string& url) {
            online::Reply r;
            if (url == "https://api.deezer.com/album/301") {
                r.status = 200;
                r.body = R"({"id":301,"title":"Hurry Up","release_date":"2011-10-18","artist":{"name":"M83"},"tracks":{"data":[{"id":101,"title":"Midnight City","duration":243,"artist":{"name":"M83"}}]}})";
            }
            return r;
        });
    g.Add(fetchedById && fetchedAlbum.tracks.size() == 1 && fetchedAlbum.tracks[0].id == "101",
          "FetchSearchAlbum resolves Deezer album by albumId and falls back to /album tracks when /tracks is unavailable");

    online::SearchTrack ytWithAlbum{"youtube", "yt1", "Sunset", "Artist C", "Sunset EP", "", 195};
    const bool fetchedFallback = online::FetchSearchAlbum(
        ytWithAlbum, albumCancel, fetchedAlbum, albumErr,
        [](const std::string& url) {
            online::Reply r;
            if (url.find("itunes.apple.com/search") != std::string::npos) {
                r.status = 200;
                r.body = R"({"results":[{"collectionId":999,"collectionName":"Sunset EP","artistName":"Artist C"}]})";
            } else if (url == "https://itunes.apple.com/lookup?id=999&entity=song&limit=200") {
                r.status = 200;
                r.body = R"({"results":[{"wrapperType":"collection","collectionName":"Sunset EP","artistName":"Artist C"},{"wrapperType":"track","kind":"song","trackId":77,"trackName":"Sunset","artistName":"Artist C","trackNumber":1,"trackTimeMillis":195000}]})";
            }
            return r;
        });
    g.Add(fetchedFallback && fetchedAlbum.title == "Sunset EP" && fetchedAlbum.tracks.size() == 1 &&
              fetchedAlbum.tracks[0].site == "itunes",
          "FetchSearchAlbum falls back to album search when no provider albumId is present");

    online::SearchTrack noAlbum{"youtube", "yt2", "Loose Upload", "Someone", "", "", 120};
    const bool rejectedNoAlbum = !online::FetchSearchAlbum(noAlbum, albumCancel, fetchedAlbum, albumErr) && !albumErr.empty();
    g.Add(rejectedNoAlbum, "FetchSearchAlbum reports an error when the track has no album");

    // In-place Artist page, curated Playlist page, and Home feed parsers (offline canned replies).
    auto mockHomeFetch = [](const std::string& url) {
        online::Reply r;
        r.status = 200;
        if (url.find("/chart/0") != std::string::npos) {
            r.body = R"({"tracks":{"data":[{"id":1,"title":"Starboy","duration":230,"rank":900000,"artist":{"name":"The Weeknd"},"album":{"id":10,"title":"Starboy","cover_medium":"https://cdn.example/s.jpg"}}]},)"
                     R"("albums":{"data":[{"id":10,"title":"Starboy","nb_tracks":18,"release_date":"2016-11-25","cover_medium":"https://cdn.example/s.jpg","artist":{"name":"The Weeknd"}}]},)"
                     R"("playlists":{"data":[{"id":500,"title":"Top Hits","nb_tracks":50,"picture_medium":"https://cdn.example/p.jpg","user":{"name":"Curator"}}]}})";
        } else if (url.find("/search/artist") != std::string::npos) {
            r.body = R"({"data":[{"id":27,"name":"Daft Punk","picture_big":"https://cdn.example/dp.jpg"}]})";
        } else if (url.find("/artist/27/top") != std::string::npos) {
            r.body = R"({"data":[{"id":11,"title":"Digital Love","duration":301,"rank":850000,"artist":{"name":"Daft Punk"},"album":{"id":20,"title":"Discovery","cover_medium":"https://cdn.example/d.jpg"}}]})";
        } else if (url.find("/artist/27/albums") != std::string::npos) {
            r.body = R"({"data":[{"id":20,"title":"Discovery","nb_tracks":14,"release_date":"2001-03-12","cover_medium":"https://cdn.example/d.jpg","artist":{"name":"Daft Punk"}},{"id":21,"title":"Random Access Memories","nb_tracks":13,"release_date":"2013-05-17","cover_medium":"https://cdn.example/ram.jpg","artist":{"name":"Daft Punk"}}]})";
        } else if (url.find("/artist/27/related") != std::string::npos) {
            r.body = R"({"data":[{"id":99,"name":"Justice","picture_medium":"https://cdn.example/j.jpg"}]})";
        } else if (url.find("/artist/99/top") != std::string::npos) {
            r.body = R"({"data":[{"id":901,"title":"D.A.N.C.E.","duration":242,"rank":800000,"artist":{"name":"Justice"},"album":{"id":91,"title":"Cross","cover_medium":"https://cdn.example/c.jpg"}}]})";
        } else if (url.find("/playlist/500") != std::string::npos) {
            r.body = R"({"id":500,"title":"Top Hits","picture_big":"https://cdn.example/p.jpg","creator":{"name":"Curator"},"tracks":{"data":[{"id":1,"title":"Starboy","duration":230,"artist":{"name":"The Weeknd"},"album":{"id":10,"title":"Starboy","cover_medium":"https://cdn.example/s.jpg"}}]}})";
        } else {
            r.status = 404;
        }
        return r;
    };
    online::ArtistProfile prof;
    std::string profErr;
    const bool artistOk = online::FetchArtistProfile("Daft Punk", 0, albumCancel, prof, profErr, mockHomeFetch);
    g.Add(artistOk && prof.id == 27 && prof.pictureUrl == "https://cdn.example/dp.jpg" &&
              prof.topTracks.size() == 1 && prof.albums.size() == 2 && prof.related.size() == 1 &&
              prof.related[0].name == "Justice",
          "FetchArtistProfile resolves artist portrait, top tracks, discography, and related artists");

    online::PlaylistDetail pld;
    std::string plErr;
    const bool plOk = online::FetchOnlinePlaylist(500, albumCancel, pld, plErr, mockHomeFetch);
    g.Add(plOk && pld.title == "Top Hits" && pld.creator == "Curator" && pld.tracks.size() == 1 &&
              pld.tracks[0].title == "Starboy",
          "FetchOnlinePlaylist resolves curated playlist title, creator, cover, and tracks");

    online::HomeFeed hf;
    const bool homeOk = online::FetchHomeFeed({"Daft Punk"}, owned, albumCancel, hf, mockHomeFetch);
    g.Add(homeOk && !hf.chartTracks.empty() && !hf.chartAlbums.empty() && !hf.chartPlaylists.empty() &&
              !hf.newReleases.empty() && hf.newReleases[0].year == 2013 &&
              hf.becauseShelves.size() == 1 && hf.becauseShelves[0].seedArtist == "Daft Punk" &&
              hf.discoverWeekly.size() == 1 && hf.discoverWeekly[0].title == "D.A.N.C.E." && !hf.dailyMix.empty(),
          "FetchHomeFeed populates charts, newest releases, Because you listen to shelves, Daily Mix, and unowned Discover Weekly");

    // Upgraded taste-based HomeFeed filters fan-cover/karaoke junk from releases and Discover Weekly,
    // and boosts multi-seed overlap recommendations.
    auto mockTasteFetch = [](const std::string& url) {
        online::Reply r;
        r.status = 200;
        if (url.find("/search/artist") != std::string::npos && url.find("Daft") != std::string::npos) {
            r.body = R"({"data":[{"id":27,"name":"Daft Punk"}]})";
        } else if (url.find("/search/artist") != std::string::npos && url.find("Kavinsky") != std::string::npos) {
            r.body = R"({"data":[{"id":99,"name":"Kavinsky"}]})";
        } else if (url.find("/artist/27/albums") != std::string::npos) {
            r.body = R"({"data":[{"id":1,"title":"Daft Punk Piano Collections","release_date":"2025-01-01","nb_tracks":10,"artist":{"name":"Daft Punk"}},{"id":2,"title":"Discovery","release_date":"2001-03-12","nb_tracks":14,"artist":{"name":"Daft Punk"}}]})";
        } else if (url.find("/artist/99/albums") != std::string::npos) {
            r.body = R"({"data":[{"id":3,"title":"Reborn","release_date":"2022-03-25","nb_tracks":12,"artist":{"name":"Kavinsky"}}]})";
        } else if (url.find("/artist/27/related") != std::string::npos) {
            r.body = R"({"data":[{"id":88,"name":"Justice"},{"id":99,"name":"Kavinsky"}]})";
        } else if (url.find("/artist/99/related") != std::string::npos) {
            r.body = R"({"data":[{"id":88,"name":"Justice"}]})";
        } else if (url.find("/artist/27/radio") != std::string::npos) {
            r.body = R"({"data":[{"id":701,"title":"Karaoke Hit","duration":200,"rank":990000,"artist":{"name":"Karaoke Co"},"album":{"id":7,"title":"K"}},{"id":702,"title":"Genesis","duration":234,"rank":850000,"artist":{"name":"Justice"},"album":{"id":8,"title":"Cross"}}]})";
        } else if (url.find("/artist/99/radio") != std::string::npos) {
            r.body = R"({"data":[{"id":702,"title":"Genesis","duration":234,"rank":850000,"artist":{"name":"Justice"},"album":{"id":8,"title":"Cross"}},{"id":703,"title":"Midnight City","duration":243,"rank":880000,"artist":{"name":"M83"},"album":{"id":9,"title":"Hurry Up"}}]})";
        } else {
            r.body = R"({"data":[]})";
        }
        return r;
    };
    online::HomeTaste taste;
    taste.topArtists = {"Daft Punk"};
    taste.recentArtists = {"Kavinsky"};
    online::HomeFeed hfTaste;
    const bool tasteOk = online::FetchHomeFeed(taste, owned, albumCancel, hfTaste, mockTasteFetch);
    const bool noPianoJunk = std::none_of(hfTaste.newReleases.begin(), hfTaste.newReleases.end(),
                                          [](const auto& a) { return a.title.find("Piano Collections") != std::string::npos; });
    const bool noKaraokeDw = std::none_of(hfTaste.discoverWeekly.begin(), hfTaste.discoverWeekly.end(),
                                          [](const auto& t) { return t.title.find("Karaoke") != std::string::npos; });
    const bool overlapLeads = !hfTaste.discoverWeekly.empty() && hfTaste.discoverWeekly[0].title == "Genesis";
    const bool seedExcluded = !hfTaste.becauseShelves.empty() &&
                              std::none_of(hfTaste.becauseShelves[0].artists.begin(), hfTaste.becauseShelves[0].artists.end(),
                                           [](const auto& a) { return a.name == "Kavinsky"; });
    g.Add(tasteOk && noPianoJunk && noKaraokeDw && overlapLeads && seedExcluded && !hfTaste.dailyMixSubtitle.empty(),
          "FetchHomeFeed filters junk covers/karaoke, excludes seed artists from related shelves, and ranks multi-seed overlaps first");
    return g;
}

inline Group AutoCoverMissCache(const std::wstring& scratch) {
    Group g{"auto-cover miss cache: persists across restarts and clears when a cover is added"};
    const wchar_t sep = kPathSep;
    std::wstring data = scratch + sep + L"autocover-miss";
    DeleteFileW((data + sep + L"online-cache.txt").c_str());
    DeleteFileW((data + sep + L"online-cache.txt.tmp").c_str());
    CreateDirectoryW(data.c_str(), nullptr);
    online::Start(data);
    std::string key = online::AutoCoverMissKey("C:\\Music\\Daft Punk\\Discovery", "Daft Punk", "Discovery");
    g.Add(!online::HasAutoCoverMiss(key), "an unseen album has no recorded miss");
    online::RememberAutoCoverMiss(key);
    g.Add(online::HasAutoCoverMiss(key), "a missed album is remembered immediately");
    online::Stop();
    online::Start(data);
    g.Add(online::HasAutoCoverMiss(key), "the miss survives a restart");
    online::ClearAutoCoverMiss(key);
    g.Add(!online::HasAutoCoverMiss(key), "clearing removes the miss");
    online::Stop();
    online::Start(data);
    g.Add(!online::HasAutoCoverMiss(key), "the cleared miss stays gone after restart");
    online::Start(L"");
    return g;
}

inline std::vector<Group> All(const std::wstring& scratch) {
    return {Parsers(), Scoring(), Images(), TextImages(), FolderWrites(scratch), CustomCovers(scratch), CoverUpload(),
            Review(scratch), AutoCoverMissCache(scratch),
            Generations(), Lyrics(), LrcWrite(scratch), Artist(), Discography(), CoverAddresses(), AlbumTagger(),
            ReleaseRadar(), Discovery(), OnlineSearch()};
}

}  // namespace metadata_checks
