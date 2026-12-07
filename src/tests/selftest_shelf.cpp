// Self-tests for the 3D Bookshelf, Crate, Disc Tray, Tag Doctor superpowers, `shelf:` search
// filter, and lightweight 3D software renderer (shelf.h, shelf_render.h).
#include "selftest_common.h"
#include "search_query.h"
#include "shelf.h"
#include "shelf_render.h"

namespace {

TrackId AddFakeTrack(Library& lib, const std::wstring& path, const char* title, const char* artist,
                     const char* album, const char* date, const char* genre, const char* grouping,
                     uint32_t trackNo, uint32_t discNo = 1, uint32_t durationMs = 200000, Codec codec = Codec::FLAC) {
    TrackId id = lib.Add(path);
    Track& t = lib[id];
    t.flags |= Track::kInLibrary;
    if (title && *title) t.title = lib.Intern(title);
    if (artist && *artist) t.artist = lib.Intern(artist);
    if (album && *album) t.album = lib.Intern(album);
    if (date && *date) t.date = lib.Intern(date);
    if (genre && *genre) t.genre = lib.Intern(genre);
    if (grouping && *grouping) t.grouping = lib.Intern(grouping);
    t.trackNo = (uint16_t)trackNo;
    t.disc = (uint8_t)discNo;
    t.durationMs = durationMs;
    t.codec = codec;
    return id;
}

}  // namespace

