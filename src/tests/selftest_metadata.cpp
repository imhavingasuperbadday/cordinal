// Online metadata without the network: the shared checks of metadata_checks.h, WIC confirming the
// images the core accepts, and an embedded cover undone through one journal on real FLAC and MP3
// copies. Nothing here opens a connection; the providers are fed canned replies.
#include "selftest_common.h"

#include "metadata_checks.h"

namespace {

void Report(const metadata_checks::Group& group) {
    std::wstring failed;
    for (const auto& f : group.failures) failed += L" | " + FromUtf8(f);
    Check(group.Passed(), L"METADATA %ls (%d cases)%ls", FromUtf8(group.name).c_str(), group.cases, failed.c_str());
}

}  // namespace

void TestMetadata(const std::wstring& media, const std::wstring& scratch) {
    for (const auto& group : metadata_checks::All(scratch)) Report(group);

    // The platform half of image validation: what the core accepts, WIC decodes; what it rejects
    // never gets that far, and WIC alone refuses a truncated PNG too.
    {
        metadata_checks::Group g{"WIC decodes accepted images and refuses broken ones"};
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        auto decode = [](const std::string& bytes, int& w, int& h) {
            ComPtr<IStream> s;
            s.Attach(SHCreateMemStream(reinterpret_cast<const BYTE*>(bytes.data()), (UINT)bytes.size()));
            ArtImage image;
            return s && DecodeImage(s.Get(), 64, image, 100000000, &w, &h) && !image.Empty();
        };
        int w = 0, h = 0;
        g.Add(decode(metadata_checks::Jpeg(), w, h) && w == 16 && h == 12, "the JPEG decodes at its own size");
        g.Add(decode(metadata_checks::Png(), w, h) && w == 8 && h == 8, "the PNG decodes at its own size");
        g.Add(!decode("plain text, no picture in it", w, h), "text is refused");
        Report(g);
    }

    // Every view decodes covers through LoadAlbumArt, so a custom cover shown there is shown
    // everywhere; the tag editor asks for the file's own instead.
    {
        metadata_checks::Group g{"a custom cover comes first wherever art is loaded, but not in the tag editor"};
        std::wstring dir = scratch + L"\\metadata-custom", track = dir + L"\\song.flac";
        DeleteTestFolder(dir);
        CreateDirectoryW(dir.c_str(), nullptr);
        ArtImage art;
        g.Add(!LoadAlbumArt(track, 64, art), "a track without a cover shows none");
        std::wstring error;
        customcover::Start(dir);
        g.Add(customcover::Set({track}, metadata_checks::Jpeg(), error), "a custom cover is chosen");
        g.Add(LoadAlbumArt(track, 64, art) && !art.Empty(), "the track now shows it");
        g.Add(!LoadAlbumArt(track, 64, art, false), "the tag editor still sees what the file holds");
        DeleteFileW(customcover::ImageFor(track).c_str());
        g.Add(!LoadAlbumArt(track, 64, art), "a custom image gone missing falls back to the track's own");
        customcover::Start(L"");
        DeleteTestFolder(dir);
        Report(g);
    }

    testlog::Batch batch(L"METADATA an embedded cover is one undoable edit on FLAC and MP3");
    std::wstring dir = scratch + L"\\metadata-embed", journal = dir + L"\\journal";
    DeleteTestFolder(dir);
    CreateDirectoryW(dir.c_str(), nullptr);
    CreateDirectoryW(journal.c_str(), nullptr);
    std::vector<std::wstring> copies;
    bool ready = true;
    for (const wchar_t* name : {L"sine.flac", L"sine.mp3"}) {
        copies.push_back(dir + L"\\" + name);
        ready = ready && WriteTestBytes(copies.back(), ReadTestBytes(media + L"\\" + name));
    }
    if (!Ready(ready, L"embedding fixtures are copied")) return;
    // The edits come from the same path the dialogs use: one album, its tracks, one image.
    using namespace app;
    coverfetch::Album album;
    for (const auto& path : copies) album.tracks.push_back(g_lib.Add(path));
    album.dir = dir;
    size_t unsupported = 0;
    auto edits = coverfetch::EmbedEdits({{album, metadata_checks::Jpeg()}}, unsupported);
    Check(edits.size() == 2 && unsupported == 0 && edits[0].second.cover == metadata_checks::Jpeg() &&
              !edits[0].second.title && !edits[0].second.artist,
          L"METADATA embedding edits set only the cover, for every track that can hold one");
    Report(metadata_checks::EmbedUndo(copies, journal));
    DeleteTestFolder(dir);

    // Expanding one track of an album gives every track in the album, and saving a custom cover
    // clears any recorded auto-cover miss for that album.
    {
        metadata_checks::Group group{"album cover targets expand to the whole album and clear miss cache on save"};
        std::wstring albumDir = scratch + L"\\album-targets";
        DeleteTestFolder(albumDir);
        CreateDirectoryW(albumDir.c_str(), nullptr);
        std::wstring p1 = albumDir + L"\\01.mp3", p2 = albumDir + L"\\02.mp3", p3 = albumDir + L"\\other.mp3",
                     p4 = albumDir + L"\\loose2.mp3";
        WriteTestBytes(p1, "x");
        WriteTestBytes(p2, "x");
        WriteTestBytes(p3, "x");
        WriteTestBytes(p4, "x");
        Library prevLib = std::move(g_lib);
        g_lib = Library{};
        auto addTrack = [](const std::wstring& path, const char* artist, const char* album) {
            TrackId id = g_lib.Add(path);
            g_lib[id].artist = g_lib.Intern(artist);
            g_lib[id].album = *album ? g_lib.Intern(album) : 0;
            g_lib[id].flags |= Track::kInLibrary;
            return id;
        };
        TrackId t1 = addTrack(p1, "Daft Punk", "Discovery");
        TrackId t2 = addTrack(p2, "Daft Punk", "Discovery");
        TrackId t3 = addTrack(p3, "Daft Punk", "");
        TrackId t4 = addTrack(p4, "", "");
        auto targets = coverfetch::AlbumTargets({t1});
        group.Add(targets.size() == 1 && targets[0].tracks.size() == 2 &&
                      targets[0].tracks[0] == t1 && targets[0].tracks[1] == t2,
                  "selecting one track expands to all tracks in the album");
        auto looseTargets = coverfetch::AlbumTargets({t3});
        group.Add(coverfetch::CoverTracksOf({t3}) == std::vector<TrackId>{t3} &&
                      coverfetch::CoverTracksOf({t3, t4}) == std::vector<TrackId>{t3, t4} &&
                      looseTargets.size() == 1 && looseTargets[0].tracks == std::vector<TrackId>{t3},
                  "a track without an album tag never expands to other untagged tracks in its folder");
        std::vector<coverfetch::Album> autoAlbums;
        std::string missKey;
        group.Add(!coverfetch::AutoCoverTarget(t3, autoAlbums, missKey), "a track without an album tag is skipped");
        group.Add(coverfetch::AutoCoverTarget(t1, autoAlbums, missKey) && autoAlbums.size() == 1 && !missKey.empty(),
                  "an album track builds a valid auto-cover target and miss key");
        online::Start(albumDir);
        customcover::Start(albumDir);
        online::RememberAutoCoverMiss(missKey);
        auto saved = coverfetch::SaveCustom({{targets[0], metadata_checks::Jpeg(), {}}});
        group.Add(saved.written == 1 && saved.changed.size() == 2 && !online::HasAutoCoverMiss(missKey) &&
                      !customcover::ImageFor(p1).empty() &&
                      customcover::ImageFor(p1) == customcover::ImageFor(p2),
                  "saving a cover applies to all tracks in the album and clears the miss");
        auto looseSaved = coverfetch::SaveCustom({{looseTargets[0], metadata_checks::Png(), {}}});
        group.Add(looseSaved.written == 1 && looseSaved.changed == std::vector<TrackId>{t3} &&
                      !customcover::ImageFor(p3).empty() && customcover::ImageFor(p4).empty() &&
                      customcover::ImageFor(p1) != customcover::ImageFor(p3),
                  "saving a custom cover on an untagged track leaves sibling untagged tracks untouched");
        customcover::Start(L"");
        online::Start(L"");
        g_lib = std::move(prevLib);
        DeleteTestFolder(albumDir);
        Report(group);
    }
}
