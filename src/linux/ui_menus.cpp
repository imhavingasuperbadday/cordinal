// The Linux window's menus: the menu bar, its popups and row menus, and the actions they run.
#include "alternate_ui.h"
#include "../column_menu.h"
#include "big_ui.h"
#include "chapters_user.h"
#include "coverfetch.h"
#include "headphones_ui.h"
#include "peaks.h"
#include "search_online_ui.h"
#include "shelf_ui.h"
#include "tag_parse.h"
#include "ui_internal.h"
#include "discover_ui.h"
#include "playlog.h"
#include "waybar.h"
#include "../grove_path.h"
#include "platform/platform.h"

namespace lx {

MenuItem Item(std::string label, int action, std::string shortcut, bool checked, bool enabled) {
    MenuItem m;
    m.label = std::move(label);
    m.shortcut = std::move(shortcut);
    m.action = action;
    m.checked = checked;
    m.enabled = enabled;
    return m;
}

MenuItem Separator() {
    MenuItem m;
    m.separator = true;
    return m;
}

MenuItem Radio(std::string label, int action, int arg, bool on, std::string shortcut) {
    MenuItem m = Item(std::move(label), action, std::move(shortcut), on);
    m.radio = true;
    m.arg = arg;
    return m;
}

MenuItem Submenu(std::string label, std::vector<MenuItem> items) {
    MenuItem m = Item(std::move(label), kNoAction);
    m.sub = std::move(items);
    return m;
}

// Library > Find missing information: one item per kMissingFields entry, as on Windows.
std::vector<MenuItem> MissingInfoItems() {
    std::vector<MenuItem> items;
    for (size_t i = 0; i < std::size(kMissingFields); ++i) {
        MenuItem item = Item(kMissingFields[i].label, kMissingInfo);
        item.arg = (int)i;
        items.push_back(std::move(item));
    }
    return items;
}

// The search box is the list of gaps: the tracks stay in the Library tab, ready to select and fill
// in with Edit tags (or Edit album tags), and the list shrinks as they are filled.
void ShowMissingInformation(size_t field) {
    if (field >= std::size(kMissingFields)) return;
    int library = -1;
    for (int i = 0; i < (int)g.playlists.size() && library < 0; ++i)
        if (g.playlists[i].kind == PlaylistKind::Library) library = i;
    if (library < 0) return;
    if (g.active != library || InternetRadio().active) SetActiveTab(library);
    g.search = kMissingFields[field].term;
    g.scroll = 0;
    RebuildRows();
    std::wstring what = field ? compat::Widen(kMissingFields[field].label) : L"some basic information";
    if (field) for (wchar_t& c : what) c = (wchar_t)towlower(c);
    const size_t n = g.rows.size();
    ShowMessage(!n ? L"No library track is missing " + what + L"."
                   : std::to_wstring(n) + (n == 1 ? L" track is missing " : L" tracks are missing ") + what +
                         L". Select them and press Alt+Enter to fill it in; clear the search to see everything.");
}

std::vector<MenuItem> RateItems(const double* rates, size_t count, double selected, int action) {
    std::vector<MenuItem> items;
    for (size_t i = 0; i < count; ++i) {
        char label[32];
        snprintf(label, sizeof(label), rates[i] == 1 ? "Normal" : "%gx", rates[i]);
        items.push_back(Radio(label, action, (int)i, rates[i] == selected));
    }
    return items;
}

// Playback > ReplayGain, as on Windows: on or off, and what to do to tracks. How it sounds (the
// preamp, how much loud songs keep) is set in Preferences.
std::vector<MenuItem> ReplayGainMenu() {
    bool manual = g.rgRunning && !g.rgAuto, any = !g.rows.empty();
    std::vector<MenuItem> items{Item("Enabled", kRgEnable, {}, g.settings.rg.on), Separator(),
                                Item("Scan selection", kRgScanSel, {}, false, any && !manual),
                                Item("Scan playlist", kRgScanPl, {}, false, any && !manual),
                                Item("Scan library", kRgScanAll, {}, false, replaygain::HasLibraryTracks() && !manual)};
    if (manual) items.push_back(Item("Cancel scan", kRgCancel));  // shown only while one runs
    items.push_back(Separator());
    items.push_back(Item("Clear ReplayGain", kRgClear, {}, false, any && !manual));
    items.push_back(Item("Write ReplayGain tags", kRgWrite, {}, false, any && !manual));
    return items;
}

std::vector<MenuItem> PlaylistDestinations() {
    std::vector<MenuItem> items;
    bool selected = !SelectedTracks().empty();
    items.push_back(Item("New playlist", kFillPl, {}, false, selected));
    items.push_back(Item("New folder", kFillFolder, {}, false, selected));
    for (size_t i = 0; i < g.playlists.size(); ++i)
        if (g.playlists[i].kind == PlaylistKind::Static) {
            MenuItem item = Item(Utf8(g.playlists[i].name), kAddToPlaylist, {}, false, selected);
            item.arg = (int)i;
            items.push_back(std::move(item));
        }
    return items;
}

// The menu bar's menus, with the Windows build's wording, order and shortcuts. `m` indexes ui::kMenuBar.
bool CanvasHasFocusedEdition() {
    uint32_t group = 0, edition = 0;
    return CanvasFocusedEdition(group, edition);
}

std::vector<MenuItem> FullBarMenu(int m, bool playerMenu) {
    bool editable = !g.playlists.empty() && Active().Editable(), any = !g.rows.empty();
    switch (m) {
        case 0: {
            std::vector<MenuItem> items{Item("Add files...", kAddFiles, "Ctrl+O"), Item("Import folder once...", kAddFolder, "Ctrl+Shift+O"), Separator(),
                    Item("Open playlist file...", kOpenPlaylistFile), Item("Save playlist as...", kSavePlaylistFile, "Ctrl+S"), Separator(),
                    Submenu("Collection and backups", {
                        Item("Export collection...", kExportCollection, {}, false, !CollectionBusy()),
                        Item("Import collection...", kImportCollection, {}, false, !CollectionBusy()), Separator(),
                        Item("Back up library and settings...",kBackup),Item("Restore backup...",kRestore),
                        Item("Import playback statistics...",kStatistics),
                        Item("Relocate missing folder...", kRelocateFolder)}),
                    Separator(),
                    Item("Web server...", kWebServer), Item("Scrobbling...", kListenBrainz),
                    Item("Preferences...", kPreferences, "Ctrl+,"), Item("Keyboard shortcuts...", kKeyboard), Separator(),
                    Item("Exit", kExit)};
            if (CollectionRunning()) items.insert(items.begin() + 8, Item(CollectionCancelText(), kCancelCollection));  // shown only while one runs
            return items;
        }
        case 1: {
            bool library = Active().kind == PlaylistKind::Library || Active().kind == PlaylistKind::Inbox;
            const auto selected = SelectedTracks();
            const bool hasSelection = !selected.empty();
            const bool allFavorites = hasSelection && std::all_of(selected.begin(), selected.end(),
                                                                  [](TrackId id) { return g_lib.Favorite(id); });
            std::wstring undo, redo, migUndo;
            uint64_t bestTime = 0;
            bool canUndo = CanStepPlaylistEdit(false, &undo, &bestTime);
            bool canRedo = CanStepPlaylistEdit(true, &redo);
            if (CanUndoTagEdit() && NewestTagEditTime() > bestTime) {
                canUndo = true;
                bestTime = NewestTagEditTime();
                undo = L"Undo tag edit";
            }
            if (CanUndoMigration(migUndo) && NewestMigrationTime() > bestTime) {
                canUndo = true;
                undo = migUndo;
            }
            std::vector<MenuItem> cleanup{
                    Item("Remove duplicates", kRemoveDuplicates, {}, false, editable && any),
                    Item("Remove dead items", kRemoveDead, {}, false, editable && any && !g_playlistFileBusy && !g_playlistImport)};
            if (g_checkingDead && g_playlistFileBusy)
                cleanup.push_back(Item("Cancel checking dead items", kCancelDead));
            std::vector<MenuItem> items{Item(canUndo ? ToUtf8(undo) : "Undo", kUndo, "Ctrl+Z", false, canUndo),
                    Item(canRedo ? ToUtf8(redo) : "Redo", kRedo, "Ctrl+Y", false, canRedo), Separator(),
                    Item("Select all", kSelectAll, "Ctrl+A", false, any), Item("Remove", kRemove, "Del", false, (editable || library) && any),
                    Item("Keep only selected tracks", kKeepSelected, {}, false, editable && hasSelection),
                    Item("Clear playlist", kClear, {}, false, editable && any), Separator(),
                    Item("Reload tags from files", kReloadTags, {}, false, hasSelection && !TagWriteBusy()),
                    Submenu("Clean up playlist", std::move(cleanup)),
                    Separator(), Item("Search", kFind, "Ctrl+F"), Separator(),
                    Item("Edit tags...", kEditTags, "Alt+Enter", false, g.focus >= 0 && any),
                    Submenu("Tag tools", {
                        Item("Edit album tags...", kEditAlbumTags, {}, false, hasSelection),
                        Item("Make album...", kMakeAlbum, {}, false, hasSelection),
                        Item("Guess tags from title / filename...", kParseTags, {}, false, hasSelection && !TagWriteBusy()),
                        Item("Tag album from MusicBrainz...", kTagAlbum, {}, false, hasSelection),
                        Item("Undo last tag edit", kUndoTags, {}, false, CanUndoTagEdit())}),
                    Item("Favorite", kFavorite, "Ctrl+D", allFavorites, hasSelection || g_lib.Contains(g.playing))};
            if (auto labels = HelperToolLabels(); !labels.empty()) {  // the tools of the helpers that are on
                std::vector<MenuItem> run;
                for (size_t k = 0; k < labels.size(); ++k) {
                    MenuItem tool = Item(ToUtf8(labels[k]), kHelperTool, {}, false, RunningHelperTool() < 0);
                    tool.arg = (int)k;
                    run.push_back(std::move(tool));
                }
                if (int running = RunningHelperTool(); running >= 0) run.push_back(Item("Cancel " + ToUtf8(labels[running]), kHelperCancel));
                items.push_back(Separator());
                items.push_back(Submenu("Run", std::move(run)));
            }
            return items;
        }
        case 2: {
            Repeat r = g.settings.repeat;
            static const char* const reverbNames[] = {"Off", "Room", "Hall", "Plate"};
            static const char* const mixNames[] = {"Subtle (25%)", "Light (40%)", "Medium (55%)", "Strong (75%)"};
            static constexpr float reverbMixes[] = {0.25f, 0.4f, 0.55f, 0.75f};
            std::vector<MenuItem> reverb;
            for (int i = 0; i < (int)ReverbPreset::Count; ++i)
                reverb.push_back(Radio(reverbNames[i], kReverb, i, g.settings.reverb.preset == (ReverbPreset)i));
            reverb.push_back(Separator());
            for (int i = 0; i < (int)std::size(reverbMixes); ++i) {
                MenuItem mix = Item(mixNames[i], kReverbMix, {}, std::fabs(g.settings.reverb.mix - reverbMixes[i]) < 0.005f);
                mix.arg = i;
                reverb.push_back(std::move(mix));
            }
            bool hasCh = g.playing != kNone && !RadioPlaying() && !g.chapters.empty();
            auto selCh = SelectedTracks();
            TrackId chTarget = g.playing != kNone && !RadioPlaying() ? g.playing
                             : (selCh.size() == 1 ? selCh[0] : kNone);
            std::vector<MenuItem> chapters{
                Item("Previous chapter", kChapterPrev, "Alt+Left", false, hasCh),
                Item("Next chapter", kChapterNext, "Alt+Right", false, hasCh),
                Separator(),
                Item("Paste chapters from clipboard", kPasteChapters, {}, false, chTarget != kNone),
                Item("Clear pasted chapters", kClearChapters, {}, false, chTarget != kNone && HasUserChapters(chTarget)),
                Item("Find chapters on YouTube", kFindChapters, {}, false, chTarget != kNone),
            };
            return {Item("Play / Pause", kPlayPause, "Space"), Item("Stop", kStopAction, {}, false, g.playing != kNone),
                    Item("Mute", kMute, "Ctrl+M", g.settings.volume <= 0), Item("Previous", kPrevAction, "Ctrl+Left"),
                    Item("Next", kNextAction, "Ctrl+Right"), Submenu("Jump to chapter", std::move(chapters)), Separator(),
                    Item("Shuffle", kShuffleAction, "Ctrl+H", g.settings.shuffle == kShuffleTracks),
                    Item("Shuffle albums", kShuffleAlbumsAction, {}, g.settings.shuffle == kShuffleAlbums),
                    Item("Autoplay", kRadio, {}, g.settings.radio),
                    Radio("Repeat off", kRepeatSet, (int)Repeat::Off, r == Repeat::Off),
                    Radio("Repeat playlist", kRepeatSet, (int)Repeat::All, r == Repeat::All, "Ctrl+R"),
                    Radio("Repeat track", kRepeatSet, (int)Repeat::One, r == Repeat::One),
                    Item("Stop after current", kStopAfter, {}, g.stopAfterCurrent),
                    Item("Clear the queue", kClearQueue, {}, false, !g.queue.empty()),
                    Submenu("History and resume", {
                        Item("Pick up where you left off...", kSpots, {}, false, g.settings.resumeOn),
                        Item("Play history...", kPlayHistory, {}, false, !PlayLog().empty())}), Separator(),
                    Submenu("ReplayGain", ReplayGainMenu()),
                    Submenu("Speed and pitch", {
                        Submenu("Speed (pitch follows)", RateItems(kSpeeds, std::size(kSpeeds), g.settings.speed, kSpeed)),
                        Submenu("Tempo (pitch stays)", RateItems(kTempos, std::size(kTempos), g.settings.tempo, kTempo)),
                        Submenu("Tuning (A4 Hz)", [&] {
                            std::vector<MenuItem> items;
                            for (int i = 0; i < (int)std::size(kTunings); ++i) {
                                char buf[32];
                                snprintf(buf, sizeof(buf), kTunings[i] == 440.0 ? "Normal (440 Hz)" : "%g Hz", kTunings[i]);
                                items.push_back(Radio(buf, kTuning, i, std::fabs(g.settings.tuningHz - kTunings[i]) < 0.05));
                            }
                            return items;
                        }())}),
                    Submenu("Sound effects", {
                        Submenu("Reverb", std::move(reverb)),
                        Item("Night mode", kNightMode, {}, g.settings.nightMode),
                        Item("Bitcrush", kBitcrush, {}, g.settings.bitcrush.enabled)}),
                    Separator(), Item("Equalizer...", kEqualizer, "Ctrl+E", g.settings.eq.enabled || g.settings.eq.crossfeed),
                    Item("Headphones and device settings...", kHeadphones),
                    Submenu("Output", {Radio("Shared (through the sound server)", kShared, 0, !g.settings.exclusive),
                                       Radio("Exclusive (bit-perfect)", kExclusive, 0, g.settings.exclusive)})};
        }
        case 3: {
            auto destinations = PlaylistDestinations();
            std::vector<MenuItem> items{Item("New playlist", kNewPl, "Ctrl+N"),
                    Item("New folder", kNewFolder), Item("Favorites", kMix),
                    Item("Rename playlist", kRenamePl, "F2", false, Active().kind != PlaylistKind::Library && Active().kind != PlaylistKind::Inbox),
                    Item("Close playlist", kClosePl, "Ctrl+W", false,
                         InternetRadio().active || OnlineBrowseActive() || Active().kind == PlaylistKind::Static || Active().kind == PlaylistKind::Auto ||
                             (Active().kind == PlaylistKind::NowPlaying && g.playing == kNone)),
                    Item("Duplicate playlist", kDuplicatePl, "Ctrl+Shift+D")};
            if (!destinations.empty()) items.push_back(Submenu("Add selection to playlist", std::move(destinations)));
            if (auto packLists = PackAutoPlaylistNames(); !packLists.empty()) {  // the auto-playlists the packs that are on hold
                std::vector<MenuItem> sub;
                for (size_t k = 0; k < packLists.size(); ++k) {
                    MenuItem list = Item(ToUtf8(packLists[k]), kPackPlaylist);
                    list.arg = (int)k;
                    sub.push_back(std::move(list));
                }
                items.push_back(Submenu("Add auto-playlist from a pack", std::move(sub)));
            }
            {
                // As Playlist > Mixes on Windows: the ready-made local mixes (autoplaylist.h MixPreset).
                static const char* const mixNames[] = {"Favorites", "On Repeat", "Forgotten Favorites",
                                                       "Recently Added", "Mix like this song"};
                std::vector<MenuItem> mixes;
                for (int i = 0; i < (int)MixPreset::Count; ++i) {
                    MenuItem mix = Item(mixNames[i], kMix, {}, false,
                                        i != (int)MixPreset::LikeThis || g.playing != kNone || SelectedTracks().size() == 1);
                    mix.arg = i;
                    mixes.push_back(std::move(mix));
                }
                items.push_back(Submenu("Mixes", std::move(mixes)));
            }
            items.insert(items.end(), {
                    Item("Reopen closed playlist", kReopenPl, "Ctrl+Shift+T", false, !g_closedPlaylists.empty()),
                    Submenu("Playlist tabs", {
                        Item("Move left", kMovePlLeft, "Ctrl+Shift+PageUp", false, g.active > 1),
                        Item("Move right", kMovePlRight, "Ctrl+Shift+PageDown", false, g.active > 0 && g.active + 1 < (int)g.playlists.size()),
                        Item("Next playlist", kNextPl, "Ctrl+Tab"), Item("Previous playlist", kPrevPl, "Ctrl+Shift+Tab")}),
                    Item("Save queue as playlist", kQueueSavePlaylist, {}, false, !g.queue.empty()),
                    Item("Reveal playing track", kReveal, "Ctrl+J", false, g.playing != kNone),
                    Submenu("Now playing", {
                        Item("Show playing album", kPlayingShowAlbum, {}, false, g.playing != kNone),
                        Item("Show playing artist", kPlayingShowArtist, {}, false, g.playing != kNone)}), Separator(),
                    Submenu("Auto-playlists", {
                        Item("New auto-playlist...", kNewAuto),
                        Item("Edit auto-playlist rules...", kEditAuto, {}, false, Active().kind == PlaylistKind::Auto)})});
            return items;
        }
        case 4: {
            std::vector<MenuItem> items{Item("Library folders...", kFolders),
                Item("Rescan folders", kRescan, {}, false, !g.settings.folders.empty()),
                Item("Shelf (3D library)...", kOpenShelf, "Ctrl+Shift+S", ShelfActive()), Separator(),
                Item("Add everything in the Inbox", kAcceptAllInbox, {}, false,
                     std::any_of(g.playlists.begin(), g.playlists.end(), [](const Playlist& p) { return p.kind == PlaylistKind::Inbox; })), Separator(),
                Submenu("Online music", {
                    Item("Save music from the web...", kWebFetch),
                    Item("New releases by your favorite artists...", kReleaseRadar),
                    Item("Keep the discovered song", kKeepDiscovery, "Ctrl+Alt+K", false, DiscoverCanKeep()),
                    Item("Add Steam soundtracks", kSteam, {}, false, !g_playlistFileBusy && !g_playlistImport)}),
                Submenu("File tools", {
                    Item("Organize files...", kOrganize, {}, false, !OrganizeBusy()),
                    Item("Undo last organize", kOrganizeUndo, {}, false, !OrganizeBusy()), Separator(),
                    Item("Convert...", kConvert, {}, false, !ConvertBusy() && !TagWriteBusy() && !OrganizeBusy()),
                    Item("Undo last conversion", kConvertUndo, {}, false, CanUndoConversion() && !ConvertBusy()),
                    Item("Rip CD...", kRipCd, {}, false, !RipBusy())}),
                Submenu("Copy and sync", {
                    Item("Copy to folder or device...", kCopyTo, {}, false, !CopyBusy()),
                    Item("Send to phone...", kSendPhone),
                    Item("Sync to iPod...", kIpodSync, {}, false, !IpodBusy()),
                    Item("Sync with other PCs...", kSyncFolder)}),
                Separator(),
                Submenu("Album editions", {Item("Group selected albums as editions", kGroupEditions, {}, false,
                                               CanvasSelectedAlbums().size() >= 2),
                                          Item("Album editions...", kAlbumEditions, {}, false,
                                               CanvasHasFocusedEdition()),
                                          Item("Set preferred edition", kPreferredEdition, {}, false,
                                               CanvasHasFocusedEdition()),
                                          Item("Remove edition from group", kRemoveEdition, {}, false,
                                               CanvasHasFocusedEdition()),
                                          Item("Split album group", kSplitEditions, {}, false,
                                               CanvasHasFocusedEdition()),
                                          Item("Other versions...", kEditionVersions, {}, false,
                                               SelectedTracks().size() == 1 &&
                                                   AlbumGroupForTrack(SelectedTracks().front()) != nullptr)}),
                Separator(), Submenu("Find missing information", MissingInfoItems()),
                Item("Fetch missing covers...", kFetchCovers, {}, false, !CoverFetchBusy()),
                Item("Remove recent additions (24 hours)...", kRecentAdditions),
                Item("Find duplicates...", kDuplicateAudio),
                Item("Lint my library...", kLintLibrary)};
            if (ConvertBusy()) items.push_back(Item("Cancel conversion", kCancelConvert));
            if (RipBusy()) items.push_back(Item("Cancel rip", kCancelRip));
            if (CopyBusy()) items.push_back(Item("Cancel copy", kCancelCopy));
            if (IpodBusy()) items.push_back(Item("Cancel iPod sync", kCancelIpodSync));
            if (CoverFetchBusy()) items.push_back(Item("Cancel cover search", kCancelFetchCovers));
            if (g_checkingSteam && g_playlistFileBusy) items.push_back(Item("Cancel soundtrack search", kCancelSteam));
            return items;
        }
        case 5: {
            // As View > Theme on Windows: Light and Dark, then following the system, then the themed palettes.
            std::vector<MenuItem> themes;
            for (ThemeMode t : {ThemeMode::Light, ThemeMode::Dark, ThemeMode::System})
                themes.push_back(Radio(t == ThemeMode::System ? "Follow the system" : Plain(ThemeInfo(t).name), kTheme, (int)t,
                                       g.settings.theme == t));
            themes.push_back(Separator());
            for (int t = (int)ThemeMode::Deltarune; t < ThemeTotal(); ++t)
                if (ThemeAvailable((ThemeMode)t)) themes.push_back(Radio(Plain(ThemeInfo((ThemeMode)t).name), kTheme, t, (int)g.settings.theme == t));
            // The panels, the window's sizes, Big mode's panels and the mini player are in the Layout menu.
            std::vector<MenuItem> albumSort;
            for (int i = 0; i < (int)ui::AlbumSort::Count; ++i)
                albumSort.push_back(Radio(ui::kAlbumSortNames[i], kAlbumSort, i, (int)g.settings.albumSort == i));
            std::vector<MenuItem> view = {Submenu("Theme", std::move(themes)),
                    Submenu("Online music", {Item("Radio", kOpenRadio, "Ctrl+Shift+R"),
                    Item("Online browse", kOpenOnline, "Ctrl+Shift+B")}), Item("Artist info...", kArtistInfo),
                    Item("Listening history...", kReview, "Ctrl+Shift+H"),
                    Item("Now playing", kLeanBack, "Ctrl+Shift+F"),
                    Item("Lightweight mode", kLightweight, "Ctrl+Shift+L", g.lightweight),
                    Item("Always on top", kAlwaysOnTop, {}, g.settings.alwaysOnTop),
                    Submenu("Extensions", {Item("Packs...", kPacks), Item("Helpers...", kHelpers)}),
                    Item("Command palette...", kPalette, "Ctrl+Shift+P"), Separator(),
                    Item("Group tracks by album", kGroupAlbums, {}, g.settings.groupAlbums),
                    Submenu("Sort albums", std::move(albumSort)),
                    Item("Quick filter bar", kQuickFilterToggle, {}, g.settings.quickFilters),
                    Separator(), Item("Start on login", kStartOnLogin, {}, StartsOnLogin()), Separator(),
                    Submenu("Games and stats", {Item("Name That Track...", kNameThatTrack), Item("Which Came First...", kWhichCameFirst),
                                                Item("Circle Pong...", kCirclePong), Item("Cardinal Grove...", kCardinalGrove), Separator(),
                                                Item("cordinal points...", kPoints), Item("Year in review...", kReview)})};
            if (!waybar::ConfigPath().empty())  // beside Start on login, only where Waybar is set up
                view.insert(std::find_if(view.begin(), view.end(), [](const MenuItem& m) { return m.action == kStartOnLogin; }) + 1,
                            Item("Show on the top bar", kTopBar, {}, waybar::Shown()));
            return view;
        }
        case 6: {
            // As the Windows build's Layout menu (app_custom.cpp): where to start, the player and its
            // waveform, each part, then the window's other arrangements. Customize layout... is the same
            // choices in a dialog.
            const WindowLayout& l = g.settings.layout;
            std::vector<MenuItem> items = {Item("Customize layout bar", kLayoutBar, {}, g.settings.layoutBar),
                                           Item("Quick top bar", kQuickBarToggle, {}, g.settings.quickBar),
                                           Item("Customize quick top bar...", kQuickBarEdit), Separator()};
            for (MenuItem& it : LayoutStartItems()) items.push_back(std::move(it));
            if (playerMenu) {
                auto tools = Submenu("Layout tools", std::move(items));
                items.clear();
                items.push_back(std::move(tools));
            }
            items.push_back(Separator());
            const char* docks[] = {"At the top", "At the bottom", "On the left", "On the right"};
            std::vector<MenuItem> dock;
            for (int i = 0; i < 4; ++i) dock.push_back(Radio(docks[i], kLayoutDock, i, l.dock == i));
            items.push_back(Submenu("Player position", std::move(dock)));
            const bool wave = !(l.hiddenParts & kPartWave);
            std::vector<MenuItem> waveform{Radio("Slim", kLayoutWave, 0, l.waveSize == 0), Radio("Medium", kLayoutWave, 1, l.waveSize == 1),
                                           Radio("Tall", kLayoutWave, 2, l.waveSize == 2), Separator(),
                                           Item("On a line of its own", kLayoutWaveRow, {}, l.waveOwnRow, l.dock < 2 && wave),
                                           Item("Vertical in side column", kLayoutSideVertical, {}, g.settings.sideVerticalWave, l.dock >= 2 && wave)};
            if (auto appearance = WaveAppearanceMenu(); !appearance.empty())
                waveform.push_back(Submenu("Waveform appearance", std::move(appearance)));
            items.push_back(Submenu("Waveform", std::move(waveform)));
            items.push_back(Submenu("Show", LayoutShowItems()));
            items.push_back(Item("Customize layout...", kLayout));
            items.push_back(Separator());
            items.push_back(Item("Up next", kQueuePanel, "Ctrl+Shift+Q", QueueShown()));
            items.push_back(Submenu("Window size", {Radio("Compact", kViewSize, 0, g.settings.size == ViewSize::Compact),
                Radio("Normal", kViewSize, 1, g.settings.size == ViewSize::Normal),
                Radio("Big mode plus", kViewSize, 2, g.settings.size == ViewSize::Spotlight),
                Radio("Big mode", kViewSize, 3, g.settings.size == ViewSize::Big)}));
            auto bigItem = [](const char* label, int panel) {
                MenuItem it = Item(label, kBigPanel, {}, BigPanelShown(panel));
                it.arg = panel;
                return it;
            };
            items.push_back(Submenu("Big mode panels", {bigItem("Library", 0), bigItem("Now playing", 1),
                bigItem("Up next", 2), Item("Reset panel layout", kBigReset)}));
            items.push_back(Item("Mini player", kMini, "Ctrl+Shift+M"));
            return items;
        }
        case 7: return {Item("Data and caches...", kDataCaches), Separator(), Item("About cordinal", kAbout)};
        default: return {};
    }
}

// As BuildMenu on Windows: with Essentials menus on, a menu keeps only what ui::kEssentialMenuItems names
// (Undo and Redo by their action, since their labels say what they undo) and any "Cancel ..." item
// while its work runs, then loses the separators left leading, trailing or doubled. The Layout menu is
// left as it is.
std::vector<MenuItem> BarMenu(int m) {
    std::vector<MenuItem> items = FullBarMenu(m);
    if (!g.settings.essentialMenus || m == ui::kLayoutMenu) return items;
    std::vector<MenuItem> kept;
    for (MenuItem& item : items) {
        if (item.separator) {
            if (!kept.empty() && !kept.back().separator) kept.push_back(std::move(item));
        } else if (item.action == kUndo || item.action == kRedo || item.label.rfind("Cancel ", 0) == 0 ||
                   ui::EssentialMenuItem(item.label.c_str())) {
            kept.push_back(std::move(item));
        }
    }
    if (!kept.empty() && kept.back().separator) kept.pop_back();
    return kept;
}

// The menus the bar shows, left to right: all of them.
std::vector<int> BarMenus() {
    std::vector<int> menus;
    for (int m = 0; m < (int)std::size(ui::kMenuBar); ++m) menus.push_back(m);
    return menus;
}

float PopupItemHeight(const MenuItem& it) { return S(it.separator ? kSeparatorH : kItemH); }

void OpenPopup(float x, float y, std::vector<MenuItem> items, bool submenu) {
    if (!submenu) g_popups.clear();
    Popup p;
    float label = 0, shortcut = 0;
    bool arrow = false;
    for (auto& it : items) {
        label = std::max(label, TextWidth(Font::Menu, it.label));
        shortcut = std::max(shortcut, TextWidth(Font::Menu, it.shortcut));
        arrow |= !it.sub.empty();
        p.h += PopupItemHeight(it);
    }
    p.w = S(kLabelX) + label + (shortcut > 0 ? S(36) + shortcut : 0) + S(kShortcutRight) + (arrow ? S(12) : 0);
    p.w = std::max(p.w, S(130));
    p.h += 2 * S(kMenuPad);
    int pw = 0, ph = 0;
    SDL_GetRenderOutputSize(g.renderer, &pw, &ph);
    p.x = std::max(0.0f, std::min(x, pw - p.w - S(2)));
    p.y = std::max(0.0f, std::min(y, ph - p.h - S(2)));
    p.items = std::move(items);
    g_popups.push_back(std::move(p));
}

Rect PopupItemRect(const Popup& p, size_t i) {
    float y = p.y + S(kMenuPad);
    for (size_t k = 0; k < i; ++k) y += PopupItemHeight(p.items[k]);
    return {p.x, y, p.w, PopupItemHeight(p.items[i])};
}

void CloseMenus() {
    g_popups.clear();
    g_barOpen = -1;
    g.redraw = true;
}

void OpenBarMenu(int index) {  // index into L.barItems
    auto menus = BarMenus();
    if (index < 0 || index >= (int)menus.size()) return;
    g_barOpen = index;
    const Rect r = index < (int)L.barItems.size() ? L.barItems[index] : Rect{0, 0, 0, 0};
    OpenPopup(r.x, L.menuBar.B() - S(1), BarMenu(menus[index]));
    g.redraw = true;
}

// The lyrics panel's right-click menu: copy, expand/collapse, live timing offset, and saving fetched lyrics.
void OpenLyricsMenu(float x, float y) {
    g_barOpen = -1;
    std::vector<MenuItem> items;
    int hitLine = LyricsLineAt(x, y);
    if (hitLine >= 0) {
        MenuItem copyLine = Item("Copy line", kCopyLyricsLine);
        copyLine.arg = hitLine;
        items.push_back(std::move(copyLine));
    }
    items.push_back(Item("Copy all lyrics", kCopyLyricsAll, {}, false, LyricsHasLines()));
    items.push_back(Separator());
    if (g.settings.size == ViewSize::Normal && !InternetRadio().active)
        items.push_back(Item(LyricsExpanded() ? "Collapse lyrics" : "Expand lyrics", kLyricsExpand));
    if (LyricsIsSynced()) {
        items.push_back(Item("Timing earlier (+0.25 s)", kLyricsEarlier));
        items.push_back(Item("Timing later (-0.25 s)", kLyricsLater));
        if (LyricsHasOffset()) items.push_back(Item("Reset timing", kLyricsResetOffset));
    }
    items.push_back(Separator());
    items.push_back(Item("Save lyrics to tags", kSaveLyricsTags, {}, false, CanSaveFetchedLyrics(true)));
    items.push_back(Item("Save as .lrc file", kSaveLyricsLrc, {}, false, CanSaveFetchedLyrics(false)));
    items.push_back(Separator());
    items.push_back(Item("Online lyrics settings...", kPreferences));
    OpenPopup(x, y, std::move(items));
}

void OpenRowMenu(float x, float y) {
    bool np = Active().kind == PlaylistKind::NowPlaying;
    std::vector<MenuItem> items{Item("Play", kPlay), Item("Play next", kPlayNext, "Ctrl+Enter"), Item("Add to queue", kAddToQueue, "Q"),
                                 Item("Add to Now Playing", kAddToNowPlaying, "Shift+Q")};
    AppendFollowUpItems(items, SelectedTracks());
    if (np) items.push_back(Item("Remove from Now Playing", kRemoveFromNowPlaying, "Del"));
    if (Active().kind == PlaylistKind::Inbox) items.push_back(Item("Add to library", kAcceptInbox));
    if (Active().kind == PlaylistKind::Inbox || Active().kind == PlaylistKind::Library)
        items.push_back(Item("Remove from library...", kExcludeLibrary, "Del"));
    auto destinations = PlaylistDestinations();
    if (!destinations.empty()) items.push_back(Submenu("Add to playlist or folder", std::move(destinations)));
    items.push_back(Separator());
    std::vector<MenuItem> ratings;
    MenuItem none = Item("No rating", kRating); none.arg = 0; ratings.push_back(std::move(none));
    for (int stars = 1; stars <= 5; ++stars) {
        MenuItem item = Item(std::to_string(stars) + (stars == 1 ? " star" : " stars"), kRating);
        item.arg = stars * 20;
        ratings.push_back(std::move(item));
    }
    ratings.push_back(Separator());
    ratings.push_back(Item("Write ratings and play counts to files", kWriteStatistics, {}, false, !TagWriteBusy()));
    items.push_back(Submenu("Rating", std::move(ratings)));
    const auto selected = SelectedTracks();
    bool allFavorites = !selected.empty() &&
        std::all_of(selected.begin(), selected.end(), [](TrackId id) { return g_lib.Favorite(id); });
    items.push_back(Item("Favorite", kFavorite, "Ctrl+D", allFavorites));
    bool manual = g.rgRunning && !g.rgAuto;
    // ReplayGain for the selection, named as in Playback > ReplayGain (and as on Windows).
    items.push_back(Submenu("ReplayGain", {Item("Scan selection", kRgScanSel, {}, false, !manual),
                                           Item("Clear ReplayGain", kRgClear, {}, false, !manual),
                                           Item("Write ReplayGain tags", kRgWrite, {}, false, !manual)}));
    items.push_back(Item("Open containing folder", kOpenFolder));
    items.push_back(Submenu("File tools", {
        Item("Organize files...", kOrganize, {}, false, !OrganizeBusy()),
        Item("Convert...", kConvert, {}, false, !ConvertBusy() && !TagWriteBusy()),
        Item("Copy to folder or device...", kCopyTo, {}, false, !CopyBusy()),
        Item("Send to phone...", kSendPhone),
        Item("Sync to iPod...", kIpodSync, {}, false, !IpodBusy())}));
    items.push_back(Item("Edit tags...", kEditTags, "Alt+Enter"));
    items.push_back(Submenu("Album and tags", {
        Item("Edit album tags...", kEditAlbumTags),
        Item("Make album...", kMakeAlbum),
        Item("Guess tags from title / filename...", kParseTags, {}, false, !TagWriteBusy()),
        Item("Tag album from MusicBrainz...", kTagAlbum)}));
    {
        std::vector<MenuItem> sh = {Item("Send to Disc Tray", kShelfToTray), Item("Show on Shelf", kShelfShow), Separator()};
        auto names = ShelfCustomNames();
        for (size_t i = 0; i < names.size(); ++i) {
            MenuItem it = Item(Utf8(names[i]), kShelfAssign);
            it.arg = (int)i;
            sh.push_back(std::move(it));
        }
        if (!names.empty()) sh.push_back(Separator());
        sh.push_back(Item("Remove from shelf", kShelfClear));
        items.push_back(Submenu("Shelf", std::move(sh)));
    }
    // The cover as a submenu: a file or the clipboard's picture becomes the album's cover at once;
    // only an online search needs the picker. Dropping an image on a row does the same.
    std::vector<MenuItem> cover{Item("Choose image file...", kCoverFile),
                                Item("Paste image from clipboard", kCoverPaste, {}, false, ClipboardMayHoldCover()),
                                Item("Search online...", kFindCover)};
    if (HasCustomCover(selected)) {
        cover.push_back(Separator());
        cover.push_back(Item("Restore original cover", kRestoreCover));
    }
    items.push_back(Submenu("Cover", std::move(cover)));
    items.push_back(Item("Artist info...", kArtistInfo));
    g_barOpen = -1;
    OpenPopup(x, y, std::move(items));
}

void OpenFolderHeaderMenu(float x, float y, int folderIdx) {
    if (folderIdx < 0 || folderIdx >= (int)g.playlists.size() || !g.playlists[folderIdx].Folder()) return;
    const Playlist& pl = g.playlists[folderIdx];
    const auto folders = FolderRows(g.playlists);
    const int row = (int)(std::find(folders.begin(), folders.end(), folderIdx) - folders.begin());
    auto withFolder = [&](std::string label, int action, bool enabled = true) {
        MenuItem item = Item(std::move(label), action, {}, false, enabled);
        item.arg = folderIdx + 1;
        return item;
    };
    std::vector<MenuItem> items;
    bool pin = pl.FolderShortcut();
    items.push_back(withFolder(pin ? "Open as Tab" : "Close tab", pin ? kPinFolder : kClosePl));
    items.push_back(withFolder("Rename", kRenamePl));
    items.push_back(withFolder("Change color", kFolderColor));
    items.push_back(withFolder("Move up", kMovePlLeft, row > 0));
    items.push_back(withFolder("Move down", kMovePlRight, row + 1 < (int)folders.size()));
    std::vector<TrackId> folderIds;
    for (TrackId id : pl.items)
        if (g_lib.Contains(id)) folderIds.push_back(id);
    if (!folderIds.empty()) {
        items.push_back(Separator());
        MenuItem tags = Item("Edit tags...", kEditTags);
        tags.folder = folderIdx;
        items.push_back(std::move(tags));
        bool allFav = std::all_of(folderIds.begin(), folderIds.end(), [](TrackId id) { return g_lib.Favorite(id); });
        MenuItem fav = Item("Favorite", kFavorite, {}, allFav);
        fav.folder = folderIdx;
        items.push_back(std::move(fav));
        int commonRating = -1;
        for (TrackId id : folderIds) {
            const int r = g_lib[id].rating / 20;
            if (commonRating < 0) commonRating = r;
            else if (commonRating != r) { commonRating = -2; break; }
        }
        std::vector<MenuItem> ratings;
        MenuItem none = Item("No rating", kRating, {}, commonRating == 0);
        none.arg = 0;
        none.folder = folderIdx;
        ratings.push_back(std::move(none));
        for (int stars = 1; stars <= 5; ++stars) {
            MenuItem item = Item(std::to_string(stars) + (stars == 1 ? " star" : " stars"), kRating, {},
                                 commonRating == stars);
            item.arg = stars * 20;
            item.folder = folderIdx;
            ratings.push_back(std::move(item));
        }
        items.push_back(Submenu("Rating", std::move(ratings)));
    }
    items.push_back(Separator());
    items.push_back(withFolder("Delete folder", kDeleteFolder));
    g_barOpen = -1;
    OpenPopup(x, y, std::move(items));
}

void OpenFolderItemMenu(float x, float y, int folderIdx) {
    if (folderIdx < 0 || folderIdx >= (int)g.playlists.size() || !g.playlists[folderIdx].Folder()) return;
    const Playlist& pl = g.playlists[folderIdx];
    const auto indices = SortedFolderSelection(folderIdx);
    const auto ids = FolderSelectedTracks(folderIdx);
    if (indices.empty() || ids.empty()) return;
    bool allFav = std::all_of(ids.begin(), ids.end(), [](TrackId id) { return g_lib.Favorite(id); });
    std::vector<MenuItem> items{Item("Play", kPlay), Item("Play next", kPlayNext), Item("Add to queue", kAddToQueue),
                                Separator(),
                                Item("Move up", kFolderItemUp, {}, false, indices.front() > 0),
                                Item("Move down", kFolderItemDown, {}, false,
                                     indices.back() + 1 < (int)pl.items.size()),
                                Item("Remove from folder", kFolderRemove), Separator(),
                                Item("Favorite", kFavorite, {}, allFav)};
    int commonRating = -1;
    for (TrackId id : ids) {
        const int r = g_lib[id].rating / 20;
        if (commonRating < 0) commonRating = r;
        else if (commonRating != r) { commonRating = -2; break; }
    }
    std::vector<MenuItem> ratings;
    MenuItem none = Item("No rating", kRating, {}, commonRating == 0);
    none.arg = 0;
    ratings.push_back(std::move(none));
    for (int stars = 1; stars <= 5; ++stars) {
        MenuItem item = Item(std::to_string(stars) + (stars == 1 ? " star" : " stars"), kRating, {},
                             commonRating == stars);
        item.arg = stars * 20;
        ratings.push_back(std::move(item));
    }
    items.push_back(Submenu("Rating", std::move(ratings)));
    items.push_back(Item("Open containing folder", kOpenFolder));
    items.push_back(Item("Edit tags...", kEditTags));
    g_barOpen = -1;
    OpenPopup(x, y, std::move(items));
}

void OpenCoverMenu(float x, float y, TrackId id) {
    if (id == kNone || !g_lib.Contains(id)) return;
    auto withTrack = [id](MenuItem item) {
        item.arg = (int)id + 1;
        return item;
    };
    std::vector<MenuItem> items{
        withTrack(Item("Find cover...", kFindCover)),
        withTrack(Item("Choose image file...", kCoverFile)),
        withTrack(Item("Paste image from clipboard", kCoverPaste, {}, false, ClipboardMayHoldCover())),
    };
    if (HasCustomCover(coverfetch::CoverTracksOf({id}))) {
        items.push_back(Separator());
        items.push_back(withTrack(Item("Restore original cover", kRestoreCover)));
    }
    g_barOpen = -1;
    OpenPopup(x, y, std::move(items));
}

// The shared auto-playlist tab's menu, under it (app_tabs.cpp ShowAutoTabMenu): every auto-playlist,
// the open one checked, then New auto-playlist and Edit rules.
void OpenAutoTabMenu(int tab) {
    if (tab < 0 || tab >= (int)L.tabRects.size() || !IsAutoTab(tab)) return;
    std::vector<MenuItem> items;
    for (int i = 0; i < (int)g.playlists.size(); ++i)
        if (g.playlists[i].kind == PlaylistKind::Auto) {
            std::string label = Utf8(g.playlists[i].name);
            items.push_back(Radio(label, kChoice, i, i == g.active,
                                  g.settings.layout.tabCounts ? std::to_string(PlaylistTracks(g.playlists[i]).size()) : ""));
        }
    items.push_back(Separator());
    items.push_back(Item("New auto-playlist...", kNewAuto));
    if (L.tabSlots[tab] == g.active) items.push_back(Item("Edit rules...", kEditAuto));
    g_choicePick = [](int index) { SetActiveTab(index); };
    g_barOpen = -1;
    OpenPopup(L.tabRects[tab].x, L.tabRects[tab].B(), std::move(items));
    g.redraw = true;
}

void OpenHeaderMenu(float x, float y) {
    std::vector<MenuItem> groups[std::size(ui::kColumnGroups)];
    for (int c = 1; c < ColumnTotal(); ++c) {
        if (c >= ui::kColCover && c <= ui::kColApolloTag) continue;  // the private themes' own columns
        bool shown = std::find(ActiveColumnTypes().begin(), ActiveColumnTypes().end(), c) != ActiveColumnTypes().end();
        MenuItem it = Item(Utf8(ColumnAt(c).name), kColumnToggle, {}, shown, c != 2);
        it.arg = c;
        groups[ui::ColumnMenuGroup(c)].push_back(std::move(it));
    }
    auto& items = groups[ui::CommonColumns];
    for (size_t i = 1; i < std::size(groups); ++i)
        if (!groups[i].empty()) items.push_back(Submenu(Utf8(ui::kColumnGroups[i]), std::move(groups[i])));
    const auto sets = PackColumnSetNames();
    std::vector<MenuItem> presets;
    for (size_t i = 0; i < sets.size(); ++i) {
        MenuItem it = Item(Utf8(sets[i]), kPackColumnSet);
        it.arg = (int)i;
        presets.push_back(std::move(it));
    }
    if (!presets.empty()) items.push_back(Submenu("Column sets", std::move(presets)));
    items.push_back(Separator());
    items.push_back(Item("Hide empty columns", kHideEmptyColumns, {}, false, !g.rows.empty()));
    g_barOpen = -1;
    OpenPopup(x, y, std::move(items));
}

void OpenChoice(float x, float y, const std::vector<std::string>& labels, int selected, std::function<void(int)> pick) {
    std::vector<MenuItem> items;
    for (size_t i = 0; i < labels.size(); ++i) items.push_back(Radio(labels[i], kChoice, (int)i, (int)i == selected));
    g_choicePick = std::move(pick);
    OpenPopup(x, y, std::move(items));
    g.redraw = true;
}

int PlaylistActionTarget(const MenuItem& item) {
    return item.arg > 0 && item.arg <= (int)g.playlists.size() ? item.arg - 1 : g.active;
}

void MoveFolderRow(int index, int direction) {
    if (index < 0 || index >= (int)g.playlists.size() || !g.playlists[index].Folder()) return;
    auto folders = FolderRows(g.playlists);
    auto it = std::find(folders.begin(), folders.end(), index);
    if (it == folders.end()) return;
    int row = (int)(it - folders.begin()) + direction;
    if (row < 0 || row >= (int)folders.size()) return;
    int to = folders[row];
    EndRename(true);
    if (!MovePlaylist(g.playlists, index, to)) return;
    g.active = RemapPlaylistIndex(g.active, index, to);
    BuildLines();
    g.libraryDirty = g.redraw = true;
}

std::vector<TrackId> MenuTracks(const MenuItem& item) {
    if (item.folder >= 0 && item.folder < (int)g.playlists.size()) {
        std::vector<TrackId> ids;
        for (TrackId id : g.playlists[item.folder].items)
            if (g_lib.Contains(id)) ids.push_back(id);
        return ids;
    }
    return SelectedTracks();
}

void RunAction(const MenuItem& item) {
    if (RunAlternateAction(item.action, item.arg)) return;
    switch (item.action) {
        case kAddFiles: ChooseFiles(); break;
        case kOpenPlaylistFile: ChoosePlaylistFile(false); break;
        case kSavePlaylistFile: ChoosePlaylistFile(true); break;
        case kBackup: ChooseMigration(1); break;
        case kRestore: ChooseMigration(2); break;
        case kStatistics: ChooseMigration(3); break;
        case kExportCollection: ExportCollection(); break;
        case kImportCollection: ImportCollection(); break;
        case kCancelCollection: CancelCollection(); break;
        case kAddFolder: ChooseImportFolder(); break;
        case kExit: g.quit = true; break;
        case kSelectAll:
            if (FolderSelectionActive()) {
                const int folder = FolderSelectionIndex();
                if (folder >= 0) {
                    folderSel.clear();
                    for (int k = 0; k < (int)g.playlists[folder].items.size(); ++k) folderSel.insert(k);
                    folderAnchor = 0;
                    g.redraw = true;
                }
            } else std::fill(g.selected.begin(), g.selected.end(), 1);
            break;
        case kRemove:
            if (FolderSelectionActive()) {
                RemoveSelectedFolderItems();
            } else if (Active().kind == PlaylistKind::Library || Active().kind == PlaylistKind::Inbox) {
                ExcludeFromLibrary(SelectedTracks());
            } else {
                RemoveFromPlaylist(false);
            }
            break;
        case kFolderRemove: RemoveSelectedFolderItems(); break;
        case kFolderItemUp:
        case kFolderItemDown: {
            const int folder = FolderSelectionIndex();
            if (folder >= 0 && FolderSelectionActive()) {
                auto indices = SortedFolderSelection(folder);
                if (!indices.empty()) {
                    const int targetPos = item.action == kFolderItemUp ? indices.front() - 1 : indices.back() + 2;
                    MoveFolderBlock(folder, indices, targetPos);
                }
            }
            break;
        }
        case kKeepSelected: RemoveFromPlaylist(false, true); break;
        case kClear: RemoveFromPlaylist(true); break;
        case kReloadTags: {
            auto ids = SelectedTracks();
            if (TagWriteBusy()) { ShowMessage(L"Tags are still being written; try again in a moment."); break; }
            for (TrackId id : ids) g_lib[id].flags &= (uint16_t)~(Track::kLoaded | Track::kTagFailed);
            QueueTags(ids);
            if (std::find(ids.begin(), ids.end(), g.playing) != ids.end()) QueueChapters(g.playing);
            if (!ids.empty()) ShowMessage(L"Reloading metadata...");
            break;
        }
        case kRemoveDuplicates: RemoveDuplicateTracks(); break;
        case kRemoveDead: CheckDeadItems(); break;
        case kCancelDead: g_playlistFileCancel = true; break;
        case kFind:
            g.searchFocused = true;
            SDL_StartTextInput(g.window);
            break;
        case kPlayPause: TogglePause(); break;
        case kStopAction:
            HoldPendingOpens();
            Stop();
            break;
        case kMute: ToggleMute(); break;
        case kPrevAction: Previous(); break;
        case kNextAction: Next(); break;
        case kShuffleAction: SetShuffle(g.settings.shuffle == kShuffleTracks ? kShuffleOff : kShuffleTracks); break;
        case kShuffleAlbumsAction: SetShuffle(g.settings.shuffle == kShuffleAlbums ? kShuffleOff : kShuffleAlbums); break;
        case kRadio: SetRadio(!g.settings.radio); break;
        case kKeepDiscovery: DiscoverKeep(); break;
        case kOnlineAction: OnlineSearchMenuAction(item.arg); break;
        case kSyncFolder: OpenSync(); break;
        case kRepeatSet:
            SetRepeat((Repeat)item.arg);
            break;
        case kSpeed:
            if (item.arg >= 0 && item.arg < (int)std::size(kSpeeds)) SetSpeed(kSpeeds[item.arg]);
            break;
        case kTempo:
            if (item.arg >= 0 && item.arg < (int)std::size(kTempos)) SetTempo(kTempos[item.arg]);
            break;
        case kTuning:
            if (item.arg >= 0 && item.arg < (int)std::size(kTunings)) SetTuning(kTunings[item.arg]);
            break;
        case kReverb:
            g.settings.reverb.preset = (ReverbPreset)std::clamp(item.arg, 0, (int)ReverbPreset::Count - 1);
            ApplyEffects();
            SaveSettings();
            break;
        case kReverbMix: {
            static constexpr float reverbMixes[] = {0.25f, 0.4f, 0.55f, 0.75f};
            if (item.arg >= 0 && item.arg < (int)std::size(reverbMixes)) {
                g.settings.reverb.mix = reverbMixes[item.arg];
                if (g.settings.reverb.preset == ReverbPreset::Off) g.settings.reverb.preset = ReverbPreset::Room;
                ApplyEffects();
                SaveSettings();
            }
            break;
        }
        case kNightMode:
            g.settings.nightMode = !g.settings.nightMode;
            ApplyEffects();
            SaveSettings();
            break;
        case kBitcrush:
            g.settings.bitcrush.enabled = !g.settings.bitcrush.enabled;
            ApplyEffects();
            SaveSettings();
            break;
        case kHeadphones: OpenHeadphones(); break;
        case kAlwaysOnTop:
            g.settings.alwaysOnTop = !g.settings.alwaysOnTop;
            SDL_SetWindowAlwaysOnTop(g.window, g.settings.alwaysOnTop);
            SaveSettings();
            break;
        case kStopAfter: ToggleStopAfterCurrent(); break;
        case kSpots: OpenComebacks(false); break;
        case kPlayHistory: OpenReview(true); break;
        case kShared: SetExclusive(false); break;
        case kExclusive: SetExclusive(true); break;
        case kNewFolder:
        case kFillFolder:
        case kFillPl: {
            bool folder = item.action != kFillPl;
            auto ids = item.action == kNewFolder ? std::vector<TrackId>{} : SelectedTracks();
            if (folder && !ids.empty()) {
                std::unordered_set<TrackId> seen;
                std::erase_if(ids, [&](TrackId id) { return !seen.insert(id).second; });
            }
            EndRename(true);
            g.playlists.push_back({UniquePlaylistName(g.playlists, folder ? L"New folder" : L"New playlist"),
                                   std::move(ids), PlaylistKind::Static, folder ? "folder:0-" : ""});
            g.libraryDirty = true;
            const int created = (int)g.playlists.size() - 1;
            SetActiveTab(folder ? 0 : created);
            BeginRename(created);
            break;
        }
        case kPinFolder: {
            int target = PlaylistActionTarget(item);
            if (target >= 0 && target < (int)g.playlists.size() && g.playlists[target].Folder()) {
                g.playlists[target].rules[8] = '+';
                g.libraryDirty = g.redraw = true;
                SetActiveTab(target);
            }
            break;
        }
        case kFolderColor: {
            int target = PlaylistActionTarget(item);
            if (target >= 0 && target < (int)g.playlists.size() && g.playlists[target].Folder())
                g.playlists[target].CycleColor();
            g.libraryDirty = g.redraw = true;
            break;
        }
        case kDeleteFolder: {
            int target = PlaylistActionTarget(item);
            if (target >= 0 && target < (int)g.playlists.size() && g.playlists[target].Folder()) ClosePlaylist(target);
            break;
        }
        case kNewPl: NewPlaylist(); break;
        case kRenamePl: BeginRename(PlaylistActionTarget(item)); break;
        case kClosePl: {
            int target = PlaylistActionTarget(item);
            if (InternetRadio().active) CloseRadio();
            else if (OnlineBrowseActive()) CloseOnlineBrowse();
            else if (target >= 0 && target < (int)g.playlists.size()) {
                bool wasActive = target == g.active;
                ClosePlaylist(target, true);
                if (!wasActive) RebuildRows();
            }
            break;
        }
        case kDuplicatePl: DuplicatePlaylist(); break;
        case kReopenPl: ReopenPlaylist(); break;
        case kMovePlLeft:
        case kMovePlRight: {
            int direction = item.action == kMovePlLeft ? -1 : 1;
            int target = PlaylistActionTarget(item);
            if (item.arg > 0 && target >= 0 && target < (int)g.playlists.size() && g.playlists[target].Folder())
                MoveFolderRow(target, direction);
            else ReorderPlaylist(direction);
            break;
        }
        case kNextPl: SetActiveTab((g.active + 1) % (int)g.playlists.size()); break;
        case kPrevPl: SetActiveTab((g.active + (int)g.playlists.size() - 1) % (int)g.playlists.size()); break;
        case kReveal: RevealPlaying(); break;
        case kFolders: OpenLibraryFolders(); break;
        case kRescan:
            g.scanner.RescanAll();
            g.scanning = true;
            break;
        case kAcceptInbox: AcceptInbox(SelectedTracks()); break;
        case kAcceptAllInbox: {
            std::vector<TrackId> all;
            for (TrackId id = 0; id < (TrackId)g_lib.Count(); ++id)
                if (g_lib[id].flags & Track::kInbox) all.push_back(id);
            AcceptInbox(all);
            break;
        }
        case kExcludeLibrary: ExcludeFromLibrary(SelectedTracks()); break;
        case kRating: SetRating(MenuTracks(item), (uint8_t)std::clamp(item.arg, 0, 100)); break;
        case kFavorite: {
            auto ids = MenuTracks(item);
            if (ids.empty() && item.folder < 0 && g_lib.Contains(g.playing)) ids.push_back(g.playing);
            ToggleFavorites(ids);
            break;
        }
        case kFollowUp: ApplyFollowUp(false); break;
        case kFollowUpClear: ApplyFollowUp(true); break;
        case kMix: OpenMix((MixPreset)std::clamp(item.arg, 0, (int)MixPreset::Count - 1)); break;
        case kSectionPlay: case kSectionLoop: case kSectionStart: case kSectionEnd: case kSectionClear:
            SectionAction(item.action); break;
        case kDuplicateAudio: OpenDuplicates(); break;
        case kLintLibrary: OpenLint(); break;
        case kSteam: AddSteamSoundtracks(); break;
        case kFetchCovers: FetchMissingCovers(); break;
        case kRecentAdditions: OpenRecentAdditions(); break;
        case kCancelFetchCovers: CancelCoverFetch(); break;
        case kFindCover:
            OpenCoverSearch(item.arg > 0 ? std::vector<TrackId>{(TrackId)(item.arg - 1)} : SelectedTracks());
            break;
        case kRestoreCover:
            RestoreOriginalCovers(item.arg > 0 ? coverfetch::CoverTracksOf({(TrackId)(item.arg - 1)}) : SelectedTracks());
            break;
        case kCoverFile:
            ChooseCoverFile(item.arg > 0 ? std::vector<TrackId>{(TrackId)(item.arg - 1)} : SelectedTracks());
            break;
        case kCoverPaste:
            PasteCover(item.arg > 0 ? std::vector<TrackId>{(TrackId)(item.arg - 1)} : SelectedTracks());
            break;
        case kEditAlbumTags:
            if (auto sel = SelectedTracks(); !sel.empty()) OpenTagEditor(AlbumTracksOf(sel));
            break;
        case kMakeAlbum: OpenAlbumMaker(SelectedTracks()); break;
        case kTagAlbum: OpenAlbumTagger(SelectedTracks()); break;
        case kMissingInfo: ShowMissingInformation((size_t)std::max(0, item.arg)); break;
        case kSaveLyricsTags: SaveFetchedLyrics(true); break;
        case kSaveLyricsLrc: SaveFetchedLyrics(false); break;
        case kCopyLyricsLine: LyricsCopyLine(item.arg); break;
        case kCopyLyricsAll: LyricsCopyAll(); break;
        case kLyricsExpand: ToggleLyricsExpanded(); break;
        case kLyricsEarlier: LyricsAdjustOffset(+0.25); break;
        case kLyricsLater: LyricsAdjustOffset(-0.25); break;
        case kLyricsResetOffset: LyricsResetOffset(); break;
        case kCancelSteam: g_playlistFileCancel = true; break;
        case kWebServer: OpenWebServer(); break;
        case kConvert: OpenConvert(SelectedTracks()); break;
        case kConvertUndo: UndoConversion(); break;
        case kOrganize: OpenOrganize(SelectedTracks()); break;
        case kOrganizeUndo: UndoOrganize(); break;
        case kWebFetch: OpenWebFetch(); break;
        case kReleaseRadar: OpenReleaseRadar(); break;
        case kCopyTo: {
            // The selection, or the whole playlist when nothing is selected.
            std::vector<TrackId> ids = SelectedTracks();
            if (ids.empty()) OpenCopy(Active().items, Active().name);
            else OpenCopy(ids, L"");
            break;
        }
        case kCancelCopy: CancelCopy(); break;
        case kSendPhone: {
            std::vector<TrackId> ids = SelectedTracks();
            OpenSendToPhone(ids.empty() ? Active().items : ids);
            break;
        }
        case kCancelSendPhone: CancelSendToPhone(); break;
        case kIpodSync: StartIpodSync(); break;
        case kCancelIpodSync: CancelIpodSync(); break;
        case kCancelConvert: CancelConversion(); break;
        case kRipCd: OpenRipCd(); break;
        case kCancelRip: CancelRip(); break;
        case kNewAuto: OpenRules(-1); break;
        case kEditAuto: OpenRules(g.active); break;
        case kChoice: {
            auto pick = g_choicePick;
            if (pick) pick(item.arg);
            break;
        }
        case kPreferences: OpenPreferences(); break;
        case kListenBrainz: OpenListenBrainz(); break;
        case kTheme: SetTheme((ThemeMode)item.arg); break;
        case kGroupAlbums:
            g.settings.groupAlbums = !g.settings.groupAlbums;
            SaveSettings();
            RebuildRows();
            break;
        case kGroupEditions: {
            auto albums = CanvasSelectedAlbums();
            std::wstring error;
            if (GroupAlbumsAsEditions(albums, &error)) {
                InvalidateCellCache();
                RebuildRows();
                ShowMessage(L"Grouped " + std::to_wstring(albums.size()) + L" albums as editions.");
            } else {
                ShowMessage(error.empty() ? L"Select two or more album tiles to group them." : error);
            }
            break;
        }
        case kAlbumEditions: {
            uint32_t group = 0, edition = 0;
            if (CanvasFocusedEdition(group, edition)) OpenAlbumEditions(group);
            break;
        }
        case kEditionVersions: {
            auto tracks = SelectedTracks();
            if (tracks.size() == 1) {
                if (const AlbumGroup* group = AlbumGroupForTrack(tracks.front()))
                    OpenAlbumEditionComparison(group->id, tracks.front());
            }
            break;
        }

        case kPreferredEdition: {
            uint32_t group = 0, edition = 0;
            if (CanvasFocusedEdition(group, edition) && SetPreferredEdition(group, edition)) {
                CanvasChooseEdition(group, edition);
                InvalidateCellCache();
                RebuildRows();
                ShowMessage(L"Preferred edition set.");
            }
            break;
        }
        case kRemoveEdition: {
            uint32_t group = 0, edition = 0;
            if (CanvasFocusedEdition(group, edition) && RemoveEditionFromGroup(group, edition)) {
                InvalidateCellCache();
                RebuildRows();
            }
            break;
        }
        case kSplitEditions: {
            uint32_t group = 0, edition = 0;
            if (CanvasFocusedEdition(group, edition) && SplitAlbumGroup(group)) {
                InvalidateCellCache();
                RebuildRows();
            }
            break;
        }
        case kStartOnLogin: ToggleStartOnLogin(); break;
        case kTopBar: ToggleTopBar(); break;
        case kAbout: g_aboutOpen = true; break;
        case kDataCaches: OpenDataCaches(); break;
        case kRelocateFolder: OpenRelocateFolder(); break;
        case kNameThatTrack: OpenGames(0); break;
        case kWhichCameFirst: OpenGames(1); break;
        case kCirclePong: OpenPong(); break;
        case kCardinalGrove: {
            const auto script = GroveScript();
            if (script.empty() || !platform::StartGrove(ToUtf8(script), ToUtf8(g.libraryPath)))
                ShowMessage(L"Cardinal Grove needs Python 3 and the tools/grove folder beside the player or in its checkout.");
            break;
        }
        case kPoints: OpenPoints(); break;
        case kPalette: OpenPalette(); break;
        case kLyrics: ToggleLyrics(); break;
        case kQueuePanel: ToggleQueue(); break;
        case kQueueEdit: QueueEdit(item.arg); break;
        case kArtistInfo: OpenArtistInfo(); break;
        case kOpenRadio: OpenRadio(); break;
        case kOpenOnline: OpenOnlineBrowse(false); break;
        case kOpenShelf: ToggleShelf(); break;
        case kShelfToTray: ShelfSendToDiscTray(SelectedTracks(), false); break;
        case kShelfShow: {
            auto sel = SelectedTracks();
            if (!sel.empty()) ShelfShowTrackOnShelf(sel.front());
            else OpenShelf();
            break;
        }
        case kShelfClear: ShelfAssignTracksToShelf(SelectedTracks(), L""); break;
        case kShelfAssign: {
            auto names = ShelfCustomNames();
            if (item.arg >= 0 && item.arg < (int)names.size()) ShelfAssignTracksToShelf(SelectedTracks(), names[item.arg]);
            break;
        }
        case kBigPanel: ToggleBigPanel(item.arg); break;
        case kBigReset: ResetBigPanels(); break;
        case kViewSize: SetViewSize((ViewSize)item.arg); g.settings.defaultSize = g.settings.size; SaveSettings(); break;
        case kLayout: OpenLayout(); break;
        case kLayoutPreset: case kLayoutBlank: case kLayoutSave: case kLayoutSaved: case kLayoutForget:
        case kLayoutDock: case kLayoutWave: case kLayoutWaveRow: case kLayoutSideVertical: case kLayoutPart: case kLayoutBar:
        case kQuickBarToggle: case kQuickBarEdit: case kQuickBarWidget: case kQuickBarTokenOp:
        case kLayoutKeepDefault: case kAccentPreset: case kResetCustomTheme: case kColumnBrowser:
            RunLayoutAction(item.action, item.arg);
            break;
        case kAlbumSort: {
            const auto next = (ui::AlbumSort)std::clamp(item.arg, 0, (int)ui::AlbumSort::Count - 1);
            if (next == ui::AlbumSort::Random) g.settings.albumSortSeed = g.settings.albumSortSeed * 1664525u + 1013904223u;
            g.settings.albumSort = next;
            SaveSettings();
            CanvasRebuild();
            break;
        }
        case kQuickFilterToggle:
            g.settings.quickFilters = !g.settings.quickFilters;
            SaveSettings();
            g.redraw = true;
            break;
        case kQuickFilterPick: {
            int idx = std::clamp(item.arg, 0, (int)std::size(ui::kQuickFilters) - 1);
            g.settings.activeQuickFilter = idx;
            if (g.active != 0) SetActiveTab(0);
            g.search = compat::Widen(ui::kQuickFilters[idx].query);
            RebuildRows();
            g.redraw = true;
            break;
        }
        case kQueueSavePlaylist: {
            if (g.queue.empty()) break;
            std::vector<TrackId> tracks(g.queue.begin(), g.queue.end());
            NewPlaylist();
            EndRename(false);
            Active().name = UniquePlaylistName(g.playlists, L"Up next");
            Active().items = std::move(tracks);
            g.libraryDirty = true;
            RebuildRows();
            ShowMessage(L"Saved " + std::to_wstring(Active().items.size()) + L" queued tracks to \"" + Active().name + L"\".");
            break;
        }
        case kPlayingShowArtist:
        case kPlayingShowAlbum: {
            if (g.playing == kNone || !g_lib.Contains(g.playing)) break;
            const Track& tr = g_lib[g.playing];
            if (item.action == kPlayingShowArtist) {
                StringPool::Handle artist = tr.albumArtist ? tr.albumArtist : tr.artist;
                if (!artist) { RevealPlaying(); break; }
                SetActiveTab(0);
                std::wstring name = g_lib.Str(artist);
                std::erase(name, L'"');
                g.search = L"person:\"" + name + L"\"";
                RebuildRows();
                SetLibraryMode(LibraryMode::AlbumTracks);
            } else {
                SetActiveTab(0);
                g.search.clear();
                RebuildRows();
                if (g.settings.libraryMode != LibraryMode::Albums) SetLibraryMode(LibraryMode::Albums);
                CanvasShowTrack(g.playing);
            }
            break;
        }
        case kPacks: OpenPacks(); break;
        case kPackPlaylist: AddPackAutoPlaylist((size_t)item.arg); break;
        case kHelpers: OpenHelpers(); break;
        case kHelperTool: RunHelperTool((size_t)item.arg, SelectedTracks()); break;
        case kHelperCancel: CancelHelperTool(); break;
        case kMini: CloseMenus(); ClosePanel(); ToggleMini(); break;
        case kLightweight: CloseMenus(); ClosePanel(); ToggleLightweight(); break;
        case kPickSong: CloseMenus(); OpenSongPicker(); break;
        case kVolumeUp: StepVolume(true); break;
        case kVolumeDown: StepVolume(false); break;
        case kSeekBack: if (g.playing != kNone) SeekTo(g.engine.Position() - 10); break;
        case kSeekForward: if (g.playing != kNone) SeekTo(g.engine.Position() + 10); break;
        case kKeyboard: CloseMenus(); OpenKeyboardShortcuts(); break;
        case kReview: OpenReview(false); break;
        case kLeanBack: OpenLeanBack(); break;
        case kPlay: {
            if (FolderSelectionActive()) {
                const int folder = FolderSelectionIndex();
                const auto indices = SortedFolderSelection(folder);
                if (folder >= 0 && !indices.empty()) PlayTracks(g.playlists[folder].items, indices.front());
                break;
            }
            auto sel = SelectedTracks();
            if (g.focus >= 0 && sel.size() <= 1) PlayRow(g.focus);
            else
                for (size_t i = 0; i < g.selected.size(); ++i)
                    if (g.selected[i]) {
                        PlayRow((int)i);
                        break;
                    }
            break;
        }
        case kPlayNext: QueueTracks(SelectedTracks(), true); break;
        case kAddToQueue: QueueTracks(SelectedTracks(), false); break;
        case kClearQueue: ClearQueue(); break;
        case kAddToNowPlaying: InsertIntoNowPlaying(SelectedTracks(), false); break;
        case kAddToPlaylist: AddToPlaylist(item.arg, SelectedTracks()); break;
        case kRemoveFromNowPlaying: RemoveFromPlaylist(false); break;
        case kOpenFolder:
            if (FolderSelectionActive()) {
                const auto ids = SelectedTracks();
                if (!ids.empty()) ShowFolder(ids.front());
            } else if (g.focus >= 0 && g.focus < (int)g.rows.size()) {
                ShowFolder(g.rows[g.focus]);
            }
            break;
        case kEditTags: OpenTagEditor(MenuTracks(item)); break;
        case kUndoTags: UndoLastTagEdit(); break;
        case kUndo: UndoLatest(); break;
        case kRedo: StepPlaylistEdit(true); break;
        case kEqualizer: OpenEqualizer(); break;
        case kRgEnable: SetReplayGain(!g.settings.rg.on); break;
        case kRgScanSel: ScanReplayGain(SelectedTracks()); break;
        case kRgScanPl: ScanReplayGain(PlaylistTracks(Active())); break;
        case kRgScanAll: {
            auto ids = replaygain::LibraryTracks();
            if (ids.empty()) ShowMessage(L"There are no available library tracks to scan.");
            else ScanReplayGain(ids);
            break;
        }
        case kRgCancel: CancelReplayGain(); break;
        case kRgClear: ClearReplayGain(SelectedTracks()); break;
        case kRgWrite: WriteReplayGainTags(SelectedTracks()); break;
        case kWriteStatistics: WriteStatisticsTags(SelectedTracks()); break;
        case kPackColumnSet: ApplyPackColumnSet(item.arg); break;
        case kColumnToggle: {
            auto& cols = ActiveColumnTypes();
            auto it = std::find(cols.begin(), cols.end(), item.arg);
            if (it != cols.end()) cols.erase(it);
            else cols.push_back(item.arg);
            SaveSettings();
            break;
        }
        case kHideEmptyColumns: HideEmptyColumns(); break;
        case kChapterPrev: JumpChapter(-1); break;
        case kChapterNext: JumpChapter(1); break;
        case kPasteChapters: {
            TrackId target = g.playing != kNone && !RadioPlaying() ? g.playing : kNone;
            if (auto sel = SelectedTracks(); sel.size() == 1 && target == kNone) target = sel[0];
            if (target != kNone) PasteChaptersFromClipboard(target);
            break;
        }
        case kClearChapters: {
            TrackId target = g.playing != kNone && !RadioPlaying() && HasUserChapters(g.playing) ? g.playing : kNone;
            if (auto sel = SelectedTracks(); sel.size() == 1 && HasUserChapters(sel[0])) target = sel[0];
            if (target != kNone) ClearUserChapters(target);
            break;
        }
        case kFindChapters: {
            TrackId target = g.playing != kNone && !RadioPlaying() ? g.playing : kNone;
            if (auto sel = SelectedTracks(); sel.size() == 1 && target == kNone) target = sel[0];
            if (target != kNone) FindChaptersOnline(target);
            break;
        }
        case kParseTags: {
            auto ids = SelectedTracks();
            if (ids.empty()) break;
            std::vector<std::string> labels;
            for (const auto& p : tagparse::kPresets) {
                auto rows = tagparse::Plan(g_lib, ids, p.pattern, tagparse::Source::Title, false);
                size_t ready = 0;
                for (const auto& r : rows) if (r.matched && r.writable) ++ready;
                labels.push_back(Utf8(p.label) + " (" + std::to_string(ready) + " match" + (ready == 1 ? "" : "es") + ")");
            }
            OpenChoice(L.list.x + S(40), L.list.y + S(40), labels, -1, [ids](int pick) {
                if (pick < 0 || pick >= (int)std::size(tagparse::kPresets)) return;
                auto batch = tagparse::BuildEdits(g_lib, ids, tagparse::kPresets[pick].pattern, tagparse::Source::Title, false);
                if (batch.empty()) ShowMessage(L"No tracks matched that pattern.");
                else SubmitTagWrites(batch, true);
            });
            break;
        }
    }
    g.redraw = true;
}

bool HasUserChapters(TrackId id) {
    if (!g_lib.Contains(id)) return false;
    const Track& t = g_lib[id];
    auto it = g.settings.userChapters.find(PeaksKeyName(g_lib.Path(id), t.fileSize, t.fileTime));
    return it != g.settings.userChapters.end() && !it->second.empty();
}

bool PasteChaptersFromClipboard(TrackId id) {
    if (!g_lib.Contains(id)) return false;
    char* raw = SDL_GetClipboardText();
    std::wstring clip = raw ? FromUtf8(raw) : std::wstring{};
    if (raw) SDL_free(raw);
    if (clip.empty()) { ShowMessage(L"Clipboard has no text to parse as chapters."); return false; }
    auto chapters = userchapters::ParseTracklist(clip, g_lib[id].Duration());
    if (chapters.empty()) { ShowMessage(L"No timestamps found in clipboard text."); return false; }
    const Track& t = g_lib[id];
    g.settings.userChapters[PeaksKeyName(g_lib.Path(id), t.fileSize, t.fileTime)] = userchapters::Encode(chapters);
    SaveSettings();
    if (id == g.playing) { g.chapters = chapters; g.redraw = true; }
    ShowMessage(L"Saved " + std::to_wstring(chapters.size()) + (chapters.size() == 1 ? L" chapter" : L" chapters") + L" from clipboard.");
    return true;
}

void ClearUserChapters(TrackId id) {
    if (!g_lib.Contains(id)) return;
    const Track& t = g_lib[id];
    g.settings.userChapters.erase(PeaksKeyName(g_lib.Path(id), t.fileSize, t.fileTime));
    SaveSettings();
    OnlineChaptersCleared(id);  // chapters found on YouTube stay cleared instead of coming back next play
    if (id == g.playing) QueueChapters(id);
    ShowMessage(L"Cleared pasted chapters.");
}

bool JumpChapter(int delta) {
    if (g.playing == kNone || RadioPlaying() || delta == 0 || g.chapters.empty()) return false;
    double pos = g.engine.Position();
    int cur = -1;
    for (int i = 0; i < (int)g.chapters.size(); ++i)
        if (g.chapters[i].start <= pos + 0.5) cur = i;
    int target = delta > 0 ? cur + 1 : (cur >= 0 && pos - g.chapters[cur].start > 3.0 ? cur : std::max(0, cur - 1));
    if (target < 0 || target >= (int)g.chapters.size()) return false;
    SeekTo(g.chapters[target].start);
    std::wstring label = g.chapters[target].title.empty() ? FormatDuration(g.chapters[target].start) : FromUtf8(g.chapters[target].title);
    ShowMessage(L"Chapter " + std::to_wstring(target + 1) + L"/" + std::to_wstring(g.chapters.size()) + L": " + label);
    return true;
}

void HideEmptyColumns() {
    if (g.rows.empty()) return;
    auto& cols = ActiveColumnTypes();
    std::vector<int> keep;
    int hidden = 0;
    size_t limit = std::min<size_t>(g.rows.size(), 5000);
    for (int c : cols) {
        if (c == 0 || c == 2 || c == ui::kColRating || c == ui::kColMood || c == ui::kColDuration ||
            c == ui::kColFavorite || c == ui::kColCover || c == 7) {
            keep.push_back(c);
            continue;
        }
        bool any = false;
        for (size_t i = 0; i < limit; ++i)
            if (!Cell(g.rows[i], c).empty()) { any = true; break; }
        if (any) keep.push_back(c);
        else ++hidden;
    }
    if (!hidden) { ShowMessage(L"No empty columns to hide in this view."); return; }
    cols = std::move(keep);
    SaveSettings();
    ShowMessage(L"Hid " + std::to_wstring(hidden) + (hidden == 1 ? L" empty column." : L" empty columns."));
}

void SectionAction(int action) {
    double duration = TrackDuration();
    if (g.playing != g_sectionMenuTrack || !g_lib.Contains(g.playing) || duration <= 0) return;
    double position = std::clamp(g_sectionMenuPos, 0.0, duration);
    if (action == kSectionPlay) { SeekTo(position); return; }
    PlaybackSection section = SectionOf(g.playing);
    if (action == kSectionLoop) {
        if (section.end - section.start <= 0.05) {
            double end = g.chapterTrack == g.playing ? ChapterStartAfter(g.chapters, position) : 0;
            if (end <= position + 0.5) end = position + 30;
            section = {position, std::min(end, duration), false};
        }
        if (section.end - section.start <= 0.05) { ShowMessage(L"Choose a point before the end of the track."); return; }
        section.on = true;
    } else if (action == kSectionStart) {
        section.start = position;
        if (section.end <= position + 0.05) section.end = std::min(position + 30, duration);
        section.on = false;
    } else if (action == kSectionEnd) {
        section.end = position;
        if (section.start >= position - 0.05) section.start = std::max(0.0, position - 30);
        section.on = false;
    } else if (action == kSectionClear) section = {};
    else return;
    SetSectionFor(g.playing, section);
    double seek = g.engine.Position();
    if (section.on && seek < section.start) seek = section.start;
    SeekTo(seek);
    ShowMessage(section.on ? L"Looping the section." : action == kSectionClear ? L"Section cleared." : L"Section marked.");
}

void ShowFolder(TrackId id) {
    std::wstring path = g_lib.Path(id), file;
    int index = 0;
    if (SplitSubtrack(path, file, index)) path = file;
    std::string url = "file://" + Utf8(DirectoryOf(path));
    SDL_OpenURL(url.c_str());
}

void InsertIntoNowPlaying(const std::vector<TrackId>& ids, bool next) {
    if (ids.empty()) return;
    int np = EnsureNowPlayingTab();
    auto& items = g.playlists[np].items;
    size_t at = next && g.queuePos >= 0 && g.queuePos < (int)items.size() ? (size_t)g.queuePos + 1 : items.size();
    std::vector<size_t> mapping(items.size());
    for (size_t i = 0; i < mapping.size(); ++i) mapping[i] = i < at ? i : i + ids.size();
    std::vector<TrackId> before = items;
    items.insert(items.begin() + (ptrdiff_t)at, ids.begin(), ids.end());
    RecordPlaylistEdit(g.playlists[np], std::move(before), L"add");
    RemapNowPlaying(mapping);
    g.libraryDirty = true;
    if (g.active == np) RebuildRows();
    ShowMessage(std::to_wstring(ids.size()) + (ids.size() == 1 ? L" track" : L" tracks") + (next ? L" will play next." : L" added to Now Playing."));
}

void AddToPlaylist(int index, const std::vector<TrackId>& ids) {
    if (index < 0 || index >= (int)g.playlists.size() || g.playlists[index].kind != PlaylistKind::Static || ids.empty()) return;
    Playlist& target = g.playlists[index];
    std::vector<TrackId> toAdd = ids;
    if (target.Folder()) {
        std::unordered_set<TrackId> seen(target.items.begin(), target.items.end());
        std::erase_if(toAdd, [&](TrackId id) { return !seen.insert(id).second; });
        if (toAdd.empty()) {
            ShowMessage(L"Already in " + target.name + L".");
            return;
        }
    }
    std::vector<TrackId> before = target.items;
    target.items.insert(target.items.end(), toAdd.begin(), toAdd.end());
    RecordPlaylistEdit(target, std::move(before), L"add");
    bool sourceChanged = false;
    if (target.Folder() && Active().Folder() && g.active != index) {
        std::unordered_set<TrackId> moved(toAdd.begin(), toAdd.end());
        auto& source = Active();
        std::vector<TrackId> sourceBefore = source.items;
        std::vector<TrackId> kept;
        kept.reserve(sourceBefore.size());
        for (TrackId id : sourceBefore)
            if (!moved.count(id)) kept.push_back(id);
        if (kept.size() != sourceBefore.size()) {
            source.items = std::move(kept);
            RecordPlaylistEdit(source, std::move(sourceBefore), L"move");
            sourceChanged = true;
        }
    }
    g.libraryDirty = g.redraw = true;
    if (index == g.active || sourceChanged || (target.Folder() && g.active == 0))
        RebuildRows();
    else if (target.Folder())
        BuildLines();
    ShowMessage((target.Folder() ? L"Moved to " : L"Added to ") + target.name + L".");
}

void SetTheme(ThemeMode mode) {
    if (!ThemeAvailable(mode)) return;
    g.settings.defaultTheme = g.settings.theme = mode;
    SaveSettings();
    ApplyTheme();
    RebuildRows();
}

}  // namespace lx