void TestShelf(const std::wstring& scratch) {
    testlog::Group group(L"shelf");
    CreateDirectoryW(scratch.c_str(), nullptr);

    // 1. Atomic shelves.ini round-trip & custom shelf deduplication
    {
        shelf::ShelfStore store;
        store.groupBy = shelf::GroupBy::Decade;
        store.style = shelf::VisualStyle::Spines3D;
        store.showCrate = false;
        store.showTray = true;
        store.trayCapacityMin = 74;
        bool added1 = shelf::AddCustomShelf(store, L"Game OSTs");
        bool addedDup = shelf::AddCustomShelf(store, L"game osts");
        bool added2 = shelf::AddCustomShelf(store, L"Late Night");
        bool saved = shelf::SaveStore(scratch, store);
        shelf::ShelfStore loaded = shelf::LoadStore(scratch);
        Check(added1 && !addedDup && added2 && saved &&
                  loaded.groupBy == shelf::GroupBy::Decade &&
                  loaded.style == shelf::VisualStyle::Spines3D &&
                  !loaded.showCrate && loaded.showTray && loaded.trayCapacityMin == 74 &&
                  loaded.customShelves.size() == 2 &&
                  loaded.customShelves[0] == L"Game OSTs" &&
                  loaded.customShelves[1] == L"Late Night",
              L"Shelf: custom shelves and preferences round-trip atomically through shelves.ini");
    }

    // 2. Bookcase grouping (Custom, Artist, Decade, Format) & Crate buckets
    Library lib;
    TrackId t1 = AddFakeTrack(lib, L"C:\\music\\ost\\01.flac", "Field of Hopes", "Toby Fox", "Deltarune Ch1",
                              "2018", "Soundtrack", "Game OSTs", 1, 1, 160000, Codec::FLAC);
    TrackId t2 = AddFakeTrack(lib, L"C:\\music\\ost\\02.flac", "Rude Buster", "Toby Fox", "Deltarune Ch1",
                              "2018", "Soundtrack", "Game OSTs", 2, 2, 175000, Codec::FLAC);
    TrackId t3 = AddFakeTrack(lib, L"C:\\music\\jazz\\mix.mp3", "Cottage Cafe (Official Audio) (1)", "", "",
                              "", "", "", 0, 0, 5400000, Codec::MP3);  // 90m loose mix with junk suffix
    TrackId t4 = AddFakeTrack(lib, L"C:\\music\\loose\\a.mp3", "Deltarune - Big Shot [HD]", "", "",
                              "", "", "", 0, 0, 145000, Codec::MP3);
    TrackId t5 = AddFakeTrack(lib, L"C:\\music\\loose\\b.mp3", "Deltarune - Smart Race (Lyrics)", "", "",
                              "", "", "", 0, 0, 130000, Codec::MP3);
    TrackId t6 = AddFakeTrack(lib, L"C:\\music\\rock\\track.cord", "Starlight", "Muse", "Black Holes",
                              "2006", "Rock", "", 1, 1, 240000, Codec::Cord);

    {
        shelf::ShelfStore store;
        shelf::AddCustomShelf(store, L"Game OSTs");
        shelf::AddCustomShelf(store, L"Empty Shelf");
        auto bc = shelf::BuildBookcase(lib, store);
        Check(bc.rows.size() == 3 &&
                  bc.rows[0].name == L"Game OSTs" && bc.rows[0].discs.size() == 1 &&
                  bc.rows[0].discs[0].discCount == 2 && bc.rows[0].discs[0].lossless &&
                  bc.rows[1].name == L"Empty Shelf" && bc.rows[1].discs.empty() &&
                  bc.rows[2].isUnshelved && bc.rows[2].discs.size() == 1 && bc.rows[2].discs[0].isCord &&
                  bc.stats.looseTracks == 3 && bc.stats.mixTracks == 1,
              L"Shelf: bookcase groups custom shelves, empty shelves, unshelved discs, multi-disc & crate counts");

        store.groupBy = shelf::GroupBy::Decade;
        auto byDec = shelf::BuildBookcase(lib, store);
        Check(byDec.rows.size() == 2 && byDec.rows[0].name == L"2010s" && byDec.rows[1].name == L"2000s",
              L"Shelf: decade grouping orders newest decades first");

        auto loose = shelf::BuildCrate(lib, shelf::CrateBucket::Loose);
        auto mixes = shelf::BuildCrate(lib, shelf::CrateBucket::Mixes);
        Check(loose.size() == 3 && mixes.size() == 1 && mixes[0] == t3,
              L"Shelf: crate separates loose untagged tracks and long mixes");
    }

    // 3. Superpowers: CleanTitleJunk, PlanCleanTitles, PlanSmartSplit, FindSimilarCrateTracks
    {
        Check(shelf::CleanTitleJunk(L"Cottage Cafe (Official Audio) (1)") == L"Cottage Cafe" &&
                  shelf::CleanTitleJunk(L"Deltarune - Big Shot [HD]") == L"Deltarune - Big Shot" &&
                  shelf::CleanTitleJunk(L"tv_world") == L"tv_world",
              L"Shelf: CleanTitleJunk strips download/video junk while leaving intentional short names intact");

        auto cleanEdits = shelf::PlanCleanTitles(lib, {t1, t3, t4, t5});
        Check(cleanEdits.size() == 3,
              L"Shelf: PlanCleanTitles targets only tracks whose titles improve");

        auto splitEdits = shelf::PlanSmartSplit(lib, {t4, t5});
        Check(splitEdits.size() == 2 && splitEdits[0].second.artist && *splitEdits[0].second.artist == "Deltarune",
              L"Shelf: PlanSmartSplit extracts Artist - Title from untagged loose tracks");

        auto loose = shelf::BuildCrate(lib, shelf::CrateBucket::Loose);
        auto similar = shelf::FindSimilarCrateTracks(lib, t4, loose);
        Check(similar.size() == 2 &&
                  std::find(similar.begin(), similar.end(), t4) != similar.end() &&
                  std::find(similar.begin(), similar.end(), t5) != similar.end(),
              L"Shelf: FindSimilarCrateTracks clusters matching loose tracks together");
    }

    // 4. Disc Tray & Shelf Drop / Merge atomic TagEdit builders
    {
        shelf::DiscTray tray;
        tray.capacityMin = 80;
        shelf::AddTracksToTray(lib, tray, {t4, t5});
        tray.draft.title = L"Deltarune Ch2 OST";
        tray.draft.artist = L"Toby Fox";
        tray.shelfName = L"Game OSTs";
        auto edits = shelf::BuildDiscTrayEdits(lib, tray);
        Check(edits.size() == 2 &&
                  edits[0].second.album && *edits[0].second.album == "Deltarune Ch2 OST" &&
                  edits[0].second.grouping && *edits[0].second.grouping == "Game OSTs" &&
                  tray.fillRatio > 0.0f && tray.fillRatio < 0.2f,
              L"Shelf: DiscTray builds atomic Album + Grouping edits and tracks CD capacity fill");

        shelf::ShelfStore st;
        auto bc = shelf::BuildBookcase(lib, st);
        const shelf::ShelfDisc& target = bc.rows[0].discs[0];
        auto mergeEdits = shelf::BuildMergeIntoDiscEdits(lib, {t4}, target);
        Check(mergeEdits.size() == 1 &&
                  mergeEdits[0].second.album && *mergeEdits[0].second.album == "Deltarune Ch1" &&
                  mergeEdits[0].second.track && *mergeEdits[0].second.track == 3,
              L"Shelf: merging a crate track into an existing shelf disc inherits album tags and appends track number");
    }

    // 5. Default-UI bridge: `shelf:` inline search filter + autocomplete + auto-playlist conversion
    {
        auto words = FilterWords(L"shelf:\"Game OSTs\"");
        Check(MatchesTrack(lib, t1, words) && MatchesTrack(lib, t2, words) && !MatchesTrack(lib, t6, words),
              L"Shelf: shelf:<name> search filter matches assigned tracks in the default Library view");

        auto sug = SearchSuggestions(lib, L"shelf:", 8);
        Check(!sug.empty() && sug[0].label == L"Game OSTs",
              L"Shelf: shelf: autocomplete suggests live shelf names from the library");

        AutoPlaylist ap;
        bool ok = SearchToAutoPlaylist(L"shelf:\"Game OSTs\"", ap);
        Check(ok && ap.root.rules.size() == 1 && ap.root.rules[0].field == RuleField::Grouping,
              L"Shelf: shelf: queries convert cleanly into Grouping auto-playlists");
    }

    // 6. Lightweight 3D renderer pixel sanity & zero-memory release
    {
        shelf3d::Canvas canvas;
        canvas.Resize(400, 260);
        const Palette& pal = DarkPalette();
        canvas.Clear(pal.bg);
        shelf3d::DrawShelfTier(canvas, 10, 10, 380, 170, 12, pal, false, 1.0f, 3);
        shelf3d::CaseParams cp{};
        cp.cx = 90; cp.floorY = 165; cp.size = 110; cp.discCount = 2; cp.yawDeg = 22.0f; cp.pitchDeg = -6.0f;
        cp.pull = 0.6f; cp.discPeek = 0.8f; cp.spineColor = 0x3A6EA5; cp.selected = true;
        shelf3d::DrawCase3D(canvas, cp, {}, pal, 1.0f);
        shelf3d::SpineParams sp{};
        sp.x = 185; sp.floorY = 165; sp.width = 28; sp.height = 130; sp.vanishX = 200.0f;
        sp.pull = 0.5f; sp.color = 0x8A4F7D;
        shelf3d::DrawSpine3D(canvas, sp, pal, 1.0f);
        shelf3d::DrawOpenJewelCase3D(canvas, 225, 130, 160, 80, {}, 0x3A6EA5, 0.65f, 0.5f, false, true, false, pal, 1.0f);

        size_t nonBg = 0;
        uint32_t bgPx = 0xFF000000u | (pal.bg & 0x00FFFFFFu);
        for (uint32_t px : canvas.pixels) if (px != bgPx) ++nonBg;
        bool projValid = cp.frontQuad[1].x > cp.frontQuad[0].x && cp.frontQuad[2].y > cp.frontQuad[1].y;
        canvas.Release();
        Check(nonBg > 12000 && projValid && canvas.Empty() && canvas.pixels.capacity() == 0,
              L"Shelf: true 3D renderer projects cases, shelves, spines and open jewel-case disc cleanly and frees pixels on Release");

        // 7. Printed picture-disc renderer prints cover art onto the disc while keeping the center spindle hole transparent
        std::vector<uint32_t> artPx(64 * 64, 0xFFE6482Eu);  // bright vermilion album cover
        shelf3d::TextureView artTex{artPx.data(), 64, 64};
        shelf3d::Canvas discCanvas;
        discCanvas.Resize(160, 160);
        discCanvas.Clear(0x10141C);
        shelf3d::PrintedDiscParams pdp{};
        pdp.cx = 80; pdp.cy = 80; pdp.radius = 70; pdp.spinAngle = 0.7f; pdp.drawShadow = true; pdp.active = true;
        shelf3d::DrawPrintedDisc(discCanvas, pdp, artTex, pal, 1.0f);
        uint32_t centerPx = discCanvas.pixels[(size_t)80 * 160 + 80];  // inside spindle hole
        uint32_t artRingPx = discCanvas.pixels[(size_t)80 * 160 + 125];  // on printed artwork ring (r=45)
        int artR = (int)((artRingPx >> 16) & 0xFF), artB = (int)(artRingPx & 0xFF);
        bool holeClear = (centerPx & 0x00FFFFFFu) == 0x10141Cu;
        bool printedRed = artR > 160 && artR > artB + 80;
        discCanvas.Release();
        Check(holeClear && printedRed,
              L"Shelf: printed picture-disc renders rotated cover art onto the disc while leaving center spindle hole clear");

        // 8. Artless/no-album custom studio disc visibly rotates when spinAngle changes
        shelf3d::Canvas noArtA, noArtB;
        noArtA.Resize(160, 160); noArtA.Clear(0x10141C);
        noArtB.Resize(160, 160); noArtB.Clear(0x10141C);
        shelf3d::PrintedDiscParams ndp{};
        ndp.cx = 80; ndp.cy = 80; ndp.radius = 70; ndp.fallbackColor = 0x4E80C8; ndp.drawShadow = true; ndp.active = true;
        ndp.spinAngle = 0.0f;
        shelf3d::DrawPrintedDisc(noArtA, ndp, {}, pal, 1.0f);
        ndp.spinAngle = 1.57f;
        shelf3d::DrawPrintedDisc(noArtB, ndp, {}, pal, 1.0f);
        size_t diffPx = 0;
        for (size_t i = 0; i < noArtA.pixels.size(); ++i)
            if (noArtA.pixels[i] != noArtB.pixels[i]) ++diffPx;
        bool noArtHoleClear = (noArtA.pixels[(size_t)80 * 160 + 80] & 0x00FFFFFFu) == 0x10141Cu;
        noArtA.Release();
        noArtB.Release();
        Check(noArtHoleClear && diffPx > 2500,
              L"Shelf: tracks without album cover art render a visibly spinning custom studio disc with clear center hole");
    }
}
