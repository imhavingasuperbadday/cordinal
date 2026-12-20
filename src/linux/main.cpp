// cordinal for Linux: start-up, the event loop and shutdown.
//
//   cordinal [files or folders...]   opens them in Now Playing and plays (or hands them to the
//                                    cordinal already running)
//   cordinal --play-pause | --play | --pause | --stop | --next | --previous
//                                    controls the running cordinal (through MPRIS)
//   cordinal --check-layout          compares the window's layout with the Windows build's (ui_spec.h)
//   cordinal --capture-ui DIR        renders every theme and menu into DIR (linux/capture-ui.sh)
#include "alternate_ui.h"
#include "big_ui.h"
#include "headphones_ui.h"
#include "app.h"
#include "customcover.h"
#include "metadata_fetch.h"
#include "musicbrainz.h"
#include "radio_ui.h"
#include "discover_ui.h"
#include "search_online_ui.h"
#include "cover.h"
#include "panels.h"
#include "peaks.h"
#include "text.h"
#include "ui.h"
#include "waybar.h"


#include <clocale>
#include <csignal>
#include <cstring>
#include <unistd.h>

namespace lx {

App g;

namespace {

struct Message {
    UINT msg;
    WPARAM wp;
    LPARAM lp;
};
std::mutex g_queueMx;
std::deque<Message> g_queue;
Uint32 g_wakeEvent = 0;

void Dispatch(const Message& m) {
    switch (m.msg) {
        case WM_ENGINE: OnEngineEvent((EngineEvent)m.wp, (unsigned long long)m.lp); break;
        case WM_APP_SCAN: OnScanResult(reinterpret_cast<ScanResult*>(m.lp), m.wp == 1); break;
        case WM_APP_TAGS: AcceptTags(reinterpret_cast<std::vector<TagResult>*>(m.lp)); break;
        case WM_APP_CHAPTERS: AcceptChapters(reinterpret_cast<ChapterResult*>(m.lp)); break;
        case WM_APP_COVER: SetCover(reinterpret_cast<CoverImage*>(m.lp)); break;
        case WM_APP_THUMB: SetThumb(reinterpret_cast<CoverImage*>(m.lp)); break;
        case WM_APP_PEAKS: OnPeaksReady((uint32_t)m.wp); break;
        case WM_APP_REMOTE: OnRemote((Remote)m.wp, m.lp); break;
        case WM_APP_WEB: TickWeb(); g.redraw = true; break;
        case WM_APP + 30: OnFoldersChosen(reinterpret_cast<std::vector<std::wstring>*>(m.lp)); break;
        case WM_APP_RG: FinishReplayGain(m.wp, m.lp); break;
        case WM_APP_TAGWRITE: OnTagWriteMessage(m.wp, m.lp); break;
        case WM_APP_CONVERT: OnConvertMessage(m.wp, m.lp); break;
        case WM_APP_RIP: OnRipMessage(m.wp, m.lp); break;
        case WM_APP_EXPAND: OnExpanded(); break;
        case WM_APP_UNINSTALLED_GAMES: AskRemoveUninstalledGames(); break;
        case WM_APP_CHAPTERS_ONLINE: OnOnlineChaptersMessage(m.lp); break;
        case WM_APP_ORGANIZE: OnOrganizeDone(); break;
        case WM_APP_COPY: OnCopyMessage(m.wp, m.lp); break;
        case WM_APP_SEND: OnSendToPhoneMessage(m.wp, m.lp); break;
        case WM_APP_COLLECTION: OnCollectionMessage(m.wp, m.lp); break;
        case WM_APP_SPEAKERS: OnSpeakersFound(m.lp); break;
        case WM_APP_IPOD: OnIpodMessage(m.wp, m.lp); break;
        case WM_APP_COVERFETCH: OnCoverFetchMessage(m.wp, m.lp); break;
        case WM_APP_ARTISTINFO: OnArtistInfoMessage(m.wp, m.lp); break;
        case WM_APP_WEBFETCH_ADDED: OnWebFetchAdded(m.lp); break;
        case WM_APP_WEBFETCH_UPDATED: OnWebFetchUpdated(m.wp, m.lp); break;
        case WM_APP_WEBFETCH_NOTICE: OnWebFetchNotice(m.lp); break;
        case WM_APP_WEBFETCH_LISTS: OnWebFetchLists(m.lp); break;
        case WM_APP_WEBFETCH_DONE: OnWebFetchDone(m.lp); break;
        case WM_APP_RADAR: OnReleaseRadarMessage(m.wp, m.lp); break;
        case WM_APP_DISCOVER: OnDiscoverMessage(m.wp, m.lp); break;
        case WM_APP_ONLINE_SEARCH: OnOnlineSearchMessage(m.wp, m.lp); break;
        case WM_APP_ONLINE_RESOLVE: OnOnlineResolveMessage(m.wp, m.lp); break;
        case WM_APP_PICKER_ONLINE: OnPickerOnlineMessage(m.wp, m.lp); break;
        case WM_APP_ALBUMTAG: OnAlbumTagMessage(m.lp); break;
        case WM_APP_DUPLICATES: OnDuplicatesMessage(); break;
        case WM_APP_LINT: OnLintMessage(); break;
        case WM_APP_PLAYLIST_FILE: OnPlaylistFile(m.wp, m.lp); break;
        case WM_APP_LISTENBRAINZ: OnListenBrainzMessage(m.wp, m.lp); break;
        case WM_APP_LYRICS: OnLyricsLoaded(m.lp); break;
        case WM_APP_HELPER: OnHelperMessage(m.wp, m.lp); break;
        case WM_APP_GAME: OnGameResult(m.lp); break;
        case WM_APP_FILE: OnFileChosen((int)m.wp, reinterpret_cast<std::wstring*>(m.lp)); break;
        case WM_APP + 32: OnMigration(m.wp,m.lp); break;
        case WM_APP + 95: OnRelocateFolderChosen(reinterpret_cast<std::wstring*>(m.lp)); break;
        default: break;
    }
}

void DrainMessages() {
    for (;;) {
        Message m;
        {
            std::lock_guard lock(g_queueMx);
            if (g_queue.empty()) return;
            m = g_queue.front();
            g_queue.pop_front();
        }
        Dispatch(m);
    }
}

}  // namespace

// Files and folders from the command line (or a file manager), once expanded: into Now Playing, the
// first plays.
void OpenFiles(const std::vector<std::wstring>& files, bool play) {
    if (files.empty()) return;
    std::vector<TrackId> ids, unread;
    for (auto& f : files) {
        TrackId id = g_lib.Add(f);
        ids.push_back(id);
        if (!g_lib[id].Loaded()) unread.push_back(id);
    }
    QueueTags(unread);
    const int np = EnsureNowPlayingTab();
    auto& items = g.playlists[np].items;
    int first = (int)items.size();
    std::vector<TrackId> before = items;
    items.insert(items.end(), ids.begin(), ids.end());
    RecordPlaylistEdit(g.playlists[np], std::move(before), L"add");
    g.libraryDirty = true;
    SetActiveTab(np);
    if (play) PlayFromQueue(first);
}

// Runs the worker hand-offs until the scan, the tags and the album covers are done (at most 30 s).
void CapturePump() {
    uint64_t start = SDL_GetTicks(), quiet = 0;
    while (SDL_GetTicks() - start < 30000) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {}
        TickPackGlobalKeys();
        TickHelperVisualizers();
        DrainMessages();
        if (g.rowsRevision != g_lib.Revision()) RebuildRows();
        bool tags;
        {
            std::lock_guard lock(g.tagMx);
            tags = !g.tagQueue.empty() || g.tagBusy;
        }
        if (g.scanning || tags || UiBusy()) quiet = 0;
        else if (!quiet) quiet = SDL_GetTicks();
        else if (SDL_GetTicks() - quiet > 600) return;
        SDL_Delay(20);
    }
}

