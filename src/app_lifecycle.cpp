// Main-window startup, idle work and ordered shutdown.
#include "app.h"
#include "app_shelf.h"
#include "app_search_online.h"
#include "app_web.h"
#include "app_editions.h"
#include "app_helpers.h"
#include "app_discover.h"
#include "app_spotify.h"
#include "audio_output.h"

#include "customcover.h"
#include "discord.h"
#include "metadata_fetch.h"
#include "musicbrainz.h"

namespace app {

// Builds the whole UI, called once from WM_CREATE. Order matters: LoadState first so
// controls honour restored state, then arm the tag worker (it starts only when tags are
// still queued), fonts/controls, the engine, and the tick timer last so no timer fires
// against a half-built window.
void CreateMainWindow(HWND hwnd) {
    g.hwnd = hwnd;
    g.closing = false;
    g.dpi = GetDpiForWindow(hwnd);
    LoadState();
    customcover::Start(g.dataDir);  // folder only; the index loads on the first lookup
    if (!g.showFocusBoxes) SendMessageW(hwnd, WM_CHANGEUISTATE, MAKEWPARAM(UIS_SET, UISF_HIDEFOCUS), 0);
    ArmTagWorker(hwnd);
    CreateFonts();
    CreateControls(hwnd);
    CreatePointsChip(hwnd);
    CreatePanels(hwnd);
    LoadPanels();
    UpdateOrderButtons();
    ApplyFonts();
    ApplyTheme();
    if (g.safeMode) {
        g.message = L"Safe mode: packs, helpers, custom theme, saved settings, and auto-resume are off for this session.";
        g.messageUntil = GetTickCount64() + 15000;
    }
    if (!g.message.empty()) SetStatusPart(0, g.message);
    RefreshTabs();
    RestorePlaylistPosition();
    std::wstring error;
    if (!g.engine.Init(hwnd, error, true)) ShowMessage(error);
    g.engine.SetLoops(g.loops, 8.0);
    g.engine.SetCrossfade(kCrossfadeSeconds[std::clamp(g.crossfade, 0, (int)std::size(kCrossfadeSeconds) - 1)]);
    g.engine.SetEq(g.eq);
    ApplyEffects();
    g.engine.SetLimiter(g.rgOn, g.rgHeadphoneHeadroom);
    if (g.output) g.engine.SetOutputMode((OutputMode)g.output, g.asioDriver);
    g.engine.SetNativeDsd(g.nativeDsd);
    if (!g.networkSpeaker.empty()) g.engine.SetSpeaker(g.networkSpeaker);
    if (g.upmix) g.engine.SetUpmix(true);
    SetVolumePercent(g.volumePercent);
    if (g.alwaysOnTop) SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    DragAcceptFiles(hwnd, TRUE);
    UpdateInboxTab();
    StartScanner();
    SetTimer(hwnd, kUiTimer, 250, nullptr);
    Layout();
}

// Raises the parts that do not affect the first frame only after it is on screen: the tray icon,
// the media flyout and media keys, headset polling, peaks and scrobbling. On a slow launch these
// used to sit between the window being ready and its first paint. The headset poller stays down
// until a saved per-output profile exists; opening the headphones page starts it otherwise.
void FinishStartup(HWND hwnd) {
    g.startupTheme = false;
    InitTaskbar();
    InitTray();
    if (SavedOutputProfiles()) g.headsets.Start();
    InitPlatform(hwnd);
    // The last session's song, loaded and paused or playing. Files named on the command line play
    // instead, so nothing is reopened behind them. Safe mode skips auto-resume too.
    if (!g.startupPaths && !g.safeMode) ReopenLastTrack();
    // Coming back: offer songs left partway and ones gone quiet, unless all there is is the song just reopened.
    if (!g.startupPaths && !g.safeMode && HasComebacks())
        PostMessageW(hwnd, WM_COMMAND, IDM_SPOTS, 0);
    UpdateNowPlaying();
    UpdateStatus();
    FountainWake();  // ApplyTheme skipped it while the window was still hidden
    InitConvert();
    if (!g.safeMode) InitWebServer();
    musicbrainz::Start(g.dataDir, g.musicBrainzLookup);
    online::Start(g.dataDir);
}

// Ordered shutdown of every worker. Each is signalled and joined, then its already
// posted result messages are drained and handled so the heap objects they carry are
// freed and nothing is left in the message queue when the window is destroyed.
void StopAppWorkers(HWND hwnd) {
    DestroyRadio();
    DestroyShelf();
    DiscoverShutdown();
    OnlineChaptersShutdown();
    StopOnlineSearch();
    StopSpotify();
    musicbrainz::Stop();
    StopHelpers();  // first: it ends helper programs that workers below may be waiting on
    StopLyrics();
    StopBackup();
    StopWebServer();
    StopSpeakers(hwnd);
    g.headsets.Stop();
    StopBackgroundJobs();
    StopSteamDiscovery();
    FlushPendingPreferences();
    KillTimer(hwnd, kUiTimer);
    KillTimer(hwnd, kBusyTimer);
    KillTimer(hwnd, kSearchTimer);
    KillTimer(hwnd, kOnlineSearchTimer);
    KillTimer(hwnd, kSpotifySearchTimer);
    KillTimer(hwnd, kPrefsTimer);
    g.scanner.Stop();
    StopTagWriter();
    StopOrganizer();
    StopConverter();
    StopRipper();
    StopDuplicates();  // files it already moved take their history with them before the save
    StopLint();
    StopCopier();
    StopSendToPhone();
    StopCollection();
    StopIpod();
    StopArtistInfo();
    StopWebFetch();
    discord::Stop();  // its cover lookups use the online cache, which StopCoverFetch saves and closes
    StopCoverFetch();
    MSG completed;
    while (PeekMessageW(&completed, hwnd, WM_APP_TAGWRITE, WM_APP_TAGWRITE, PM_REMOVE))
        OnTagWriteMessage(completed.wParam, completed.lParam);
    while (PeekMessageW(&completed, hwnd, WM_APP_ORGANIZE, WM_APP_ORGANIZE, PM_REMOVE))
        OnOrganizeDone(completed.lParam);
    StopGroupArt();
    {
        std::lock_guard<std::mutex> lock(g.tagMx);
        g.tagQuit = true;
    }
    g.tagCv.notify_all();
    if (g.tagWorker.joinable()) g.tagWorker.join();
    MSG tagMessage;
    while (PeekMessageW(&tagMessage, hwnd, WM_APP_META, WM_APP_META, PM_REMOVE))
        AcceptTagBatch(reinterpret_cast<std::vector<TagResult>*>(tagMessage.lParam));
    g.rgCancel = true;
    if (auto decoder = g.rgDecoder.load()) decoder->Abort();
    if (g.rgWorker.joinable()) g.rgWorker.join();
    while (PeekMessageW(&tagMessage, hwnd, WM_APP_RG, WM_APP_RG, PM_REMOVE))
        FinishReplayGain(tagMessage.wParam, tagMessage.lParam);
    while (PeekMessageW(&tagMessage, hwnd, WM_APP_SCAN, WM_APP_SCAN, PM_REMOVE))
        OnScanResult(reinterpret_cast<ScanResult*>(tagMessage.lParam), tagMessage.wParam == 1);
    g.tagQueue.clear();
    g.tagBatch.clear();
    g.tagPending.clear();
    g.tagAgain.clear();
    g.tagBatchInFlight = false;
}

// Final teardown on WM_DESTROY: workers, platform/tray/taskbar, audio engine and sfx,
// then quit the message loop.
void DestroyMainWindow(HWND hwnd) {
    StopAppWorkers(hwnd);
    ShutdownPlatform();
    ShutdownTray();
    ShutdownTaskbar();
    g.engine.Shutdown();
    sfx::Shutdown();
    PostQuitMessage(0);
}

// The kUiTimer tick (~250 ms): settle UI work in a fixed order — compaction, listening
// stats, region looping before the status paints, deferred tags, a throttled library
// refresh, status/now-playing/tray/panels/lyrics — then autosave on a long interval.
void MainTick() {
    RadioTick();
    ShelfTick();
    DiscoverTick();
    HeadphonesTick();
    ReplayGainEqTick();
    if (g.compactPending && !g.searchPending) CompactLibrary();
    TrackListening();
    FlushDeferredTags();
    AlbumGroupingTick();
    MusicBrainzTick();
    MaybeAutoMeasure(false);
    if (!g.busyTimer && AnyTrackBusy()) g.busyTimer = SetTimer(g.hwnd, kBusyTimer, 90, nullptr) != 0;
    // A window put away (Lightweight mode, the mini player) or minimized shows nothing, so the
    // rebuild waits for the show/restore hook in the window procedure instead: a scan running
    // under a hidden window would otherwise sort the library every second for rows no one sees.
    if (g.viewRevision != g_lib.Revision() && Active().IsView() && GetTickCount64() - g.viewBuilt > 1000 &&
        IsWindowVisible(g.hwnd) && !IsIconic(g.hwnd))
        RefreshViewKeepingSelection();
    UpdateStatus();
    if (g.playing != kNone) UpdateNowPlaying();
    UpdateTray();
    PanelsTick();
    LyricsTick();
    // ~20 s; Lightweight mode's hidden window ticks once a second, not four times.
    if (g.dirty && (g.ticksSinceSave += LightweightHidesWindow() ? 4 : 1) >= 80) {
        SaveLibraryNow();
    }
    SyncTick();  // a pass about once a minute while a sync folder is chosen
    FlushPendingPreferences();
    MaybeOfferPreferenceSuggestions();
    MemoryTick();
}

}  // namespace app
