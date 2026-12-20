// Playback button state (shuffle/repeat) and dispatch for every main-window command.
// OnCommand decodes the id ranges declared in app_state.h and runs the matching action.
#include "app.h"
#include "app_keys.h"
#include "app_packs.h"
#include "app_shelf.h"
#include "app_search_online.h"
#include "app_web.h"
#include "app_editions.h"
#include "app_helpers.h"
#include "app_discover.h"
#include "app_spotify.h"
#include "app_mystery.h"
#include "app_pong.h"
#include "grove_path.h"
#include "asio.h"

namespace app {

#ifndef CORDINAL_NO_GAMES
static void OpenCardinalGrove() {
    const std::wstring script = GroveScript();
    if (script.empty()) {
        ShowMessage(L"Cardinal Grove needs the tools/grove folder beside the player or in its checkout.");
        return;
    }
    // Use the installed interpreter on PATH, never the current music folder.
    std::wstring env(32768, L'\0'), python(32768, L'\0');
    DWORD n = GetEnvironmentVariableW(L"PATH", env.data(), (DWORD)env.size());
    if (n && n < env.size()) {
        n = SearchPathW(env.c_str(), L"pythonw.exe", nullptr, (DWORD)python.size(), python.data(), nullptr);
        if (n && n < python.size()) {
            python.resize(n);
            std::wstring cmd = L"\"" + python + L"\" -I -B \"" + script + L"\" --game \"" + g.libraryPath +
                               L"\" " + std::to_wstring((UINT_PTR)g.hwnd);
            STARTUPINFOW si{};
            si.cb = sizeof(si);
            PROCESS_INFORMATION pi{};
            if (CreateProcessW(python.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                               nullptr, nullptr, &si, &pi)) {
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
                return;
            }
        }
    }
    ShowMessage(L"Cardinal Grove couldn't start. Check that Python 3 and pythonw.exe are on PATH.");
}
#endif

// Tooltips and look of the shuffle, repeat and resume buttons after a change.
// g.buttons[3], [4] and [5] are those three toolbar buttons.
void UpdateOrderButtons() {
    for (int i : {3, 4, 5})
        if (g.buttons[i]) InvalidateRect(g.buttons[i], nullptr, FALSE);
    if (!g.tips) return;
    static const wchar_t* repeatTips[] = {L"Repeat: off (Ctrl+R)", L"Repeat: playlist (Ctrl+R)", L"Repeat: track (Ctrl+R)"};
    static const wchar_t* shuffleTips[] = {L"Shuffle: off (Ctrl+H)", L"Shuffle: tracks (Ctrl+H)", L"Shuffle: albums (Ctrl+H)"};
    const wchar_t* tips[] = {shuffleTips[g.shuffle], repeatTips[(int)g.repeat],
                             g.resumeOn ? L"Resume where you left off: on" : L"Resume where you left off: off"};
    for (int i = 0; i < 3; ++i) {
        SetTextIfChanged(g.buttons[3 + i], tips[i]);
        TTTOOLINFOW ti{sizeof(ti)};
        ti.uFlags = TTF_IDISHWND;
        ti.hwnd = g.hwnd;
        ti.uId = (UINT_PTR)g.buttons[3 + i];
        ti.lpszText = const_cast<wchar_t*>(tips[i]);
        SendMessageW(g.tips, TTM_UPDATETIPTEXTW, 0, (LPARAM)&ti);
    }
}

// Turning shuffle on starts a fresh pass and clears any part-played one, so it restarts
// from the current track rather than resuming an old order.
void SetShuffle(int mode) {
    if (mode && mode != g.shuffle) PlaySfx(Sfx::Dice);
    g.shuffle = mode;
    if (g.rgMode == ReplayGainMode::PlaybackOrder) RefreshGains(false);
    IniWrite(L"Player", L"Shuffle", std::to_wstring(mode));
    g.shuffleQueue.clear();
    g.shuffleStarted = false;  // a new pass starts from the current track
    RefreshNext();
    UpdateOrderButtons();
}

// Repeat is independent of shuffle and applies to the active playlist (see Repeat in
// app_state.h).
void SetRepeat(Repeat repeat) {
    g.repeat = repeat;
    IniWrite(L"Player", L"Repeat", std::to_wstring((int)repeat));
    RefreshNext();
    UpdateOrderButtons();
    UpdateStatus();
}

// Dispatch for every control and menu command. The search box's EN_CHANGE is handled
// first (debounced through kSearchTimer), then the id ranges are decoded arithmetically,
// then the table of stateless commands, then the stateful switch.
void OnCommand(int id, int code, HWND ctl) {
    if (!ctl && LeanPanelCommand(id)) return;
    if (ctl == g.search && code == EN_CHANGE) {
        if (SpotifyMode()) { if (!g.restoringView && !g.closing) SpotifySearchChanged(); return; }
        if (RadioActive()) { if (!g.restoringView) RadioSearchChanged(); return; }
        if (OnlineBrowseActive()) { if (!g.restoringView) OnlineBrowseSearchChanged(); return; }
        if (ShelfActive()) { if (!g.restoringView) ShelfSearchChanged(); return; }
        int len = GetWindowTextLengthW(g.search);
        std::wstring text(len + 1, L'\0');
        GetWindowTextW(g.search, text.data(), len + 1);
        text.resize(len);
        if (g.filter == text) return;  // restoring a tab already set its query
        bool wasEmpty = g.filter.empty();
        g.filter = text;
        if (wasEmpty != g.filter.empty()) Layout();
        else if (g.quickFilters) InvalidateRect(g.hwnd, nullptr, FALSE);
        if (!g.restoringView && !g.closing) {
            g.searchPending = true;
            g.dirty = true;
            if (!SetTimer(g.hwnd, kSearchTimer, 150, nullptr)) FlushSearch();
            OnlineSearchQueryChanged(text);
            UpdateSearchSuggest();
        }
        return;
    }
    if (id == IDC_SAVE_SEARCH) {
        SaveSearchAsAutoPlaylist();
        return;
    }
    FlushSearch();
    if (id == IDM_SKIP_SHUFFLE || id == IDM_RADIO || id == IDM_TASTE) {
        if (id == IDM_SKIP_SHUFFLE) {
            g.skipAwareShuffle = !g.skipAwareShuffle;
            IniWrite(L"Player", L"SkipAwareShuffle", g.skipAwareShuffle ? L"1" : L"0");
        } else if (id == IDM_TASTE) {
            g.taste = !g.taste;
            IniWrite(L"Player", L"Taste", g.taste ? L"1" : L"0");
        } else {
            g.radio = !g.radio;
            IniWrite(L"Player", L"Radio", g.radio ? L"1" : L"0");
        }
        for (auto& [token, info] : g.tokens) info.radioNext = UINT32_MAX;
        g.shuffleQueue.clear();
        g.shuffleStarted = false;
        RefreshNext();
        if (id == IDM_RADIO && g.radio) DiscoverMaybe();
        UpdateStatus();
        return;
    }
    // Ctrl+1..Ctrl+8 select playlists 0..7; Ctrl+9 (offset 8) always selects the last.
    if (id >= IDM_SELECT_PL_BASE && id < IDM_SELECT_PL_BASE + 9) {
        ActivatePlaylist(id == IDM_SELECT_PL_BASE + 8 ? (int)g.playlists.size() - 1 : id - IDM_SELECT_PL_BASE);
        return;
    }
    if (EditionCommand(id)) return;
    if (id == IDC_RENAME && code == EN_KILLFOCUS) {
        EndRename(true);
        return;
    }
    if (id == IDC_SHUFFLE || id == IDM_SHUFFLE || id == IDM_SHUFFLE_ALBUMS) {
        int mode = id == IDM_SHUFFLE_ALBUMS ? kShuffleAlbums : kShuffleTracks;
        SetShuffle(id == IDC_SHUFFLE ? (g.shuffle + 1) % kShuffleCount : g.shuffle == mode ? kShuffleOff : mode);
        return;
    }
    // The button cycles off -> playlist -> track -> off, like every phone player.
    if (id == IDC_REPEAT) {
        SetRepeat((Repeat)(((int)g.repeat + 1) % (int)Repeat::Count));
        return;
    }
    if (id == IDC_RESUME || id == IDM_RESUME) {
        g.resumeOn = !g.resumeOn;
        if (!g.resumeOn) {
            g.resumeTrack = kNone;
            g.resumePl = -1;
            g.resumePos = 0;
            g.resumeToken = 0;
            g.spots.clear();
        }
        UpdateOrderButtons();
        IniWrite(L"Player", L"ResumeOn", g.resumeOn ? L"1" : L"0");
        UpdateNowPlaying();
        return;
    }
    // Ctrl+R (IDM_REPEAT_BASE + All) toggles repeat; the menu's other items set their mode.
    if (id >= IDM_SIZE_BASE && id < IDM_SIZE_BASE + (int)ViewSize::Count) {
        SetViewSize((ViewSize)(id - IDM_SIZE_BASE));
        g.defaultSize = g.size;
        SavePreferences();
        return;
    }
    if (LayoutCommand(id) || WaveLookCommand(id) || ConvertCommand(id) || RipCommand(id) || CopyCommand(id) ||
        SendToPhoneCommand(id)) return;
    if (id >= IDM_PANEL_BASE && id < IDM_PANEL_BASE + (int)kPanelCount) {
        TogglePanel(id - IDM_PANEL_BASE);
        return;
    }
    if (id >= IDM_LOOPS_BASE && id <= IDM_LOOPS_BASE + 3) {
        SetLoops(id - IDM_LOOPS_BASE);
        return;
    }
    if (id >= IDM_SPEED_BASE && id < IDM_SPEED_BASE + (int)std::size(kSpeeds)) {
        SetSpeed(kSpeeds[id - IDM_SPEED_BASE]);
        return;
    }
    if (id >= IDM_TEMPO_BASE && id < IDM_TEMPO_BASE + (int)std::size(kTempos)) {
        SetTempo(kTempos[id - IDM_TEMPO_BASE]);
        return;
    }
    if (id >= IDM_TUNING_BASE && id < IDM_TUNING_BASE + (int)std::size(kTunings)) {
        SetTuning(kTunings[id - IDM_TUNING_BASE]);
        return;
    }
    if (id == IDM_TUNING_CUSTOM) {
        ShowPreferences("playback.tuning");
        return;
    }
    if (id >= IDM_REVERB_BASE && id < IDM_REVERB_BASE + (int)ReverbPreset::Count) {
        g.reverb.preset = (ReverbPreset)(id - IDM_REVERB_BASE);
        ApplyEffects();
        IniWrite(L"Effects", L"Reverb", std::to_wstring((int)g.reverb.preset));
        return;
    }
    if (id >= IDM_REVERB_MIX_BASE && id < IDM_REVERB_MIX_BASE + (int)std::size(kReverbMixes)) {
        g.reverb.mix = kReverbMixes[id - IDM_REVERB_MIX_BASE];
        if (g.reverb.preset == ReverbPreset::Off) g.reverb.preset = ReverbPreset::Room;  // choosing an amount means wanting it
        ApplyEffects();
        IniWrite(L"Effects", L"Reverb", std::to_wstring((int)g.reverb.preset));
        IniWrite(L"Effects", L"ReverbAmount", F2S(g.reverb.mix));
        return;
    }
    if (id >= IDM_REPEAT_BASE && id < IDM_REPEAT_BASE + (int)Repeat::Count) {
        Repeat r = (Repeat)(id - IDM_REPEAT_BASE);
        SetRepeat(r == Repeat::All && g.repeat == Repeat::All ? Repeat::Off : r);
        return;
    }
    if (id >= IDM_SPEAKER_BASE && id < IDM_SPEAKER_BASE + kMaxSpeakers) {
        SpeakerCommand(id);
        return;
    }
    if (id >= IDM_ASIO_DRIVER_BASE && id < IDM_ASIO_DRIVER_BASE + kMaxAsioDrivers) {
        const std::vector<AsioDriverInfo> drivers = ListAsioDrivers();
        if ((size_t)(id - IDM_ASIO_DRIVER_BASE) < drivers.size()) {
            g.asioDriver = drivers[id - IDM_ASIO_DRIVER_BASE].name;
            IniWrite(L"Player", L"AsioDriver", g.asioDriver.c_str());
            SetOutput(2);  // choosing a driver is choosing to play through it
        }
        return;
    }
    if (id >= IDM_COLUMN_BASE && id < IDM_COLUMN_BASE + ColumnTotal()) {
        ToggleColumn(id - IDM_COLUMN_BASE);
        return;
    }
    if (id >= IDM_MISSING_BASE && id < IDM_MISSING_BASE + (int)std::size(kMissingFields)) {
        ShowMissingInformation((size_t)(id - IDM_MISSING_BASE));
        return;
    }
    if (id >= IDM_RATE_BASE && id <= IDM_RATE_BASE + 10) {
        SetRating(SelectedTracks(), (uint8_t)((id - IDM_RATE_BASE) * 10));
        return;
    }
    if (id == IDM_FAVORITE) {
        auto sel = SelectedTracks();
        if (sel.empty() && g.playing != kNone && g_lib.Contains(g.playing)) sel.push_back(g.playing);
        ToggleFavorites(sel);
        return;
    }
    if (id >= IDM_ALBUM_SORT_BASE && id < IDM_ALBUM_SORT_BASE + (int)ui::AlbumSort::Count) {
        const auto next = (ui::AlbumSort)(id - IDM_ALBUM_SORT_BASE);
        if (next == ui::AlbumSort::Random) g.albumSortSeed = g.albumSortSeed * 1664525u + 1013904223u;
        g.albumSort = next;
        IniWrite(L"Library", L"AlbumSort", std::to_wstring((int)g.albumSort));
        LibViewRebuild();
        return;
    }
    if (id == IDM_QUICK_FILTER_TOGGLE) {
        g.quickFilters = !g.quickFilters;
        IniWrite(L"Library", L"QuickFilters", g.quickFilters ? L"1" : L"0");
        Layout();
        InvalidateRect(g.hwnd, nullptr, TRUE);
        return;
    }
    if (id >= IDM_QUICK_FILTER_BASE && id < IDM_QUICK_FILTER_BASE + (int)std::size(ui::kQuickFilters)) {
        int idx = id - IDM_QUICK_FILTER_BASE;
        g.activeQuickFilter = idx;
        if (!LibraryActive()) ActivatePlaylist(0);
        std::wstring q = FromUtf8(ui::kQuickFilters[idx].query);
        SetWindowTextW(g.search, q.c_str());
        FlushSearch();
        InvalidateRect(g.hwnd, nullptr, FALSE);
        return;
    }
    if (id == IDM_NEW_FOLDER || id == IDM_FILL_FOLDER || id == IDM_FILL_PL) {
        auto ids = id == IDM_NEW_FOLDER ? std::vector<TrackId>{} : SelectedTracks();
        const bool folder = id != IDM_FILL_PL;
        if (folder && !ids.empty()) {
            std::unordered_set<TrackId> seen;
            std::erase_if(ids, [&](TrackId t) { return !seen.insert(t).second; });
        }
        EndRename(true);
        g.playlists.push_back({UniquePlaylistName(folder ? L"New folder" : L"New playlist"),
                               std::move(ids), PlaylistKind::Static, folder ? "folder:0-" : ""});
        g.dirty = true;
        int created = (int)g.playlists.size() - 1;
        ActivatePlaylist(folder ? 0 : created);
        BeginRename(created);
        return;
    }
    if (id >= IDM_DEST_BASE && id < IDM_DEST_END) {
        AppendToList(id - IDM_DEST_BASE, SelectedTracks());
        return;
    }
    if (id == IDM_QUEUE_SAVE_PLAYLIST) {
        if (g.queue.empty()) return;
        std::vector<TrackId> tracks(g.queue.begin(), g.queue.end());
        NewPlaylist(L"Up next");
        Active().items = std::move(tracks);
        RebuildView();
        g.dirty = true;
        ShowMessage(L"Saved " + std::to_wstring(Active().items.size()) + L" queued tracks to \"" + Active().name + L"\".");
        return;
    }
    if (id == IDM_PLAYING_SHOW_ARTIST || id == IDM_PLAYING_SHOW_ALBUM) {
        if (g.playing == kNone || !g_lib.Contains(g.playing)) return;
        const Track& tr = g_lib[g.playing];
        if (id == IDM_PLAYING_SHOW_ARTIST) {
            StringPool::Handle artist = tr.albumArtist ? tr.albumArtist : tr.artist;
            if (!artist) { RevealPlayingTrack(); return; }
            ActivatePlaylist(0);
            for (BrowserPane& pane : g.panes) pane.selected.clear();
            std::wstring name = g_lib.Str(artist);
            std::erase(name, L'"');
            std::wstring q = L"person:\"" + name + L"\"";
            const bool unchanged = g.filter == q;
            SetWindowTextW(g.search, q.c_str());
            FlushSearch();
            if (unchanged) RebuildView();
            SetLibraryMode(LibraryMode::AlbumTracks);
        } else {
            ActivatePlaylist(0);
            bool hadPane = false;
            for (BrowserPane& pane : g.panes) {
                hadPane = hadPane || !pane.selected.empty();
                pane.selected.clear();
            }
            if (!g.filter.empty()) {
                SetWindowTextW(g.search, L"");
                FlushSearch();
            } else if (hadPane) {
                RebuildView();
            }
            if (g.libMode != LibraryMode::Albums) SetLibraryMode(LibraryMode::Albums);
            LibViewShowTrack(g.playing);
        }
        return;
    }
    if (id >= IDM_MIX_BASE && id < IDM_MIX_BASE + (int)MixPreset::Count) {
        OpenMix((MixPreset)(id - IDM_MIX_BASE));
        return;
    }
    if (PackCommand(id) || HelperMenuCommand(id)) return;
    if (id == IDM_THEME_ROBOTIC) {
        ToggleRoboticSounds();
        return;
    }
    if (id == IDM_THEME_RESET_LIGHT || id == IDM_THEME_RESET_DARK) {
        const bool dark = id == IDM_THEME_RESET_DARK;
        ResetCustomThemeColors(dark);
        ApplyTheme();
        SavePreferences();
        ShowMessage(dark ? L"Dark theme colours reset to default." : L"Light theme colours reset to default.");
        return;
    }
    if (id >= IDM_THEME_BASE && id < IDM_THEME_BASE + (int)ThemeMode::Count && ThemeAvailable((ThemeMode)(id - IDM_THEME_BASE))) {
        g.defaultTheme = g.themeMode = (ThemeMode)(id - IDM_THEME_BASE);
        ApplyTheme();
        SavePreferences();
        return;
    }
    // Commands with no notification-specific state share one dispatch loop.
    static const struct { int id; void (*run)(); } commands[] = {
        {IDM_MUTE, ToggleMute},
        {IDC_PREV, Previous},
        {IDM_PREV, Previous},
        {IDC_PLAY, TogglePause},
        {IDC_PAUSE, TogglePause},
        {IDM_PLAY_PAUSE, TogglePause},
        {IDC_STOP, Stop},
        {IDM_STOP, Stop},
        {IDC_NEXT, Next},
        {IDM_NEXT, Next},
        {IDM_SPOTS, [] { ShowSpots(); }},
        {IDM_PLAY_HISTORY, [] { ShowReview(true); }},
        {IDM_STOP_AFTER, [] { g.stopAfterCurrent = !g.stopAfterCurrent; RefreshNext(); UpdateStatus(); }},
        {IDM_ADD_FILES, [] { AddPaths(PickPaths(false), false); }},
        {IDM_ADD_FOLDER, [] { AddPaths(PickPaths(true), false); }},
        {IDM_IMPORT_M3U, ImportPlaylistFile},
        {IDM_EXPORT_M3U, ExportPlaylistFile},
#ifndef CORDINAL_LITE
        {IDM_BACKUP, BackUpProfile},
        {IDM_RESTORE_BACKUP, RestoreProfile},
        {IDM_IMPORT_STATISTICS, ImportPlaybackStatistics},
        {IDM_CANCEL_BACKUP, CancelBackup},
        {IDM_EXPORT_COLLECTION, ExportCollection},
        {IDM_IMPORT_COLLECTION, ImportCollection},
        {IDM_COLLECTION_CANCEL, CancelCollection},
#endif
        {IDM_EXIT, [] { SendMessageW(g.hwnd, WM_CLOSE, 0, 0); }},
#ifndef CORDINAL_LITE
        {IDM_WEB_SERVER, ShowWebServer},
        {IDM_RELEASE_RADAR, [] { ShowReleaseRadar(); }},
        {IDM_KEEP_DISCOVERY, DiscoverKeep},
        {IDM_IPOD_SYNC, ShowIpod},
#endif
        {IDM_REMOVE, [] { RemoveTracks(false); }},
        {IDM_CROP, [] { RemoveTracks(true); }},
        {IDM_REMOVE_DUPES, RemoveDuplicates},
        {IDM_REMOVE_DEAD, RemoveDeadItems},
        {IDM_SHOW_FAVORITES, [] { OpenMix(MixPreset::Favorites); }},
        {IDM_PIN_FOLDER, [] {
             if (!Active().Folder()) return;
             Active().rules[8] = '+';
             g.dirty = true;
             RefreshTabs();
         }},
        {IDM_COLOR_FOLDER, [] { Active().CycleColor(); g.dirty = true; RefreshTabs(); }},
        {IDM_DELETE_FOLDER, [] { if (Active().Folder()) RemovePlaylist(g.active); }},
        {IDM_NEW_PL, [] { NewPlaylist(L"New Playlist"); BeginRename(g.active); }},
        {IDM_RENAME_PL, [] {
             bool removable = Active().kind != PlaylistKind::Library && Active().kind != PlaylistKind::Inbox;
             if (!removable && GetFocus() == g.list && !CanvasActive()) StartInlineCellEdit();
             else BeginRename(g.active);
         }},
        {IDM_INLINE_EDIT, [] { StartInlineCellEdit(); }},
        {IDM_REMOVE_PL, [] {
             if (RadioActive()) CloseRadio();
             else if (OnlineBrowseActive()) CloseOnlineBrowse();
             else RemovePlaylist(g.active, true);
         }},
        {IDM_NEXT_PL, [] { ActivatePlaylist((g.active + 1) % (int)g.playlists.size()); }},
        {IDM_PREV_PL, [] { ActivatePlaylist((g.active + (int)g.playlists.size() - 1) % (int)g.playlists.size()); }},
        {IDM_TASKBAR_PROGRESS, [] { SetTaskbarProgress(!g.taskbarProgress); }},
        {IDM_MINI_PLAYER, ToggleMiniPlayer},
        {IDM_LIGHTWEIGHT, ToggleLightweight},
        // A second press while the picker is up in Lightweight mode means "the whole window".
        {IDM_QUICK_PICK, [] { if (QuickPickOpen() && g.lightweight) LeaveLightweight(); else ShowQuickPick(false); }},
        {IDM_VOLUME_UP, [] { StepVolume(true); }},
        {IDM_VOLUME_DOWN, [] { StepVolume(false); }},
        {IDM_SEEK_BACK, [] { if (g.playing != kNone) SeekBy(-10); }},
        {IDM_SEEK_FORWARD, [] { if (g.playing != kNone) SeekBy(10); }},
        {IDM_KEYBOARD, ShowKeyboardShortcuts},
        {IDM_STARTUP_DEFAULTS, [] { ShowStartupDefaults(); }},
        {IDM_PREFERENCE_ASK, [] { SetPreferenceSaving(PreferenceSaving::Ask); }},
        {IDM_PREFERENCE_AUTO, [] { SetPreferenceSaving(PreferenceSaving::Automatic); }},
        {IDM_PREFERENCE_MANUAL, [] { SetPreferenceSaving(PreferenceSaving::Manual); }},
        {IDM_PANELS_RESET, ResetPanels},
        {IDM_SMALLER, ViewSmaller},
        {IDM_LARGER, ViewLarger},
        {IDM_START_WITH_WINDOWS, ToggleStartWithWindows},
        {IDM_LYRICS, ToggleLyricsPanel},
        {IDM_FORMAT, ShowFormatWindow},
        {IDM_PREFERENCES, [] { ShowPreferences(); }},
        {IDM_COMMAND_PALETTE, ShowCommandPalette},
#ifndef CORDINAL_LITE
        {IDC_RADIO_TAB, ActivateRadio},
        {IDM_OPEN_RADIO, ActivateRadio},
        {IDC_ONLINE_TAB, [] { ActivateOnlineBrowse(false); }},
        {IDM_OPEN_ONLINE, [] { ActivateOnlineBrowse(false); }},
        {IDC_SHELF_TAB, ToggleShelf},
        {IDM_OPEN_SHELF, ToggleShelf},
        {IDM_SHELF_TO_TRAY, [] { ShelfSendToDiscTray(SelectedTracks(), false); }},
        {IDM_SHELF_SHOW, [] {
             auto sel = SelectedTracks();
             if (!sel.empty()) ShelfShowTrackOnShelf(sel.front());
             else ActivateShelf();
         }},
        {IDM_SHELF_NEW, [] { ShelfPromptNewShelfAndAssign(SelectedTracks()); }},
        {IDM_SHELF_CLEAR, [] { ShelfAssignTracksToShelf(SelectedTracks(), L""); }},
        {IDM_GAME_NAME_THAT_TRACK, [] { ShowGames(0); }},
        {IDM_POINTS, ShowPoints},
        {IDM_REVIEW, [] { ShowReview(false); }},
        {IDM_LEAN_BACK, ToggleLeanBack},
        {IDM_LISTENBRAINZ, ShowListenBrainz},
        {IDM_STEAM, AddSteamSoundtracks},
        {IDM_FIND_COVER, [] { ShowCoverSearch(SelectedTracks()); }},
        {IDM_RESTORE_COVER, [] { RestoreOriginalCovers(SelectedTracks()); }},
        {IDM_COVER_FILE, [] { ChooseCoverFile(SelectedTracks()); }},
        {IDM_COVER_PASTE, [] { PasteCover(SelectedTracks()); }},
#endif
        {IDM_EDIT_ALBUM_TAGS, [] {
             auto sel = SelectedTracks();
             if (!sel.empty()) ShowTagEditor(AlbumTracksOf(sel));
         }},
#ifndef CORDINAL_LITE
        {IDM_MAKE_ALBUM, [] { ShowAlbumMaker(SelectedTracks()); }},
#endif
        {IDM_PARSE_TAGS, [] { ShowTagParser(SelectedTracks()); }},
#ifndef CORDINAL_LITE
        {IDM_TAG_ALBUM_MB, [] { ShowAlbumTagger(SelectedTracks()); }},
#endif
        {IDM_CHAPTER_PREV, [] { JumpChapter(-1); }},
        {IDM_CHAPTER_NEXT, [] { JumpChapter(1); }},
        {IDM_PASTE_CHAPTERS, [] {
             TrackId target = g.playing != kNone && !RadioPlaying() ? g.playing : kNone;
             if (auto sel = SelectedTracks(); sel.size() == 1 && (target == kNone || GetFocus() == g.list)) target = sel[0];
             if (target != kNone) PasteChaptersFromClipboard(target);
         }},
        {IDM_CLEAR_CHAPTERS, [] {
             TrackId target = g.playing != kNone && !RadioPlaying() && HasUserChapters(g.playing) ? g.playing : kNone;
             if (auto sel = SelectedTracks(); sel.size() == 1 && HasUserChapters(sel[0])) target = sel[0];
             if (target != kNone) ClearUserChapters(target);
         }},
#ifndef CORDINAL_LITE
        {IDM_FIND_CHAPTERS, [] {
             TrackId target = g.playing != kNone && !RadioPlaying() ? g.playing : kNone;
             if (auto sel = SelectedTracks(); sel.size() == 1 && (target == kNone || GetFocus() == g.list)) target = sel[0];
             if (target != kNone) FindChaptersOnline(target);
         }},
        {IDM_FETCH_COVERS, FetchMissingCovers},
        {IDM_FETCH_COVERS_CANCEL, CancelCoverFetch},
        {IDM_ARTIST_INFO, ShowArtistInfo},
        {IDM_CANCEL_STEAM, CancelSteamDiscovery},
        {IDM_WATCH_IMPORTED, WatchImportedFolders},
        {IDM_DUPLICATES, ShowDuplicates},
        {IDM_LINT, ShowLint},
        {IDM_GAME_WHICH_CAME_FIRST, [] { ShowGames(1); }},
        {IDM_GAME_CIRCLE_PONG, ShowCirclePong},
        {IDM_GAME_GROVE, OpenCardinalGrove},
#endif
        {IDM_ABOUT, ShowAbout},
        {IDM_COLUMNS_RESET, ResetColumns},
        {IDM_COLUMNS_HIDE_EMPTY, HideEmptyColumns},
        {IDM_QUEUE_NEXT, [] { QueueTracks(SelectedTracks(), true); }},
        {IDM_QUEUE_ADD, [] { QueueTracks(SelectedTracks(), false); }},
        {IDM_QUEUE_CLEAR, ClearQueue},
        {IDM_FOLLOW_UP, [] { ApplyFollowUp(false); }},
        {IDM_FOLLOW_UP_CLEAR, [] { ApplyFollowUp(true); }},
        {IDM_QUEUE_SHOW, ToggleQueue},
        {IDM_NEW_AUTO, [] { ShowAutoPlaylistEditor(-1); }},
        {IDM_SAVE_SEARCH_AUTO, SaveSearchAsAutoPlaylist},
        {IDM_ORGANIZE_UNDO, UndoOrganize},
        {IDM_TAG_UNDO, UndoLastTagEdit},
        {IDM_UNDO, UndoLatest},
        {IDM_REDO, [] { StepPlaylistEdit(true); }},
        {IDC_VIEW4, ToggleBrowser},
        {IDM_LIBRARY_FOLDERS, ShowLibraryFolders},
#ifndef CORDINAL_LITE
        {IDM_RELOCATE_FOLDER, ShowRelocateFolder},
        {IDM_DATA_CACHES, ShowDataCaches},
        {IDM_SYNC, ShowSync},
#endif
        {IDM_REMOVE_MISSING, RemoveMissingTracks},
        {IDM_RECENT_ADDITIONS, ShowRecentAdditions},
        {IDM_INBOX_ACCEPT, [] { AcceptInbox(SelectedTracks()); }},
        {IDM_EXCLUDE, [] { ExcludeFromLibrary(SelectedTracks()); }},
        {IDM_PLAY_SEL, PlayFocusedOrFirst},
        {IDM_SHOW_IN_EXPLORER, ShowInExplorer},
        {IDM_PROPERTIES, ShowProperties},
        {IDM_EQUALIZER, ShowEqualizer},
        {IDM_HEADPHONES, ShowHeadphones},
        {IDM_ASIO_DRIVERS, ShowAsioDrivers},
        {IDM_SPEAKERS, [] { ShowSpeakers(false); }},
        {IDM_SPEAKER_SEARCH, [] { ShowSpeakers(true); }},
        {IDM_SPEAKER_HERE, [] { SpeakerCommand(IDM_SPEAKER_HERE); }},
        {IDM_ASIO_PANEL, [] {
             if (!g.engine.ShowAsioPanel())
                 ShowMessage(L"The ASIO driver's settings open while it plays: choose ASIO output and play a song.");
         }},
        {IDM_RG_ENABLE, [] {
             g.rgOn = !g.rgOn;
             IniWrite(L"ReplayGain", L"Enabled", g.rgOn ? L"1" : L"0");
             RefreshGains();
             ShowMessage(g.rgOn ? L"ReplayGain on." : L"ReplayGain off.");
         }},
        {IDM_RG_AUTO_SCAN, [] {
             g.rgAutoScan = !g.rgAutoScan;
             IniWrite(L"ReplayGain", L"AutoMeasure", g.rgAutoScan ? L"1" : L"0");
         }},
        {IDM_RG_ESTIMATE, [] {
             g.rgEstimate = !g.rgEstimate;
             IniWrite(L"ReplayGain", L"EstimateUnmeasured", g.rgEstimate ? L"1" : L"0");
         }},
        {IDM_LOUDNESS_COMP, [] {
             g.loudnessComp = !g.loudnessComp;
             ApplyEffects();
             IniWrite(L"Effects", L"LoudnessCompensation", g.loudnessComp ? L"1" : L"0");
         }},
        {IDM_NIGHT_MODE, [] {
             g.nightMode = !g.nightMode;
             ApplyEffects();
             IniWrite(L"Effects", L"NightMode", g.nightMode ? L"1" : L"0");
             ShowMessage(g.nightMode ? L"Night mode on: quiet parts are lifted and loud parts softened." : L"Night mode off.");
         }},
        {IDM_BITCRUSH, [] {
             g.bitcrush.enabled = !g.bitcrush.enabled;
             ApplyEffects();
             IniWrite(L"Effects", L"Bitcrush", g.bitcrush.enabled ? L"1" : L"0");
             ShowMessage(g.bitcrush.enabled ? L"Bitcrush on. Its depth, rate and mix are in Preferences > Effects."
                                            : L"Bitcrush off.");
         }},
        {IDM_RG_CANCEL, CancelReplayGain},
        {IDM_RG_CLEAR, [] {
             auto sel = SelectedTracks();
             if (sel.empty()) { ShowMessage(L"Select the tracks whose ReplayGain you want to clear."); return; }
             ClearReplayGain(sel);
         }},
        {IDM_RG_WRITE_TAGS, [] {
             auto sel = SelectedTracks();
             if (sel.empty()) { ShowMessage(L"Select the tracks to write ReplayGain tags for."); return; }
             WriteReplayGainTags(sel);
         }},
        {IDM_WRITE_STATISTICS, [] { WriteStatisticsTags(SelectedTracks()); }},
        {IDM_RG_SCAN_SEL, [] { ScanReplayGain(SelectedTracks()); }},
        {IDM_RG_SCAN_PL, [] { ScanReplayGain(Active().items); }},
        {IDM_RG_SCAN_ALL, [] {
             auto ids = replaygain::LibraryTracks();
             if (ids.empty()) { ShowMessage(L"There are no available library tracks to scan."); return; }
             ScanReplayGain(ids);
         }},
    };
    for (const auto& command : commands)
        if (id == command.id) {
            command.run();
            return;
        }
    switch (id) {
        case IDM_DUPLICATE_PL: DuplicatePlaylist(); break;
        case IDM_REOPEN_PL: ReopenPlaylist(); break;
        case IDM_MOVE_PL_LEFT: MoveActiveTab(-1); break;
        case IDM_MOVE_PL_RIGHT: MoveActiveTab(1); break;
        case IDM_PLAYING_PL: RevealPlayingTrack(); break;
        case IDM_CANCEL_IMPORT: {
            std::lock_guard<std::mutex> lock(g.importMx);
            g.importCancel = true;
            g.importQueue.clear();
            ShowMessage(L"Cancelling file import...");
            break;
        }
        case IDM_RELOAD_TAGS: {
            auto ids = SelectedTracks();
            for (TrackId track : ids) if (!g.tagPending.count(track)) g_lib[track].flags &= ~(Track::kLoaded | Track::kTagFailed);
            QueueTags(ids);
            break;
        }
        // The waveform's section menu (app_region.cpp) shares this switch, acting at the playhead.
        case IDM_REGION_LOOP:
        case IDM_REGION_CLEAR:
            if (CommandRegion(id, g.engine.Position())) return;
            break;
        case IDC_NP_TITLE:
            if (code == STN_CLICKED && !Resume()) {
                if (SpotifyMode()) SpotifyOpenPlayingAlbum();
                else RevealPlayingTrack();
            }
            break;
        case IDC_NP_SUB:
            if (code == STN_CLICKED && !Resume()) {
                if (SpotifyMode()) SpotifyOpenPlayingArtist();
                else OnCommand((GetKeyState(VK_SHIFT) < 0) ? IDM_PLAYING_SHOW_ARTIST : IDM_PLAYING_SHOW_ALBUM, 0, nullptr);
            }
            break;
        case IDC_SPEAKER:
            if (code == STN_CLICKED) ToggleMute();
            break;
        case IDC_TIME:
            if (code == STN_CLICKED) {
                g.timeRemaining = !g.timeRemaining;
                IniWrite(L"Player", L"TimeRemaining", g.timeRemaining ? L"1" : L"0");
                UpdateStatus();
            }
            break;
        case IDM_SELECT_ALL:
            if (CanvasActive()) LibViewSelectAll();
            else ListView_SetItemState(g.list, -1, LVIS_SELECTED, LVIS_SELECTED);
            break;
        case IDM_CLEAR:
            if (!Active().Editable()) break;
            RemapOccurrences(g.active, std::vector<uint32_t>(Active().items.size(), UINT32_MAX));
            {
                std::vector<TrackId> before;
                before.swap(Active().items);
                RecordPlaylistEdit(Active(), std::move(before), L"clear");
            }
            g.compactPending = true;
            ClearSelection();
            RebuildView();
            RefreshNext();
            g.dirty = true;
            break;
        case IDM_FIND:
            if (g.size == ViewSize::Normal && !g.layout.search) {  // a hidden search box comes back to be typed in
                g.layout.search = true;
                ApplyMainLayout();
            }
            SetFocus(g.search);
            SendMessageW(g.search, EM_SETSEL, 0, -1);
            break;
        case IDM_ALWAYS_ON_TOP:
            g.alwaysOnTop = !g.alwaysOnTop;
            IniWrite(L"Window", L"AlwaysOnTop", g.alwaysOnTop ? L"1" : L"0");
            SetWindowPos(g.hwnd, g.alwaysOnTop ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
            break;
        case IDM_GROUP_ALBUMS:
            g.groupAlbums = !g.groupAlbums;
            IniWrite(L"Window", L"GroupAlbums", g.groupAlbums ? L"1" : L"0");
            RefreshViewKeepingSelection();
            break;
        case IDM_SOUND_EFFECTS:
            g.soundEffects = !g.soundEffects;
            IniWrite(L"Player", L"SoundEffects", g.soundEffects ? L"1" : L"0");
            PlaySfx(Sfx::Milestone);  // what-cheer!
            if (g.soundEffects && g.output) ShowMessage(L"Sound effects stay silent while output is exclusive or ASIO.");
            break;
        case IDM_ORGANIZE: {
            // The selection, or the whole library when nothing is selected.
            auto ids = SelectedTracks();
            if (ids.empty())
                for (TrackId t = 0; t < (TrackId)g_lib.Count(); ++t)
                    if (g_lib[t].InLibrary()) ids.push_back(t);
            ShowOrganize(ids);
            break;
        }
        case IDM_WEBFETCH:
            ShowWebFetch();
            break;
        case IDM_OUTPUT_SHARED:
        case IDM_OUTPUT_EXCLUSIVE:
        case IDM_OUTPUT_ASIO:
            SetOutput(id == IDM_OUTPUT_ASIO ? 2 : id == IDM_OUTPUT_EXCLUSIVE ? 1 : 0);
            break;
        case IDM_EDIT_AUTO:
            if (Active().kind == PlaylistKind::Auto) ShowAutoPlaylistEditor(g.active);
            break;
        case IDC_VIEW0: case IDC_VIEW1: case IDC_VIEW2: case IDC_VIEW3:
            SetLibraryMode((LibraryMode)(id - IDC_VIEW0));
            OnMysteryHallwayStep();
            break;
        case IDM_RESCAN:
            if (g.libraryFolders.empty()) ShowLibraryFolders();
            else g.scanner.RescanAll();
            break;
        case IDM_INBOX_ACCEPT_ALL: {
            std::vector<TrackId> all;
            for (TrackId t = 0; t < (TrackId)g_lib.Count(); ++t)
                if (g_lib[t].flags & Track::kInbox) all.push_back(t);
            AcceptInbox(all);
            break;
        }
        default:
#ifndef CORDINAL_LITE
            if (id >= IDM_SHELF_ASSIGN_BASE && id < IDM_SHELF_ASSIGN_BASE + 64) {
                auto names = ShelfCustomNames();
                size_t idx = (size_t)(id - IDM_SHELF_ASSIGN_BASE);
                if (idx < names.size()) ShelfAssignTracksToShelf(SelectedTracks(), names[idx]);
            }
#endif
            break;
    }
}

}  // namespace app
