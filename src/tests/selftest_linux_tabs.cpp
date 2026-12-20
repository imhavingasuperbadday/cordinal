// Linux regressions for Now Playing's album, the shared auto-playlist tab and Make album, as on
// Windows (port_regressions.cpp, TestPortedUi): Now Playing lists only the playing song's album until
// a search is typed, the auto-playlists share one tab that moving a tab steps past, and the album
// maker opens over the window and closes without writing, and Album colours turn the palette toward the
// cover. Runs with --check-layout against playlists and a library of its own; nothing is played or saved.
#ifndef _WIN32
#include "../linux/panels.h"
#include "../linux/ui_internal.h"
#include "tags.h"

#include <cstdio>

namespace lx {
extern TrackId g_npCompleted;  // ui_model.cpp: the album Now Playing last gained in full

int CheckLinuxTabs() {
    int failed = 0;
    auto check = [&](bool ok, const char* message) {
        printf("%s %s\n", ok ? "ok  " : "FAIL", message);
        fflush(stdout);
        failed += !ok;
    };
    Library savedLib = std::move(g_lib);
    g_lib = Library();
    const auto savedSettings = g.settings;
    const auto savedPlaylists = g.playlists;
    const int savedActive = g.active;
    const TrackId savedPlaying = g.playing;
    const std::wstring savedSearch = g.search;
    const uint64_t savedShown = g_autoTabShown;
    std::vector<TrackId> ids;
    for (int i = 0; i < 6; ++i) {
        TrackId id = g_lib.Add(L"/checks/np-album-" + std::to_wstring(i) + L".flac");
        TagData tags;
        tags.title = "Now playing album " + std::to_string(i);
        if (i != 4) tags.album = i == 2 || i == 5 ? "Elsewhere" : "Pickaxe Songs";
        tags.albumArtist = "Rook";
        g_lib.ApplyTags(id, tags);
        ids.push_back(id);
    }
    g.playlists = {Playlist{L"Library", {}, PlaylistKind::Library}, Playlist{L"Now Playing", ids, PlaylistKind::NowPlaying},
                   Playlist{L"A", {}, PlaylistKind::Static}, Playlist{L"Auto tab one", {}, PlaylistKind::Auto},
                   Playlist{L"Auto tab two", {}, PlaylistKind::Auto}, Playlist{L"After the autos", {}, PlaylistKind::Static}};
    g.settings.npAlbumOnly = true;
    g.settings.groupAutoTabs = true;
    g.search.clear();
    g.playing = ids[1];
    SetActiveTab(1);
    FollowNowPlayingAlbum();
    check(g.rows == std::vector<TrackId>{ids[0], ids[1], ids[3]}, "Now Playing lists only the playing song's album");
    g.playing = ids[2];
    FollowNowPlayingAlbum();
    check(g.rows == std::vector<TrackId>{ids[2], ids[5]}, "Now Playing follows playback into another album");
    g.search = L"\"Now playing album\"";
    RebuildRows();
    check(g.rows.size() == ids.size() && NowPlayingAlbumTrack() == kNone, "a search in Now Playing looks through the whole list");
    SetActiveTab(0);
    check(g.search == L"\"Now playing album\"", "switching tabs keeps the active search query");
    SetActiveTab(1);
    g.search.clear();
    g.playing = ids[4];
    FollowNowPlayingAlbum();
    check(g.rows.size() == ids.size(), "a song without an album shows the whole Now Playing list");
    g.playing = ids[0];
    g.settings.npAlbumOnly = false;
    RebuildRows();
    check(g.rows.size() == ids.size(), "with the preference off, Now Playing shows the whole list");
    g.settings.npAlbumOnly = true;

    // A list playback started from (Top rated) held only one track of the album: Now Playing gains the
    // rest of it, behind the playing track, once, so a removed track stays removed.
    TrackId extra = g_lib.Add(L"/checks/np-album-extra.flac");
    {
        TagData tags;
        tags.title = "Now playing album extra";
        tags.album = "Pickaxe Songs";
        tags.albumArtist = "Rook";
        g_lib.ApplyTags(extra, tags);
    }
    for (TrackId id : ids) g_lib[id].flags |= Track::kInLibrary;  // the tracks the Library lists are the ones
    g_lib[extra].flags |= Track::kInLibrary;                       // an album can gain
    const int savedQueuePos = g.queuePos;
    g.playlists[1].items = {ids[0]};
    g_npCompleted = kNone;
    g.playing = ids[0];
    g.queuePos = 0;
    RebuildRows();
    check(g.rows == std::vector<TrackId>{ids[0], ids[1], ids[3], extra}, "Now Playing gains the rest of the playing album");
    g.playlists[1].items.pop_back();
    RebuildRows();
    check(g.rows.size() == 3, "a track removed from the playing album does not come back with the next rebuild");
    g.playlists[1].items = ids;
    g.queuePos = savedQueuePos;
    g_npCompleted = kNone;

    SetActiveTab(4);
    DoLayout();
    const int shared = TabOfPlaylistIndex(4);
    const std::string label = TabLabel((size_t)shared);
    check(L.tabSlots == std::vector<int>{0, 1, 2, 4, 5} && IsAutoTab(shared) && TabOfPlaylistIndex(3) == shared &&
              label.find("Auto tab two") != std::string::npos && label.find("\xE2\x96\xBE") != std::string::npos,
          "the auto-playlists share one tab that shows the one last opened");
    SetActiveTab(5);
    ReorderPlaylist(-1);
    DoLayout();
    check(g.active == 3 && g.playlists[3].name == L"After the autos" && g.playlists[4].kind == PlaylistKind::Auto &&
              L.tabSlots.size() == 5,
          "moving a tab left steps past every auto-playlist of the shared tab");
    RunAction(Item("New folder", kNewFolder));
    EndRename(true);
    const int folder = (int)g.playlists.size() - 1;
    SetActiveTab(folder);
    AddToPlaylist(folder, {ids[0]});
    RunAction(Item("Change folder color", kFolderColor));
    RunAction(Item("Open as Tab", kPinFolder));
    SetActiveTab(3);
    check(TabOfPlaylist(g.playlists, CurrentTabSlots(), folder) >= 0, "a pinned folder stays visible");
    ClosePlaylist(folder, true);
    check(TabOfPlaylist(g.playlists, CurrentTabSlots(), folder) < 0 &&
          g.playlists[folder].items == std::vector<TrackId>{ids[0]} && g.playlists[folder].rules == "folder:1-",
          "a closed folder keeps its tracks and color");
    SetActiveTab(0);
    DoLayout();
    check(TabOfPlaylist(g.playlists, CurrentTabSlots(), folder) < 0 &&
          !g_lines.empty() && g_lines.front().row == -2 && g_lines.front().group == folder,
          "Library shows the folder as a row without adding a tab");
    SetActiveTab(3);
    g.playlists.pop_back();
    g.settings.groupAutoTabs = false;
    DoLayout();
    check(L.tabSlots.size() == g.playlists.size() && !IsAutoTab(TabOfPlaylistIndex(4)),
          "with the preference off, each auto-playlist has its own tab");

    // Expanded folder rows: album run headers, selection, actions and drag-and-drop between folders
    // and back to the Library, as app_tabs.cpp on Windows.
    {
        g.search.clear();
        const uint64_t savedExpanded = L.expandedFolder;
        const size_t basePlaylists = g.playlists.size();
        Playlist alpha{L"Alpha folder", {ids[0], ids[1], ids[3], ids[2]}, PlaylistKind::Static, "folder:0-"};
        alpha.identity = g_nextPlaylistIdentity++;
        Playlist beta{L"Beta folder", {}, PlaylistKind::Static, "folder:2-"};
        beta.identity = g_nextPlaylistIdentity++;
        g.playlists.push_back(std::move(alpha));
        g.playlists.push_back(std::move(beta));
        const int a = (int)g.playlists.size() - 2, b = (int)g.playlists.size() - 1;
        SetActiveTab(0);
        L.expandedFolder = g.playlists[a].identity;
        BuildLines();
        DoLayout();
        ClampScroll();
        auto findLine = [&](int folder, int part) {
            for (int i = 0; i < (int)g_lines.size(); ++i)
                if (g_lines[i].row == -2 && g_lines[i].group == folder && g_lines[i].part == part) return i;
            return -1;
        };
        int header = findLine(a, -1), album = findLine(a, -2), track0 = findLine(a, 0),
            track1 = findLine(a, 1), single = findLine(a, 3), otherHeader = findLine(b, -1);
        bool shape = header >= 0 && album == header + 1 && track0 == album + 1 && track1 == album + 2 &&
            g_lines[album].runStart == 0 && g_lines[album].runCount == 3 &&
            g_lines[track0].runCount == 3 && g_lines[track0].runStart == 0 && single >= 0 &&
            g_lines[single].runCount == 0 && otherHeader >= 0;
        check(shape, "expanded folder groups consecutive album tracks under an album header");

        auto lineY = [&](int line) { return L.rows.y + (float)line * L.rowH - g.scroll + L.rowH * 0.5f; };
        auto mouseDownLine = [&](int line, int button = SDL_BUTTON_LEFT, int clicks = 1) {
            SDL_MouseButtonEvent ev{};
            ev.button = button;
            ev.clicks = clicks;
            ev.x = (L.rows.x + S(100)) / Density();
            ev.y = lineY(line) / Density();
            MouseDown(ev);
            return ev;
        };
        auto pressLine = [&](int line, int button = SDL_BUTTON_LEFT, int clicks = 1) {
            SDL_MouseButtonEvent ev = mouseDownLine(line, button, clicks);
            MouseUp(ev);
        };
        pressLine(track1);
        const bool itemSel = folderSelIdentity == g.playlists[a].identity && folderSel == std::unordered_set<int>{1} &&
            SelectedTracks() == std::vector<TrackId>{ids[1]};
        check(itemSel, "clicking a folder item selects that occurrence and drives track actions");
        pressLine(album);
        check(folderSel == (std::unordered_set<int>{0, 1, 2}) && SelectedTracks() ==
                  std::vector<TrackId>{ids[0], ids[1], ids[3]},
              "clicking an album header selects the whole album run");

        pressLine(track0);
        RunAction(Item("Move down", kFolderItemDown));
        const bool moved = g.playlists[a].items == std::vector<TrackId>{ids[1], ids[0], ids[3], ids[2]} &&
            folderSel == std::unordered_set<int>{1};
        check(moved, "moving a folder item down reorders it and keeps the moved block selected");
        RunAction(Item("Remove from folder", kFolderRemove));
        const bool removed = g.playlists[a].items == std::vector<TrackId>{ids[1], ids[3], ids[2]} && folderSel.empty();
        check(removed, "removing a selected folder item records the edit and clears the selection");

        BuildLines();
        DoLayout();
        const int moveLine = findLine(a, 0);
        const int betaHeader = findLine(b, -1);
        SDL_MouseButtonEvent down = mouseDownLine(moveLine);
        SDL_MouseMotionEvent move{};
        move.state = SDL_BUTTON_LMASK;
        move.x = (L.rows.x + S(100)) / Density();
        move.y = lineY(betaHeader) / Density();
        MouseMove(move);
        SDL_MouseButtonEvent up = down;
        up.y = lineY(betaHeader) / Density();
        MouseUp(up);
        const bool dropped = g.playlists[a].items == std::vector<TrackId>{ids[3], ids[2]} &&
            g.playlists[b].items == std::vector<TrackId>{ids[1]};
        check(dropped, "dragging a folder item onto another folder moves it there");

        BuildLines();
        DoLayout();
        const int backLine = findLine(a, 0);
        down = mouseDownLine(backLine);
        move.y = (L.rows.B() - S(2)) / Density();
        MouseMove(move);
        up = down;
        up.y = (L.rows.B() - S(2)) / Density();
        MouseUp(up);
        const bool back = g.playlists[a].items == std::vector<TrackId>{ids[2]} &&
            std::find(g.rows.begin(), g.rows.end(), ids[3]) != g.rows.end();
        check(back, "dragging a folder item back to the Library removes it from the folder");

        OpenFolderHeaderMenu(L.rows.x + S(20), L.rows.y + S(10), a);
        bool menuItems = false;
        if (!g_popups.empty()) {
            for (const auto& item : g_popups[0].items) {
                if (item.label == "Edit tags..." && item.folder == a) menuItems = true;
                if (item.label == "Rating" && !item.sub.empty() && item.sub[0].folder == a) menuItems = true;
            }
        }
        CloseMenus();
        check(menuItems, "folder header context menu edits tags, favorites and ratings for its tracks");

        g.playlists.resize(basePlaylists);
        ClearFolderSelection();
        L.expandedFolder = savedExpanded;
        SetActiveTab(0);
        BuildLines();
        DoLayout();
    }

    // The Spotify theme has its own shell on Linux too: rail, top bar with search, main panel and
    // the player bar, rather than only recolouring the normal window.
    {
        const ThemeMode savedTheme = g.settings.theme;
        const ViewSize savedSize = g.settings.size;
        check(ThemeAvailable(ThemeMode::Spotify), "the Spotify theme is offered on Linux");
        g.settings.theme = ThemeMode::Spotify;
        g.settings.size = ViewSize::Normal;
        g.settings.layout.upNext = false;
        g.settings.lyricsPanel = false;
        g.settings.libraryMode = LibraryMode::Tracks;
        g.search.clear();
        SetActiveTab(0);
        BuildLines();
        DoLayout();
        const bool layout = SpotifyMode() && L.list.w > 0 && L.list.h > 0 && L.search.w > 0 && L.cover.w > 0 &&
                            L.seek.w > 0 && L.buttons[kBtnPlay].w > 0 && L.status.h == 0 && L.tabs.w == 0;
        check(layout, "Spotify lays out its dedicated shell with search, main panel and player bar");

        g.settings.layout.upNext = true;
        g.settings.lyricsPanel = true;
        DoLayout();
        const bool sides = L.lyrics.w > 0 && L.upNext.w > 0 && L.list.w > 0 && L.list.R() <= L.lyrics.x;
        check(sides, "Spotify keeps Lyrics and Up next beside the main panel");
        g.settings.layout.upNext = false;
        g.settings.lyricsPanel = false;

        g.settings.libraryMode = LibraryMode::Tracks;
        g.search = L"keep";
        SetActiveTab(2);
        DoLayout();
        const float menuBottom = L.menuBar.B();
        const float pillY = menuBottom + (S(52) - S(40)) / 2;
        const bool homeHit = SpotifyMouseDown(L.search.x - S(8) - S(20), pillY + S(20), SDL_BUTTON_LEFT, 1);
        const bool home = homeHit && g.active == 0 && g.settings.libraryMode == LibraryMode::Albums && g.search.empty();
        SDL_KeyboardEvent back{};
        back.key = SDLK_LEFT;
        back.mod = SDL_KMOD_ALT;
        const bool backHit = SpotifyKey(back);
        const bool returned = backHit && g.active == 2 && g.settings.libraryMode == LibraryMode::Tracks &&
                              g.search == L"keep";
        SDL_KeyboardEvent fwd{};
        fwd.key = SDLK_RIGHT;
        fwd.mod = SDL_KMOD_ALT;
        const bool fwdHit = SpotifyKey(fwd);
        const bool forward = fwdHit && g.active == 0 && g.settings.libraryMode == LibraryMode::Albums;
        check(home && returned && forward, "Spotify Home and Back/Forward step through the shell's history");

        g.searchFocused = false;
        SDL_MouseButtonEvent click{};
        click.button = SDL_BUTTON_LEFT;
        click.clicks = 1;
        click.x = (L.search.x + S(60)) / Density();
        click.y = (L.search.y + L.search.h * 0.5f) / Density();
        MouseDown(click);
        check(g.searchFocused, "Spotify's top-bar search box takes focus");
        g.searchFocused = false;
        SDL_StopTextInput(g.window);
        g_searchSuggest.clear();
        g_searchSuggestSel = -1;

        const float width = L.player.w, volW = std::clamp(width / 10.f, S(86.f), S(116.f));
        const float qx = width - S(16) - volW - S(54);
        const float by = L.player.y + (L.player.h - S(22)) / 2 + S(11);
        const bool qHit = SpotifyMouseDown(qx + S(12), by, SDL_BUTTON_LEFT, 1);
        DoLayout();
        const bool queueOn = qHit && g.settings.layout.upNext && L.upNext.w > 0;
        const float lx = qx - S(28) + S(12);
        const bool lHit = SpotifyMouseDown(lx, by, SDL_BUTTON_LEFT, 1);
        DoLayout();
        const bool lyricsOn = lHit && g.settings.lyricsPanel && L.lyrics.w > 0;
        check(queueOn && lyricsOn, "Spotify's bottom-bar Queue and Lyrics buttons open their panels");
        SpotifyMouseDown(qx + S(12), by, SDL_BUTTON_LEFT, 1);
        SpotifyMouseDown(lx, by, SDL_BUTTON_LEFT, 1);
        DoLayout();

        // Expanded Lyrics fills Spotify's main panel cleanly.
        g.settings.lyricsPanel = true;
        if (!LyricsExpanded()) ToggleLyricsExpanded();
        DoLayout();
        check(L.lyrics.w > S(300) && L.list.w == 0, "Spotify expands Lyrics into the main panel");
        if (LyricsExpanded()) ToggleLyricsExpanded();
        g.settings.lyricsPanel = false;

        // Separate Spotify vs normal theme queues across theme switches.
        SyncQueueForTheme(true);
        const auto savedQ = g.queue, savedAltQ = g.altQueue;
        g.queue = {ids[1]};
        g.altQueue = {ids[0]};
        g.settings.theme = ThemeMode::Dark;
        SyncQueueForTheme(false);
        const bool normalQ = g.queue.size() == 1 && g.queue.front() == ids[0];
        g.settings.theme = ThemeMode::Spotify;
        SyncQueueForTheme(true);
        const bool spotifyQ = g.queue.size() == 1 && g.queue.front() == ids[1];
        g.queue = savedQ;
        g.altQueue = savedAltQ;
        SyncQueueForTheme(savedTheme == ThemeMode::Spotify);
        check(normalQ && spotifyQ, "Spotify keeps its queue separate from normal themes");

        // Opt-in Library playlists strip in normal themes.
        g.settings.theme = ThemeMode::Dark;
        g.settings.size = ViewSize::Normal;
        SetActiveTab(0);
        const bool savedShowPl = g.settings.showLibraryPlaylists;
        g.settings.showLibraryPlaylists = false;
        DoLayout();
        const bool plOff = L.libPlaylists.h == 0;
        g.settings.showLibraryPlaylists = true;
        DoLayout();
        const bool plOn = L.libPlaylists.h > 0;
        g.settings.showLibraryPlaylists = savedShowPl;
        check(plOff && plOn, "normal Library playlists strip is hidden by default and shown when enabled");

        g.settings.theme = savedTheme;
        g.settings.size = savedSize;
        RebuildRows();
        DoLayout();
    }

    OpenAlbumMaker({ids[3], ids[0], ids[3]});
    const bool opened = PanelOpen();
    ClosePanel();
    check(opened && !PanelOpen() && !TagWriteBusy(), "Make album opens over the window, and Cancel writes nothing");

    // Album colours (Preferences > View), as Windows' ApplyTheme: with the whole interface, the palette
    // turns toward the shown cover's hue, more at a bolder strength; a gray cover or the player's
    // background alone leave the theme's own palette.
    {
        const AlbumColourSettings savedColours = AlbumColourConfig();
        const TrackId savedFor = g_coverFor;
        const double savedHue = g_coverHue;
        g.settings.theme = ThemeMode::Dark;
        g.playing = g_coverFor = ids[0];
        g_coverHue = 200;
        AlbumColourConfig() = {AlbumColours::Interface, 0};
        const Palette subtle = CurrentPalette();
        AlbumColourConfig().strength = 3;
        const Palette bold = CurrentPalette();
        g_coverHue = kCoverBlack;
        AlbumColourConfig() = {AlbumColours::Interface, 3};
        const Palette blackPal = CurrentPalette();
        g_coverHue = kCoverWhite;
        const Palette whitePal = CurrentPalette();
        g_coverHue = -1;
        const bool gray = &CurrentPalette() == &DarkPalette();
        g_coverHue = 200;
        AlbumColourConfig().mode = AlbumColours::Player;
        const bool player = &CurrentPalette() == &DarkPalette();
        check(subtle.from == &DarkPalette() && bold.from == &DarkPalette() && subtle.bg != DarkPalette().bg &&
                  bold.bg != subtle.bg && PaletteLegibility(bold).empty() && blackPal.from == &DarkPalette() &&
                  blackPal.bg == 0x000000 && PaletteLegibility(blackPal).empty() && whitePal.from == &DarkPalette() &&
                  whitePal.accent == 0xFFFFFF && PaletteLegibility(whitePal).empty() && gray && player,
              "album colours turn the whole interface toward the cover (including black/white), and leave it for a gray cover or the player alone");
        AlbumColourConfig() = savedColours;
        g_coverFor = savedFor;
        g_coverHue = savedHue;
    }
    // The previous cover stays up while the next track's cover decodes, instead of blanking the pane.
    {
        SDL_Texture* savedCover = g_cover;
        const TrackId savedFor = g_coverFor, savedWanted = g_coverWanted;
        g_cover = reinterpret_cast<SDL_Texture*>(1);
        g_coverFor = ids[0];
        g_coverWanted = ids[1];
        const bool held = CoverVisibleFor(ids[1]);
        g_coverWanted = kNone;
        const bool stopped = !CoverVisibleFor(ids[1]);
        g_cover = nullptr;
        g_coverFor = g_coverWanted = ids[1];
        const bool empty = !CoverVisibleFor(ids[1]);
        g_cover = savedCover;
        g_coverFor = savedFor;
        g_coverWanted = savedWanted;
        check(held && stopped && empty, "the previous cover stays up while the next track's cover decodes");
    }
    // Track feel (Preferences > View, atmosphere.h): turns Light and Dark toward the track's feel
    // and keeps every legibility rule, matching Windows' ApplyTheme.
    {
        const auto savedFeel = atmosphere::TrackFeelConfig();
        const atmosphere::ArtProfile savedArt = g_artProfile;
        const TrackId savedFor = g_coverFor;
        const AlbumColourSettings savedColours = AlbumColourConfig();
        AlbumColourConfig() = {AlbumColours::Player, 1};
        g.settings.theme = ThemeMode::Dark;
        g.playing = g_coverFor = ids[0];
        g_artProfile = {true, 24.0, 0.9f, 0.5f, 0.7f, 0.25f};
        atmosphere::TrackFeelConfig() = {true, 1};
        const Palette warm = CurrentPalette();
        g_artProfile = {true, 200.0, -0.9f, 0.55f, 0.7f, 0.25f};
        const Palette cool = CurrentPalette();
        atmosphere::TrackFeelConfig().enabled = false;
        const bool off = &CurrentPalette() == &DarkPalette();
        check(warm.from == &DarkPalette() && cool.from == &DarkPalette() && warm.bg != DarkPalette().bg &&
                  cool.bg != warm.bg && PaletteLegibility(warm).empty() && PaletteLegibility(cool).empty() && off,
              "track feel turns Dark toward warm and cool tracks, keeps legibility, and turns off cleanly");
        atmosphere::TrackFeelConfig() = savedFeel;
        g_artProfile = savedArt;
        g_coverFor = savedFor;
        AlbumColourConfig() = savedColours;
    }

    g.playlists = savedPlaylists;
    g.active = std::min(savedActive, (int)g.playlists.size() - 1);
    g.playing = savedPlaying;
    g.search = savedSearch;
    g.settings = savedSettings;
    g_autoTabShown = savedShown;
    g_lib = std::move(savedLib);
    g.rows.clear();
    g.rowItems.clear();
    g.selected.clear();
    RebuildRows();
    DoLayout();
    return failed;
}
}  // namespace lx
#endif