void OnRemote(Remote r, LPARAM value) {
    switch (r) {
        case Remote::PlayPause: TogglePause(); break;
        case Remote::Play:
            if ((g.playing == kNone && !RadioPlaying()) || IsPaused()) TogglePause();
            break;
        case Remote::Pause:
            if ((g.playing != kNone || RadioPlaying()) && !IsPaused()) TogglePause();
            break;
        case Remote::Stop:
            HoldPendingOpens();
            Stop();
            break;
        case Remote::Next: Next(); break;
        case Remote::Previous: Previous(); break;
        case Remote::Raise:
            if (g.lightweight) {  // Show cordinal, or cordinal started again: the way out of Lightweight mode
                LeaveLightweight();
                break;
            }
            SDL_RestoreWindow(g.window);
            SDL_RaiseWindow(g.window);
            break;
        case Remote::Quit: g.quit = true; break;
        case Remote::Seek: SeekTo(g.engine.Position() + value / 1e6); break;
        case Remote::SetPosition: SeekTo(value / 1e6); break;
        case Remote::SetVolume:
            SetVolume((float)(value / 1e6));
            SaveSettings();
            break;
        case Remote::SetShuffle:
            if ((value != 0) != (g.settings.shuffle != 0)) SetShuffle(value ? kShuffleTracks : kShuffleOff);
            break;
        case Remote::SetRepeat:
            SetRepeat((Repeat)std::clamp((int)value, 0, 2));
            break;
        case Remote::SetRate: {
            // The audible rate is speed times tempo; the tempo stays what the user set, and the
            // speed moves so their product is what the client asked to hear.
            const double tempo = g.settings.tempo > 0 ? g.settings.tempo : 1;
            SetSpeed(std::clamp(value / 1e6 / tempo, 0.25, 4.0));
            SaveSettings();
            break;
        }
        case Remote::Open: {
            std::unique_ptr<std::vector<std::wstring>> paths(reinterpret_cast<std::vector<std::wstring>*>(value));
            ExpandPaths(*paths, Opening::Play);
            SDL_RaiseWindow(g.window);
            break;
        }
        case Remote::ToggleStartOnLogin: ToggleStartOnLogin(); break;
        case Remote::ToggleLightweight: ToggleLightweight(); break;
        case Remote::PickSong: OpenSongPickerFromTray(); break;
        case Remote::TestMenu:
        case Remote::TestPopup: {  // the e2e test's menu walk (mpris.cpp, TestMenuMethod)
            std::unique_ptr<std::string> path(reinterpret_cast<std::string*>(value));
            const std::string result = WalkMenu(*path, r == Remote::TestPopup);
            if (const char* file = getenv("CORDINAL_TEST_MENU"); file && *file)
                if (FILE* f = fopen(file, "wb")) {
                    fprintf(f, "%s\n", result.c_str());
                    fclose(f);
                }
            break;
        }
    }
}

