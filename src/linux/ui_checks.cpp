// The Linux window's headless checks: layout and pack behaviour, plus the separate theme/menu screenshots.
#include "alternate_ui.h"
#include "big_ui.h"
#include "headphones_ui.h"
#include "platform/ime.h"
#include "ui_internal.h"

namespace lx {

int CheckWindowLayouts();
int CheckLinuxPacks();  // src/tests/selftest_linux_packs.cpp
int CheckLinuxQueue();  // src/tests/selftest_linux_queue.cpp
int CheckLinuxLightweight();  // src/tests/selftest_linux_lightweight.cpp
int CheckLinuxMemory();  // src/tests/selftest_linux_memory.cpp
int CheckLinuxTabs();   // src/tests/selftest_linux_tabs.cpp

int CheckLayout() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    int pw = 0, ph = 0;
    SDL_GetRenderOutputSize(g.renderer, &pw, &ph);
    // ui::kLayout is the Tracks view without the browser.
    g.settings.libraryMode = LibraryMode::Tracks;
    g.settings.browserVisible = false;
    DoLayout();
    float top = L.menuBar.B();
    const struct {
        const char* name;
        Rect r;
    } parts[] = {{"previous", L.buttons[kBtnPrev]}, {"play", L.buttons[kBtnPlay]}, {"next", L.buttons[kBtnNext]},
                 {"shuffle", L.buttons[kBtnShuffle]}, {"repeat", L.buttons[kBtnRepeat]}, {"resume", L.buttons[kBtnResume]},
                 {"elapsed", L.elapsed}, {"seek", L.seek}, {"remaining", L.remaining}, {"speaker", L.speaker},
                 {"volume", L.volume}, {"cover", L.cover}, {"title", L.title}, {"subtitle", L.subtitle},
                 {"tabs", L.tabs}, {"shelf_tab", L.shelfTab}, {"radio_tab", L.radioTab}, {"search", L.search}, {"list", L.list}, {"status", L.status}};
    int off = 0;
    if (!UiSymbolsAvailable()) {
        fprintf(stderr, "FAIL fonts: rating stars or the auto-playlist symbol have no glyph\n");
        ++off;
    }
    if (pw != ui::kLayoutWidth || ph != ui::kLayoutHeight + ui::kMenuBarHeight || L.menuBar.h != ui::kMenuBarHeight) {
        printf("FAIL window: %dx%d, menu bar %g (want %dx%d, %d)\n", pw, ph, L.menuBar.h, ui::kLayoutWidth,
               ui::kLayoutHeight + ui::kMenuBarHeight, ui::kMenuBarHeight);
        ++off;
    }
    if (L.barItems.size() != std::size(ui::kMenuBar)) {
        printf("FAIL menu bar: %zu headings, expected %zu\n", L.barItems.size(), std::size(ui::kMenuBar));
        ++off;
    }
    for (const ui::LayoutRect& want : ui::kLayout) {
        const Rect* got = nullptr;
        for (auto& p : parts)
            if (!strcmp(p.name, want.name)) got = &p.r;
        if (!got) {
            printf("FAIL %s: not laid out\n", want.name);
            ++off;
            continue;
        }
        int x = (int)got->x, y = (int)(got->y - top), w = (int)got->w, h = (int)got->h;
        bool ok = x == want.x && y == want.y && w == want.w && h == want.h;
        printf("%s %s: %d,%d %dx%d", ok ? "ok  " : "FAIL", want.name, x, y, w, h);
        if (!ok) printf(" (Windows: %d,%d %dx%d)", want.x, want.y, want.w, want.h);
        printf("\n");
        off += !ok;
    }
    const auto savedPlaying = g.playing;
    const auto savedSettings = g.settings;
    g.playing = 0;  // a live song display needs no file or audio device for this check
    g.settings.waveform = false;
    g.settings.liveWaveform = g.settings.liveFountain = true;
    g.settings.theme = ThemeMode::Deltarune;
    bool regular = !LiveWaveformShown() && !LiveFountainShown() && !DrawWaveform(L.seek, 0.625, CurrentPalette());
    g.settings.waveform = true;
    regular = regular && LiveWaveformShown() && g.settings.liveWaveform && g.settings.liveFountain;
    printf("%s regular playback overrides live waveform and fountain without changing their settings\n",
           regular ? "ok  " : "FAIL");
    off += !regular;
    g.playing = savedPlaying;
    g.settings = savedSettings;
    // Unrated stars wait for hover or selection; a grouped title runs over the Album and matching
    // Artist and Year cells its header speaks for, stopping at the rating.
    bool stars = !ui::ShowEmptyStars(0, false, false) && ui::ShowEmptyStars(0, true, false) &&
                 ui::ShowEmptyStars(0, false, true) && ui::ShowEmptyStars(20, false, false);
    printf("%s unrated tracks show empty stars only on hover or selection\n", stars ? "ok  " : "FAIL");
    off += !stars;
    bool hearted = ui::HeartedMarkX(0, 40, 6, 24) == 6 && ui::HeartedMarkX(0, 28, 6, 24) == 4 &&
                   ui::HeartedMarkX(10, 38, 6, 40) == 10;
    printf("%s the playing mark and its heart stay inside the gutter\n", hearted ? "ok  " : "FAIL");
    off += !hearted;
    bool notches = ui::SeekNotchSeconds(19 * 60) == 0 && ui::SeekNotchSeconds(30 * 60 + 16) == 5 * 60 &&
                   ui::SeekNotchSeconds(6 * 3600 + 3 * 60) == 3600 && ui::PlayedWidth(900, 30, 60) == 450;
    // Duration and BPM as heard at the playback rate (library.h HeardCell), as the Windows ui suite checks.
    Track mix;
    mix.durationMs = (31 * 60 + 35) * 1000;
    mix.bpm = 148;
    std::wstring heardDuration, heardBpm;
    bool heard = HeardCell(ui::kColDuration, mix, 1.1, heardDuration) && heardDuration == L"28:43" &&
                 HeardCell(ui::kColBpm, mix, 1.1, heardBpm) && heardBpm == L"163" &&
                 !HeardCell(ui::kColDuration, mix, 1.0, heardDuration);
    printf("%s Duration and BPM say what is heard at the playback rate\n", heard ? "ok  " : "FAIL");
    off += !heard;
    bool tabsFit = ui::FitTabPadding(400, 5, 600, 18, 8) == 18 && ui::FitTabPadding(400, 5, 500, 18, 8) == 8 &&
                   ui::FitTabPadding(400, 5, 450, 18, 8) == -1;
    printf("%s crowded tabs tighten, then share the strip, before scrolling\n", tabsFit ? "ok  " : "FAIL");
    off += !tabsFit;
    printf("%s long tracks notch the seek bar and the playing row underlines its progress\n", notches ? "ok  " : "FAIL");
    off += !notches;
    {
        // The header's own mouse, through real mouse events (column_layout.h; the Windows ui suite checks
        // the same): the columns keep their own widths, a squeezed # stops at its least width and moves
        // only itself, and a dragged column lands where it is dropped.
        const auto savedTypes = ActiveColumnTypes();
        const auto savedWidths = ActiveColumnWidths();
        ActiveColumnTypes() = {0, 1, 2, 3, 4, 5, ui::kColRating, 6};
        for (int type : ActiveColumnTypes()) ActiveColumnWidths()[type] = 0;  // every column at its default
        DoLayout();
        auto edge = [](int k) {
            float x = L.header.x;
            for (int i = 0; i <= k; ++i) x += ColumnWidths()[i];
            return x;
        };
        auto button = [](float x, float y, bool down) {
            SDL_MouseButtonEvent b{};
            b.button = SDL_BUTTON_LEFT;
            b.clicks = 1;
            b.x = x / Density();
            b.y = y / Density();
            if (down) MouseDown(b);
            else MouseUp(b);
        };
        auto move = [](float x, float y) {
            SDL_MouseMotionEvent m{};
            m.state = SDL_BUTTON_LMASK;
            m.x = x / Density();
            m.y = y / Density();
            MouseMove(m);
        };
        const float hy = L.header.y + L.header.h / 2;
        const bool fills = ColumnWidths()[2] == (int)std::lround(S((float)ColumnAt(2).width));
        const int title = ColumnWidths()[2];
        const float divider = edge(1);
        button(divider, hy, true);
        move(divider - S(100), hy);
        move(divider - S(200), hy);
        button(divider - S(200), hy, false);
        const bool least = std::abs(ColumnWidths()[1] - (int)std::lround(S((float)ui::ColumnLeast(1)))) <= 1 &&
                           ColumnWidths()[2] == title;
        const float year = edge(4) + ColumnWidths()[5] / 2.f, artist = edge(2) + S(2);
        button(year, hy, true);
        move(year - S(40), hy);
        move(artist, hy);
        button(artist, hy, false);
        const bool moved = ActiveColumnTypes() == std::vector<int>{0, 1, 2, 5, 3, 4, ui::kColRating, 6};
        ActiveColumnTypes() = savedTypes;
        ActiveColumnWidths() = savedWidths;
        DoLayout();
        const bool header = fills && least && moved;
        printf("%s the header's columns keep their own widths (%d), their least width (%d) and move where dropped (%d)\n",
               header ? "ok  " : "FAIL", fills, least, moved);
        off += !header;
    }
    {
        // # shows each track's number, which only means something inside its album: clicking its
        // header must not sort the list by it (the Windows ui suite checks the same).
        Playlist& pl = Active();
        const int savedColumn = pl.sortColumn;
        const bool savedAscending = pl.sortAscending;
        pl.sortColumn = 2;
        pl.sortAscending = true;
        SortBy(1);
        const bool inert = pl.sortColumn == 2 && pl.sortAscending;
        pl.sortColumn = savedColumn;
        pl.sortAscending = savedAscending;
        RebuildRows();
        printf("%s the # header is not a sort key\n", inert ? "ok  " : "FAIL");
        off += !inert;
    }
    {
        // A one-track library of its own, so the check needs no profile; the real one is put back.
        Library saved = std::move(g_lib);
        g_lib = Library();
        const auto savedRows = g.rows;
        const auto savedTypes = ActiveColumnTypes();
        const auto savedGroups = g_groups;
        TrackId id = g_lib.Add(L"/checks/grouped.flac");
        Track& t = g_lib[id];
        t.artist = g_lib.Intern("Artist");
        t.album = g_lib.Intern("Album");
        t.date = g_lib.Intern("2020");
        g.rows = {id};
        g_groups = {{0, 2, t.album, t.artist, t.date, 0}};
        ActiveColumnTypes() = {0, 2, 3, 4, 5, ui::kColRating, 6};
        const float title = ColumnWidth(2), all = title + ColumnWidth(3) + ColumnWidth(4) + ColumnWidth(5);
        bool runs = CellTextWidth({0, 0, 0}, 1, title) == all && CellTextWidth({0, -1, 0}, 1, title) == title;
        // Another artist than the album's keeps its Artist cell, which ends the run at the title.
        g_groups[0].artist = g_lib.Intern("Album artist");
        runs = runs && CellTextWidth({0, 0, 0}, 1, title) == title;
        printf("%s grouped titles run over the cells their album header holds\n", runs ? "ok  " : "FAIL");
        off += !runs;
        ActiveColumnTypes() = savedTypes;
        g_groups = savedGroups;
        g.rows = savedRows;
        g_lib = std::move(saved);
    }
    {
        // An input method composes in the search box: its preedit holds the keys, so nothing the
        // compositor still forwards edits the query under it, and the commit lands whole.
        const std::wstring savedSearch = g.search;
        const bool savedFocus = g.searchFocused;
        g.search.clear();
        g.searchFocused = true;
        SDL_StartTextInput(g.window);
        SDL_TextEditingEvent editing{};
        editing.type = SDL_EVENT_TEXT_EDITING;
        editing.text = "\xE6\x9D\xB1\xE4\xBA\xAC";  // Tokyo, as a composition
        editing.start = 6, editing.length = 0;
        TextEditing(editing);
        SDL_KeyboardEvent backspace{};
        backspace.type = SDL_EVENT_KEY_DOWN, backspace.key = SDLK_BACKSPACE, backspace.down = true;
        Key(backspace);
        bool composing = g_preedit == editing.text && g.search.empty();
        SDL_TextInputEvent commit{};
        commit.type = SDL_EVENT_TEXT_INPUT;
        commit.text = "\xE6\x9D\xB1\xE4\xBA\xAC";  // the composition's committed text
        TextInput(commit);
        const bool landed = g.search == L"\x6771\x4EAC" && g_preedit.empty();
        SDL_TextEditingEvent gone{};
        gone.type = SDL_EVENT_TEXT_EDITING;
        TextEditing(gone);
        const bool cleared = g_preedit.empty();
        printf("%s an input method's composition owns the search box's keys until it commits\r\n",
               composing && landed && cleared ? "ok  " : "FAIL");
        off += !(composing && landed && cleared);
        g.searchFocused = savedFocus;
        if (!savedFocus) SDL_StopTextInput(g.window);
        g.search = savedSearch;
    }
    {
        // The e2e test's menu walk (WalkMenu) chooses by name through the menu keys, and says plainly when
        // an item isn't there or can't be chosen, so a menu change fails the step that meant it.
        const bool night = g.settings.nightMode;
        const bool flipped = WalkMenu("Playback > Sound effects > Night mode", false) == "ok" && g.settings.nightMode != night &&
                             g_popups.empty();
        const bool back = WalkMenu("Playback > Sound effects > Night m*", false) == "ok" && g.settings.nightMode == night;
        const bool submenu = WalkMenu("Playback > Speed and pitch > Tempo (pitch stays) > Normal", false) == "ok" && g_popups.empty();
        const bool missing = WalkMenu("Playback > No such item", false) == "no \"No such item\" in Playback" &&
                             WalkMenu("Nowhere > Night mode", false) == "no \"Nowhere\" on the menu bar" &&
                             WalkMenu("Rating", true) == "no menu is open" && g_popups.empty();
        const bool disabled = g.playing != kNone || WalkMenu("Playback > Stop", false) == "\"Stop\" is disabled in Playback";
        const bool walked = flipped && back && submenu && missing && disabled;
        printf("%s the e2e test's menu walk chooses items by name and says which one is missing or disabled\n",
               walked ? "ok  " : "FAIL");
        off += !walked;
    }
    off += platform::ime::CheckParsing();  // what fcitx5 and ibus send X11 windows over the bus
    off += CheckWindowLayouts() + CheckPreferences() + CheckLinuxPacks() + CheckLinuxHeadsets() + CheckLinuxBig() + CheckLinuxHelperFeed() + CheckLinuxAlternateThemes() + CheckTagSuggestions() + CheckLinuxQueue() + CheckLinuxTabs() + CheckLinuxLightweight() +
           CheckLinuxMemory();
    const bool software = SetGpuDrawing(false) && !g.settings.gpuDrawing &&
        std::string_view(SDL_GetRendererName(g.renderer)) == SDL_SOFTWARE_RENDERER &&
        UiSymbolsAvailable() && DrawText(Font::Normal, "Renderer restored", 0, 0, CurrentPalette().text) > 0;
    printf("%s switching renderer rebuilds text and cover caches without restarting\n", software ? "ok  " : "FAIL");
    off += !software;
    const bool accelerated = SetGpuDrawing(true);
    const bool recovered = g.renderer && !g.quit && UiSymbolsAvailable() &&
        (accelerated ? g.settings.gpuDrawing : !g.settings.gpuDrawing);
    printf("%s accelerated drawing switches or retains the working software renderer\n", recovered ? "ok  " : "FAIL");
    off += !recovered;
    SetGpuDrawing(false);
    return off;
}

int CaptureUi(const std::string& dir) {
    // The Windows references show the Library's Tracks view with the first track playing from
    // Now Playing; without an audio device here it is shown as playing without being heard.
    int np = NowPlayingIndex();
    if (np >= 0 && g.playing == kNone && !g.rows.empty()) {
        g.playlists[np].items = g.rows;
        g.queuePos = 0;
        g.playing = g.rows[0];
    }
    // The theme images show the Tracks view without the browser; the view images set their own.
    auto view = [](LibraryMode mode, bool browser) {
        g.settings.libraryMode = mode;
        g.settings.browserVisible = browser;
        RebuildRows();
    };
    view(LibraryMode::Tracks, false);
    SetActiveTab(0);
    int failures = 0;
    auto save = [&](const std::string& name) {
        // Covers asked for by this frame arrive as messages; the caller pumps them (CapturePump).
        Draw();
        SDL_Surface* s = SDL_RenderReadPixels(g.renderer, nullptr);
        // PNG, written by the platform layer (src/linux/platform/image_write.cpp).
        std::string path = dir + "/" + name + ".png";
        if (!s || !SDL_SavePNG(s, path.c_str())) {
            fprintf(stderr, "capture: %s: %s\n", path.c_str(), SDL_GetError());
            ++failures;
        } else {
            printf("captured %s\n", path.c_str());
        }
        if (s) SDL_DestroySurface(s);
    };
    static const char* names[] = {"light", "dark", "deltarune", "foobar2000", "paper", "midnight", "terminal", "apollo",
                                  "spotify"};
    static_assert(std::size(names) == (size_t)ThemeMode::Count - 1);
    for (int t = (int)ThemeMode::Light; t < (int)ThemeMode::Count; ++t) {
        std::string name = names[t - 1];
        g.settings.theme = (ThemeMode)t;
        ApplyTheme();
        CloseMenus();
        if (!UiSymbolsAvailable()) {
            fprintf(stderr, "capture: %s: missing rating or auto-playlist glyphs\n", name.c_str());
            ++failures;
        }
        Draw();
        CapturePump();
        save(name);
        if (t <= (int)ThemeMode::Dark && !g.rows.empty()) {
            // Folder access uses search on this port; include a path-only phrase in the reference.
            std::wstring dir = g_lib.Str(g_lib[g.rows.front()].dir);
            g.search = L"\"" + FileNameOf(DirectoryOf(dir)) + L"/" + FileNameOf(dir) + L"\"";
            RebuildRows();
            if (g.rows.empty()) {
                fprintf(stderr, "capture: folder path search returned no tracks\n");
                ++failures;
            }
            save(name + "-folders");
            g.search.clear();
            RebuildRows();
        }
        if (t == (int)ThemeMode::Foobar) {
            g_folders.open = true;
            save(name + "-library-folders");
            g_folders.open = false;
        }
        auto menus = BarMenus();
        for (size_t i = 0; i < menus.size(); ++i) {
            bool all = t <= (int)ThemeMode::Dark;
            if (!all && menus[i] != 0 && menus[i] != 5) continue;
            OpenBarMenu((int)i);
            std::string menu = Plain(ui::kMenuBar[menus[i]]);
            std::transform(menu.begin(), menu.end(), menu.begin(), ::tolower);
            save(name + "-menu-" + menu);
            if (menus[i] == 5) {  // View > Theme
                HoverMenu(0, 0);
                save(name + "-menu-view-theme");
            }
            if (menus[i] == 2 && all) {  // Playback > ReplayGain
                const auto& items = g_popups[0].items;
                for (size_t k = 0; k < items.size(); ++k)
                    if (items[k].label == "ReplayGain") HoverMenu(0, (int)k);
                save(name + "-menu-playback-replaygain");
            }
            CloseMenus();
        }
        if (t <= (int)ThemeMode::Dark && !g.rows.empty()) {  // the dialogs the Linux build adds
            OpenEqualizer();
            save(name + "-equalizer");
            ClosePanel();
            SelectOnly(0);
            OpenTagEditor({g.rows[0]});
            save(name + "-edit-tags");
            ClosePanel();
            OpenPreferences();
            save(name + "-preferences");
            ClosePanel();
        }
        // The first-run Library (Albums with the browser), and in light and dark the other two views,
        // as tools/capture-ui.ps1 takes them; foobar2000 and Apollo have layouts of their own.
        if (t != (int)ThemeMode::Foobar && t != (int)ThemeMode::Apollo) {
            const struct { LibraryMode mode; bool browser; const char* suffix; } views[] = {
                {LibraryMode::Albums, true, "-albums"}, {LibraryMode::AlbumTracks, false, "-album-tracks"},
                {LibraryMode::Artists, false, "-artists"}};
            for (const auto& v : views) {
                if (v.mode != LibraryMode::Albums && t > (int)ThemeMode::Dark) continue;
                g.selected.assign(g.rows.size(), 0);  // as a fresh start: nothing selected
                view(v.mode, v.browser);
                Draw();
                CapturePump();  // the covers at the views' sizes
                Draw();
                CapturePump();
                save(name + v.suffix);
            }
            view(LibraryMode::Tracks, false);
        }
    }
    return failures;
}

}  // namespace lx