int Run(int argc, char** argv) {
    setlocale(LC_ALL, "");
    // Numbers in settings.ini, ReplayGain tags and AutoEq text always use a decimal point.
    setlocale(LC_NUMERIC, "C");
    // One cordinal at a time: hand files or a command to the one running.
    // The parity checks run on their own, without a display or another cordinal: an offscreen window
    // at scale 1, the Windows build's default size.
    // Waybar's module (waybar.cpp): a process of its own that only watches the running cordinal.
    if (argc == 2 && !strcmp(argv[1], "--waybar")) return waybar::RunModule();
    std::string captureDir;
    bool checkLayout = argc == 2 && !strcmp(argv[1], "--check-layout");
    if (argc == 3 && !strcmp(argv[1], "--capture-ui")) captureDir = argv[2];
    bool parity = checkLayout || !captureDir.empty();
    bool safeMode = false;
    std::vector<std::string> rawArgs;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--safe") || !strcmp(argv[i], "--safe-mode")) safeMode = true;
        else rawArgs.push_back(argv[i]);
    }
    std::vector<std::string> forward;
    bool command = !parity && !safeMode && rawArgs.size() == 1 && rawArgs[0].size() >= 2 && rawArgs[0][0] == '-' &&
                   rawArgs[0][1] == '-';
    for (const auto& arg : rawArgs) {
        std::string a = arg;
        if (!command && a[0] != '/') {
            char* full = realpath(arg.c_str(), nullptr);
            if (full) a = full;
            free(full);
        }
        forward.push_back(a);
    }
    if (!parity && !safeMode && ForwardToRunning(forward)) return 0;
    if (command) {
        fprintf(stderr, "cordinal isn't running\n");
        return 1;
    }
    std::vector<std::wstring> paths;
    for (size_t i = 0; i < rawArgs.size() && !parity; ++i) {
        std::wstring full(4096, L'\0');
        DWORD n = GetFullPathNameW(compat::Widen(rawArgs[i].c_str()).c_str(), (DWORD)full.size(), full.data(), nullptr);
        full.resize(n < full.size() ? n : 0);
        if (!full.empty()) paths.push_back(full);
    }

    SplitCodeMappings();
    signal(SIGPIPE, SIG_IGN);  // aborted clipboard/socket writes must not kill the player
    SDL_SetAppMetadata("cordinal", "0.1.24", "cordinal");
    SDL_SetHint(SDL_HINT_VIDEO_WAYLAND_PREFER_LIBDECOR, "1");
    if (parity) SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS)) {
        fprintf(stderr, "cordinal: %s\n", SDL_GetError());
        return 1;
    }
    g.safeMode = safeMode;
    InitPaths();
    InitRadio();
    if (!g.safeMode) LoadSettings();
    StartTagWorker();
    LoadLibraryFile();
    customcover::Start(g.dataDir);  // before any cover is decoded
    musicbrainz::Start(g.dataDir, g.settings.musicBrainzLookup);
    online::Start(g.dataDir);

    Settings& s = g.settings;
    if (parity) {
        s.windowW = ui::kLayoutWidth;
        s.windowH = ui::kMenuBarHeight + (checkLayout ? ui::kLayoutHeight : 662);
        s.maximized = false;
    }
    // Drawing is software (src/linux/platform/render.cpp) into shared memory the window system
    // shows (MIT-SHM on X11, wl_shm on Wayland): no GPU driver is loaded into the process.
    g.window = SDL_CreateWindow("cordinal", s.windowW, s.windowH, SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY |
                                                                     (s.maximized ? SDL_WINDOW_MAXIMIZED : 0));
    if (!g.window) {
        fprintf(stderr, "cordinal: %s\n", SDL_GetError());
        return 1;
    }
    SDL_SetWindowMinimumSize(g.window, 520, 320);
    // The cardinal for the title bar and the task switcher (desktops that read it from the .desktop file
    // show the installed icon instead).
    CoverImage icon{};
    std::string_view png = AppIcon(64);
    if (DecodeCover(std::string(png), 64, icon)) {
        if (SDL_Surface* surface = SDL_CreateSurfaceFrom(icon.width, icon.height, SDL_PIXELFORMAT_ABGR8888, icon.rgba.data(), icon.width * 4)) {
            SDL_SetWindowIcon(g.window, surface);
            SDL_DestroySurface(surface);
        }
    }
    // Software keeps the GPU driver's memory and threads out of the process; a full redraw fits in a
    // frame, and frames are drawn only when something changes. Preferences can choose the GPU instead.
    // Native Wayland has no window surface, so SDL's software renderer cannot start there. Try the
    // chosen mode first and the other one second, rather than leaving the user with no window at all.
    const bool software = parity || !s.gpuDrawing;
    g.renderer = SDL_CreateRenderer(g.window, software ? SDL_SOFTWARE_RENDERER : nullptr);
    if (!g.renderer && !parity) {
        std::string chosen = SDL_GetError();
        g.renderer = SDL_CreateRenderer(g.window, software ? nullptr : SDL_SOFTWARE_RENDERER);
        if (g.renderer)
            fprintf(stderr, "cordinal: %s; falling back to %s drawing\n", chosen.c_str(),
                    software ? "graphics card" : "software");
    }
    if (!g.renderer) {
        fprintf(stderr, "cordinal: %s\n", SDL_GetError());
        return 1;
    }
    // The preference follows the renderer that actually started, so the next launch does not retry
    // a mode this display cannot run.
    if (!parity) s.gpuDrawing = std::string_view(SDL_GetRendererName(g.renderer)) != SDL_SOFTWARE_RENDERER;
    SDL_SetRenderVSync(g.renderer, 1);
    SDL_SetRenderDrawBlendMode(g.renderer, SDL_BLENDMODE_BLEND);
    g.scale = parity ? 1 : SDL_GetWindowDisplayScale(g.window);
    if (g.scale <= 0) g.scale = 1;
    if (!InitText(g.renderer, g.scale, ThemeInfo(s.theme))) {
        fprintf(stderr, "cordinal: no usable font (install a sans-serif font, e.g. noto-fonts)\n");
        return 1;
    }

    // Worker threads post here; the event loop wakes and dispatches on this thread.
    g_wakeEvent = SDL_RegisterEvents(1);
    SetPostMessageHandler([](HWND, UINT msg, WPARAM wp, LPARAM lp) {
        {
            std::lock_guard lock(g_queueMx);
            g_queue.push_back({msg, wp, lp});
        }
        SDL_Event e{};
        e.type = g_wakeEvent;
        SDL_PushEvent(&e);
    });

    std::wstring error;
    // The engine only posts events for a non-null target. The Linux compatibility layer routes
    // this handle to the UI queue, just as it does for the waveform worker below.
    if (!g.engine.Init(reinterpret_cast<HWND>(&g), error)) ShowMessage(error);
    SetVolume(s.volume);
    // The remembered playback rates (LoadSettings) apply before the first track plays.
    g.engine.SetSpeed(s.speed);
    g.engine.SetTempo(s.tempo);
    g.engine.SetPitch(s.tuningHz / 440.0);
    if (s.exclusive) g.engine.SetExclusive(true);
    if (s.upmix) g.engine.SetUpmix(true);
    g.engine.SetOutputDevice(s.outputDevice);
    g.engine.SetEq(s.eq);
    ApplyEffects();
    RefreshGains();  // the limiter follows ReplayGain
    StartCovers();
    // Waveforms are cached beside the other caches: $XDG_CACHE_HOME/cordinal/peaks.
    const char* cache = getenv("XDG_CACHE_HOME");
    const char* home = getenv("HOME");
    std::string cacheDir = cache && *cache == '/' ? cache : std::string(home ? home : "/tmp") + "/.cache";
    // peaks.cpp tells a window when a waveform is done; any handle reaches this thread's queue here.
    StartPeaks(reinterpret_cast<HWND>(&g), WM_APP_PEAKS, compat::Widen((cacheDir + "/cordinal/peaks").c_str()));
    StartMpris();
    if (!parity) StartHeadphones();
    InitConvert();
    StartScanner();
    g.active = std::clamp(s.activeTab, 0, (int)g.playlists.size() - 1);
    InitUi();
    if (!parity) InitializePresentation();
    if (g.settings.alwaysOnTop) SDL_SetWindowAlwaysOnTop(g.window, true);
    SetActiveTab(g.active);
    if (!g.safeMode) {
        LoadPacks();
        LoadHelpers();
    }
    ResetPreferenceSuggestions();
    if (!g.safeMode) InitWeb();
    InitScrobble();
    if (!paths.empty()) ExpandPaths(paths, Opening::Play);
    else if (!parity && !g.safeMode) ReopenLastTrack();  // the last session's song, paused or playing, as Preferences asks
    // Coming back: offer songs left partway and ones gone quiet, unless all there is is the song just reopened.
    if (paths.empty() && !parity && !g.safeMode && HasComebacks()) OpenComebacks(false);
    if (g.safeMode)
        ShowMessage(L"Safe mode: packs, helpers, custom theme, saved settings, and auto-resume are off for this session.");
    else if (s.folders.empty() && paths.empty())
        ShowMessage(L"Add your music: Library \x25B8 Library folders...");
    // Diagnostics leave the user's profile untouched.
    if (checkLayout) {
        int off = CheckLayout();
        if (off) printf("%d layout or pack checks failed\n", off);
        else printf("The layout matches Windows; pack checks passed.\n");
        fflush(stdout);
        _exit(off ? 1 : 0);
    }
    if (!captureDir.empty()) {
        CapturePump();
        int failed = CaptureUi(captureDir);
        fflush(stdout);
        _exit(failed ? 1 : 0);
    }

    MaybeOfferSteamSoundtracks();

    uint64_t lastTick = 0;
    while (!g.quit) {
        // A window nobody can see (minimized on X11, suspended by the Wayland compositor) draws
        // nothing, as a window Lightweight mode hides; its redraw waits for it to show again, which
        // sends an expose. On a laptop that leaves a minimized player playing with one wakeup a second.
        const bool unseen = LightweightHidesWindow() ||
                            (SDL_GetWindowFlags(g.window) & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_OCCLUDED));
        // Wake for the clock while something plays (and the search box's caret blinks).
        int timeout = (g.playing != kNone || RadioPlaying()) && !IsPaused() ? 250 : g.searchFocused ? 530 : 2000;
        if (unseen) timeout = std::max(timeout, 1000);  // no clock to show, nothing to draw
        if (InternetRadio().browser && InternetRadio().browser->Searching()) timeout = std::min(timeout, 250);
        if (HelperVisualizersRunning()) timeout = std::min(timeout, 16);
        if (CanvasScrollAnimating() && !unseen) timeout = std::min(timeout, 16);
        if (UiAnimating() && !unseen) timeout = SeekAnimationOnly() && !g.settings.wave60Fps ? 33 : ui::kFoobarFrameMs;
        if (PlaylistImportPending()) timeout = 0;
        if (int wait = PackGlobalKeysWaitMs(); wait >= 0) timeout = std::min(timeout, wait);
        if (WebRunning()) timeout = std::min(timeout, 20);
        if (PanelReplanPending()) {  // the organize preview, once typing pauses
            timeout = std::min(timeout, 100);
            g.redraw = true;
        }
        if (OnlineSearchVisible() || PickerOnlinePending()) timeout = std::min(timeout, 50);
        if (g.rowsRevision != g_lib.Revision()) {  // the list is behind the library: catch up shortly
            timeout = 150;
            g.redraw = true;
        }
        SDL_Event e;
        if (SDL_WaitEventTimeout(&e, timeout)) {
            do {
                if (e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) g.quit = true;
                else if (e.type != g_wakeEvent) HandleEvent(e);
            } while (SDL_PollEvent(&e));
        }
        TickPackGlobalKeys();
        TickHelperVisualizers();
        TickCanvasScroll();
        DrainMessages();
        TickPlaylistImport();
        OnlineSearchTick();
        PickerOnlineTick();
        RadioTick();
        if (WebRunning()) TickWeb();
        uint64_t now = SDL_GetTicks();
        if (now - lastTick >= 250) {
            lastTick = now;
            TickAlternate();
            HeadphonesTick();
            LeanTick();
            PlaybackTick();
            DiscordTick();
            PreferenceTick(LastInputTicks());
            if (musicbrainz::Tick()) {
                InvalidateCellCache();
                RebuildRows();
                g.libraryDirty = true;
                g.redraw = true;
            }
            MaybeAutoMeasure(false);
            SyncTick();  // a pass about once a minute while a sync folder is chosen
            MemoryTick();
            if (g.searchFocused || now < g.messageUntil + 300) g.redraw = true;
            else if (g.playing != kNone || RadioPlaying()) g_clockDue = true;
        }
        if (g.libraryDirty && now - g.lastSave > 5 * 60 * 1000) SaveLibraryFile(false);
        const bool seekOnly = SeekAnimationOnly();
        if (UiAnimating() && !seekOnly) g.redraw = true;
        if (!unseen) {  // a hidden window keeps its redraw for when it shows again
            if (g_clockDue && !g.redraw && !RenderClock()) g.redraw = true;
            if (g.redraw) Render();
            else if (seekOnly && !g_clockDue) RenderSeek();
            g_clockDue = false;
        }
    }

    // Window size and the rest, then the library (play counts, playlists).
    LeaveLightweight(false);  // the size it chose goes back for next time
    LeaveMini();  // the window size to remember is the full window's
    SavePresentationWindow();
    SaveSettings();
    StopPlaylistFiles();
    StopMigration();
    StopConverter();
    StopRipper();
    StopOrganizer();
    StopCopier();
    StopSendToPhone();
    StopCollection();
    StopIpod();
    StopArtistInfo();
    StopWebFetch();
    StopDiscord();
    StopCoverFetch();
    StopExpanders();
    FlushAutomaticPreferences();
    StopWeb();
    StopScrobble();
    StopPackGlobalKeys();
    StopAlternate();
    StopHeadphones();
    StopHelpers();
    ShutdownSounds();
    StopReplayGain();
    StopDuplicates();  // files it already moved take their history with them before the save
    StopLint();
    Stop();  // finish the current listening session before saving the library
    SyncFinish();  // publishes this PC's changes before the last save
    ShutdownRadio();
    DiscoverShutdown();
    OnlineChaptersShutdown();
    StopOnlineSearch();
    StopPickerOnline();
    musicbrainz::Stop();
    StopTagWriter();
    StopMpris();
    g.scanner.Stop();
    StopTagWorker();
    StopCovers();
    StopLyrics();
    StopPeaks();
    SetPostMessageHandler(nullptr);
    DrainMessages();
    SaveLibraryFile(true);
    g.engine.Shutdown();
    ShutdownUi();
    ShutdownText();
    SDL_DestroyRenderer(g.renderer);
    SDL_DestroyWindow(g.window);
    FinishMigration();
    SDL_Quit();
    return 0;
}

}  // namespace lx

int main(int argc, char** argv) { return lx::Run(argc, argv); }
