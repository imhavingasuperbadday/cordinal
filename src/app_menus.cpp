// Builds the menu bar and its ReplayGain submenu, the accelerator table, and the routine that keeps
// menu checkmarks and enabled state in sync with the app globals. The menus hold actions and the few
// toggles changed while a song plays; settings live in Preferences (app_tweaks.cpp). Command
// ids share IDM_*_BASE ranges so a whole group can be checked or enabled in one call.
#include "app.h"
#include "app_keys.h"
#include "app_packs.h"
#include "app_shelf.h"
#include "app_search_online.h"
#include "app_editions.h"
#include "app_helpers.h"
#include "app_discover.h"
#include "playlog.h"

namespace app {

namespace {

// The popup of `menu` (or `menu` itself) that holds command `id`, and the item's position in it.
HMENU FindCommand(HMENU menu, UINT id, int& position) {
    for (int i = 0, n = GetMenuItemCount(menu); i < n; ++i) {
        if (GetMenuItemID(menu, i) == id) {
            position = i;
            return menu;
        }
        if (HMENU sub = GetSubMenu(menu, i))
            if (HMENU found = FindCommand(sub, id, position)) return found;
    }
    return nullptr;
}

// A cancel command is in the menus only while there is something to cancel: it appears right after
// the command that starts the work and goes again when the work is done. When Essentials menus leave
// that command out, its cancel stays out with it: the command palette, which started the work, lists
// both (it reads the full menus).
void ShowWhileRunning(HMENU menu, UINT after, UINT id, const wchar_t* text, bool running) {
    int position = 0;
    if (HMENU shown = FindCommand(menu, id, position)) {
        if (!running) DeleteMenu(shown, position, MF_BYPOSITION);
    } else if (running) {
        if (HMENU host = FindCommand(menu, after, position))
            InsertMenuW(host, position + 1, MF_BYPOSITION | MF_STRING, id, text);
    }
}

// Essentials menus: drops what ui::kEssentialMenuItems doesn't name (a submenu goes with its items) and
// the separators that leaves leading, trailing or doubled, in one pass from the end.
void TrimToEssentials(HMENU menu) {
    bool separatorNext = true;  // what follows position i is a kept separator, or the end
    for (int i = GetMenuItemCount(menu) - 1; i >= 0; --i) {
        wchar_t text[256];
        // Every item of these menus has a label, so no text means a separator.
        const bool separator = !GetMenuStringW(menu, i, text, (int)std::size(text), MF_BYPOSITION);
        if (separator ? separatorNext : !ui::EssentialMenuItem(text, true)) DeleteMenu(menu, i, MF_BYPOSITION);
        else separatorNext = separator;
    }
    if (separatorNext) DeleteMenu(menu, 0, MF_BYPOSITION);  // a leading one; no-op on an empty menu
}

}  // namespace

void RebuildMenuBar() {
    if (!g.hwnd) return;
    HMENU old = MainMenuBar();
    ReplaceMenuBar(BuildMenu());
    if (old) DestroyMenu(old);
    if (g.accel) DestroyAcceleratorTable(g.accel);
    g.accel = BuildAccelerators();  // also puts your keys' labels on the new menus
}

// ReplayGain on or off, and what to do to tracks. How it sounds (the preamp, how much loud songs
// keep, measuring and estimating) is set in Preferences.
HMENU ReplayGainMenu() {
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, IDM_RG_ENABLE, L"&Enabled");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, IDM_RG_SCAN_SEL, L"&Scan selection");
    AppendMenuW(m, MF_STRING, IDM_RG_SCAN_PL, L"Scan &playlist");
    AppendMenuW(m, MF_STRING, IDM_RG_SCAN_ALL, L"Scan &library");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, IDM_RG_CLEAR, L"&Clear ReplayGain");
    AppendMenuW(m, MF_STRING, IDM_RG_WRITE_TAGS, L"&Write ReplayGain tags");
    return m;
}

HMENU BuildMenu(bool full) {
    HMENU bar = CreateMenu();
    HMENU file = CreatePopupMenu();
    AppendMenuW(file, MF_STRING, IDM_ADD_FILES, L"&Add files...\tCtrl+O");
    AppendMenuW(file, MF_STRING, IDM_ADD_FOLDER, L"Import &folder once...\tCtrl+Shift+O");
    AppendMenuW(file, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(file, MF_STRING, IDM_IMPORT_M3U, L"&Open playlist file...");
    AppendMenuW(file, MF_STRING, IDM_EXPORT_M3U, L"&Save playlist as...\tCtrl+S");
#ifndef CORDINAL_LITE
    AppendMenuW(file, MF_SEPARATOR, 0, nullptr);
    HMENU collection = CreatePopupMenu();
    AppendMenuW(collection, MF_STRING, IDM_EXPORT_COLLECTION, L"&Export collection...");
    AppendMenuW(collection, MF_STRING, IDM_IMPORT_COLLECTION, L"&Import collection...");
    AppendMenuW(collection, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(collection, MF_STRING, IDM_BACKUP, L"&Back up library and settings...");
    AppendMenuW(collection, MF_STRING, IDM_RESTORE_BACKUP, L"&Restore backup...");
    AppendMenuW(collection, MF_STRING, IDM_IMPORT_STATISTICS, L"Import pla&yback statistics...");
    AppendMenuW(collection, MF_STRING, IDM_RELOCATE_FOLDER, L"Re&locate missing folder...");
    AppendMenuW(file, MF_POPUP, (UINT_PTR)collection, L"Collection and &backups");
    AppendMenuW(file, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(file, MF_STRING, IDM_WEB_SERVER, L"&Web server...");
    AppendMenuW(file, MF_STRING, IDM_LISTENBRAINZ, L"S&crobbling...");
#else
    AppendMenuW(file, MF_SEPARATOR, 0, nullptr);
#endif
    AppendMenuW(file, MF_STRING, IDM_PREFERENCES, L"&Preferences...\tCtrl+,");
    AppendMenuW(file, MF_STRING, IDM_KEYBOARD, L"&Keyboard shortcuts...");
    AppendMenuW(file, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(file, MF_STRING, IDM_EXIT, L"E&xit");

    // Lite keeps its commands directly on the menu.
    auto menuGroup = [](HMENU parent, const wchar_t* label) {
#ifdef CORDINAL_LITE
        (void)label;
        return parent;
#else
        HMENU popup = CreatePopupMenu();
        AppendMenuW(parent, MF_POPUP, (UINT_PTR)popup, label);
        return popup;
#endif
    };
    HMENU edit = CreatePopupMenu();
    AppendMenuW(edit, MF_STRING, IDM_UNDO, L"&Undo\tCtrl+Z");
    AppendMenuW(edit, MF_STRING, IDM_REDO, L"Re&do\tCtrl+Y");
    AppendMenuW(edit, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(edit, MF_STRING, IDM_SELECT_ALL, L"Select &all\tCtrl+A");
    AppendMenuW(edit, MF_STRING, IDM_REMOVE, L"&Remove\tDel");
    AppendMenuW(edit, MF_STRING, IDM_CROP, L"&Keep only selected tracks");
    AppendMenuW(edit, MF_STRING, IDM_CLEAR, L"C&lear playlist");
    AppendMenuW(edit, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(edit, MF_STRING, IDM_RELOAD_TAGS, L"Rel&oad tags from files");
    HMENU cleanup = menuGroup(edit, L"Clean up &playlist");
    AppendMenuW(cleanup, MF_STRING, IDM_REMOVE_DUPES, L"Remove du&plicates");
    AppendMenuW(cleanup, MF_STRING, IDM_REMOVE_DEAD, L"Remove dead &items");
    AppendMenuW(edit, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(edit, MF_STRING, IDM_FIND, L"&Search\tCtrl+F");
    AppendMenuW(edit, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(edit, MF_STRING, IDM_PROPERTIES, L"Edit &tags...\tAlt+Enter");
    HMENU tags = menuGroup(edit, L"Ta&g tools");
    AppendMenuW(tags, MF_STRING, IDM_EDIT_ALBUM_TAGS, L"Edit al&bum tags...");
#ifndef CORDINAL_LITE
    AppendMenuW(tags, MF_STRING, IDM_MAKE_ALBUM, L"&Make album...");
#endif
    AppendMenuW(tags, MF_STRING, IDM_PARSE_TAGS, L"Gu&ess tags from title / filename...");
#ifndef CORDINAL_LITE
    AppendMenuW(tags, MF_STRING, IDM_TAG_ALBUM_MB, L"Tag album from MusicBrain&z...");
#endif
    AppendMenuW(edit, MF_STRING, IDM_FAVORITE, L"&Favorite\tCtrl+D");
    AppendMenuW(tags, MF_STRING, IDM_TAG_UNDO, L"Undo last ta&g edit");
    AppendHelperTools(edit, true);  // the tools of the helpers that are on, when there are any

    HMENU playback = CreatePopupMenu();
    AppendMenuW(playback, MF_STRING, IDM_PLAY_PAUSE, L"&Play / Pause\tSpace");
    AppendMenuW(playback, MF_STRING, IDM_STOP, L"&Stop");
    AppendMenuW(playback, MF_STRING, IDM_MUTE, L"&Mute\tCtrl+M");
    AppendMenuW(playback, MF_STRING, IDM_PREV, L"Previo&us\tCtrl+Left");
    AppendMenuW(playback, MF_STRING, IDM_NEXT, L"Ne&xt\tCtrl+Right");
    HMENU chapters = CreatePopupMenu();
    AppendMenuW(chapters, MF_STRING, IDM_CHAPTER_PREV, L"&Previous chapter\tAlt+Left");
    AppendMenuW(chapters, MF_STRING, IDM_CHAPTER_NEXT, L"&Next chapter\tAlt+Right");
    AppendMenuW(chapters, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(chapters, MF_STRING, IDM_PASTE_CHAPTERS, L"Paste c&hapters from clipboard");
    AppendMenuW(chapters, MF_STRING, IDM_CLEAR_CHAPTERS, L"&Clear pasted chapters");
    AppendMenuW(chapters, MF_STRING, IDM_FIND_CHAPTERS, L"Find chapters on &YouTube");
    AppendMenuW(playback, MF_POPUP, (UINT_PTR)chapters, L"&Jump to chapter");
    AppendMenuW(playback, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(playback, MF_STRING, IDM_SHUFFLE, L"S&huffle\tCtrl+H");
    AppendMenuW(playback, MF_STRING, IDM_SHUFFLE_ALBUMS, L"Shuffle a&lbums");
    AppendMenuW(playback, MF_STRING, IDM_RADIO, L"Autopla&y");
    AppendMenuW(playback, MF_STRING, IDM_REPEAT_BASE + (int)Repeat::Off, L"Repeat o&ff");
    AppendMenuW(playback, MF_STRING, IDM_REPEAT_BASE + (int)Repeat::All, L"&Repeat playlist\tCtrl+R");
    AppendMenuW(playback, MF_STRING, IDM_REPEAT_BASE + (int)Repeat::One, L"Repeat &track");
    AppendMenuW(playback, MF_STRING, IDM_STOP_AFTER, L"Stop &after current");
    AppendMenuW(playback, MF_STRING, IDM_QUEUE_CLEAR, L"Clear the &queue");
    HMENU history = menuGroup(playback, L"H&istory and resume");
    AppendMenuW(history, MF_STRING, IDM_SPOTS, L"Pick up &where you left off...");
    AppendMenuW(history, MF_STRING, IDM_PLAY_HISTORY, L"Play h&istory...");
    AppendMenuW(playback, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(playback, MF_POPUP, (UINT_PTR)ReplayGainMenu(), L"Replay&Gain");
    HMENU speed = CreatePopupMenu(), tempo = CreatePopupMenu(), tuning = CreatePopupMenu();
    for (int i = 0; i < (int)std::size(kSpeeds); ++i) {
        wchar_t buf[32];
        swprintf_s(buf, kSpeeds[i] == 1 ? L"&Normal" : L"%gx", kSpeeds[i]);
        AppendMenuW(speed, MF_STRING, IDM_SPEED_BASE + i, buf);
    }
    for (int i = 0; i < (int)std::size(kTempos); ++i) {
        wchar_t buf[32];
        swprintf_s(buf, kTempos[i] == 1 ? L"&Normal" : L"%gx", kTempos[i]);
        AppendMenuW(tempo, MF_STRING, IDM_TEMPO_BASE + i, buf);
    }
    static const wchar_t* const tuningLabels[] = {
        L"4&15 Hz", L"4&32 Hz", L"&Normal (440 Hz)", L"44&2 Hz", L"44&4 Hz", L"4&52 Hz",
    };
    static_assert(std::size(tuningLabels) == std::size(kTunings));
    for (int i = 0; i < (int)std::size(kTunings); ++i)
        AppendMenuW(tuning, MF_STRING, IDM_TUNING_BASE + i, tuningLabels[i]);
    AppendMenuW(tuning, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(tuning, MF_STRING, IDM_TUNING_CUSTOM, L"&Custom Hz...");
    HMENU rates = menuGroup(playback, L"Spee&d and pitch");
    AppendMenuW(rates, MF_POPUP, (UINT_PTR)speed, L"Spee&d (pitch follows)");
    AppendMenuW(rates, MF_POPUP, (UINT_PTR)tempo, L"Temp&o (pitch stays)");
    AppendMenuW(rates, MF_POPUP, (UINT_PTR)tuning, L"Tuning (A4 H&z)");
    HMENU reverb = CreatePopupMenu();
    static const wchar_t* const reverbNames[] = {L"&Off", L"&Room", L"&Hall", L"&Plate"};
    for (int i = 0; i < (int)ReverbPreset::Count; ++i) AppendMenuW(reverb, MF_STRING, IDM_REVERB_BASE + i, reverbNames[i]);
    AppendMenuW(reverb, MF_SEPARATOR, 0, nullptr);
    static const wchar_t* const mixNames[] = {L"&Subtle (25%)", L"&Light (40%)", L"&Medium (55%)", L"S&trong (75%)"};
    for (int i = 0; i < (int)std::size(kReverbMixes); ++i) AppendMenuW(reverb, MF_STRING, IDM_REVERB_MIX_BASE + i, mixNames[i]);
    HMENU effects = menuGroup(playback, L"Sound effe&cts");
    AppendMenuW(effects, MF_POPUP, (UINT_PTR)reverb, L"Rever&b");
    AppendMenuW(effects, MF_STRING, IDM_NIGHT_MODE, L"&Night mode");
    AppendMenuW(effects, MF_STRING, IDM_BITCRUSH, L"Bit&crush");
    AppendMenuW(playback, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(playback, MF_STRING, IDM_EQUALIZER, L"&Equalizer...\tCtrl+E");
    AppendMenuW(playback, MF_STRING, IDM_HEADPHONES, L"Headphones and de&vice settings...");

    HMENU playlist = CreatePopupMenu();
    AppendMenuW(playlist, MF_STRING, IDM_NEW_PL, L"&New playlist\tCtrl+N");
    AppendMenuW(playlist, MF_STRING, IDM_NEW_FOLDER, L"Ne&w folder");
    AppendMenuW(playlist, MF_STRING, IDM_SHOW_FAVORITES, L"&Favorites");
    HMENU automatic = menuGroup(playlist, L"&Auto-playlists");
    AppendMenuW(automatic, MF_STRING, IDM_NEW_AUTO, L"New &auto-playlist...");
    AppendMenuW(automatic, MF_STRING, IDM_SAVE_SEARCH_AUTO, L"Save searc&h as auto-playlist");
    AppendMenuW(playlist, MF_STRING, IDM_QUEUE_SAVE_PLAYLIST, L"Save queue as &playlist");
    AppendMenuW(automatic, MF_STRING, IDM_EDIT_AUTO, L"&Edit auto-playlist rules...");
    HMENU mixes = CreatePopupMenu();
    static const wchar_t* const mixMenuNames[] = {L"&Favorites", L"On Re&peat", L"For&gotten Favorites",
                                                  L"&Recently Added", L"Mix like this &song"};
    static_assert(std::size(mixMenuNames) == (size_t)MixPreset::Count);
    for (int i = 0; i < (int)MixPreset::Count; ++i)
        AppendMenuW(mixes, MF_STRING, IDM_MIX_BASE + i, mixMenuNames[i]);
    AppendMenuW(playlist, MF_POPUP, (UINT_PTR)mixes, L"Mixe&s");
    AppendPackAutoPlaylists(playlist);
    AppendMenuW(playlist, MF_STRING, IDM_RENAME_PL, L"&Rename playlist\tF2");
    AppendMenuW(playlist, MF_STRING, IDM_REMOVE_PL, L"&Close playlist\tCtrl+W");
    AppendMenuW(playlist, MF_STRING, IDM_DUPLICATE_PL, L"&Duplicate playlist\tCtrl+Shift+D");
    AppendMenuW(playlist, MF_STRING, IDM_REOPEN_PL, L"Re&open closed playlist\tCtrl+Shift+T");
    HMENU tabs = menuGroup(playlist, L"Playlist ta&bs");
    AppendMenuW(tabs, MF_STRING, IDM_MOVE_PL_LEFT, L"Move &left\tCtrl+Shift+PageUp");
    AppendMenuW(tabs, MF_STRING, IDM_MOVE_PL_RIGHT, L"Move ri&ght\tCtrl+Shift+PageDown");
    AppendMenuW(playlist, MF_STRING, IDM_PLAYING_PL, L"Reveal playing &track\tCtrl+J");
    HMENU playing = menuGroup(playlist, L"Now play&ing");
    AppendMenuW(playing, MF_STRING, IDM_PLAYING_SHOW_ALBUM, L"Show playing al&bum");
    AppendMenuW(playing, MF_STRING, IDM_PLAYING_SHOW_ARTIST, L"Show playing art&ist");
#ifdef CORDINAL_LITE
    AppendMenuW(playlist, MF_SEPARATOR, 0, nullptr);
#endif
    AppendMenuW(tabs, MF_STRING, IDM_NEXT_PL, L"Ne&xt playlist\tCtrl+Tab");
    AppendMenuW(tabs, MF_STRING, IDM_PREV_PL, L"Pre&vious playlist\tCtrl+Shift+Tab");

    HMENU library = CreatePopupMenu();
    AppendMenuW(library, MF_STRING, IDM_LIBRARY_FOLDERS, L"Library &folders...");
    AppendMenuW(library, MF_STRING, IDM_RESCAN, L"&Rescan folders");
#ifndef CORDINAL_LITE
    AppendMenuW(library, MF_STRING, IDM_OPEN_SHELF, L"Shelf (&3D library)...\tCtrl+Shift+S");
#endif
    AppendMenuW(library, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(library, MF_STRING, IDM_INBOX_ACCEPT_ALL, L"Add everything in the &Inbox");
    AppendMenuW(library, MF_STRING, IDM_REMOVE_MISSING, L"For&get missing files...");
    AppendMenuW(library, MF_STRING, IDM_RECENT_ADDITIONS, L"Remove recen&t additions (24 hours)...");
#ifndef CORDINAL_LITE
    AppendMenuW(library, MF_SEPARATOR, 0, nullptr);
    HMENU online = CreatePopupMenu();
    AppendMenuW(online, MF_STRING, IDM_WEBFETCH, L"Save music from the &web...");
    AppendMenuW(online, MF_STRING, IDM_RELEASE_RADAR, L"New releases &by your favorite artists...");
    AppendMenuW(online, MF_STRING, IDM_KEEP_DISCOVERY, L"&Keep the discovered song\tCtrl+Alt+K");
    AppendMenuW(online, MF_STRING, IDM_STEAM, L"Add &Steam soundtracks");
    AppendMenuW(library, MF_POPUP, (UINT_PTR)online, L"&Online music");
    HMENU files = CreatePopupMenu();
    AppendMenuW(files, MF_STRING, IDM_ORGANIZE, L"Organi&ze files...");
    AppendMenuW(files, MF_STRING, IDM_ORGANIZE_UNDO, L"&Undo last organize");
    AppendMenuW(files, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(files, MF_STRING, IDM_CONVERT, L"Con&vert...");
    AppendMenuW(files, MF_STRING, IDM_CONVERT_UNDO, L"Undo &last conversion");
    AppendMenuW(files, MF_STRING, IDM_RIP_CD, L"Rip C&D...");
    AppendMenuW(library, MF_POPUP, (UINT_PTR)files, L"File too&ls");
    HMENU devices = CreatePopupMenu();
    AppendMenuW(devices, MF_STRING, IDM_COPY_TO, L"Cop&y to folder or device...");
    AppendMenuW(devices, MF_STRING, IDM_SEND_PHONE, L"Send t&o phone...");
    AppendMenuW(devices, MF_STRING, IDM_IPOD_SYNC, L"Sync to i&Pod...");
    AppendMenuW(devices, MF_STRING, IDM_SYNC, L"Sync wit&h other PCs...");
    AppendMenuW(library, MF_POPUP, (UINT_PTR)devices, L"Cop&y and sync");
    AppendMenuW(library, MF_SEPARATOR, 0, nullptr);
    AppendEditionMenu(library);  // the same submenu a row's right-click shows
    HMENU missing = CreatePopupMenu();
    for (size_t i = 0; i < std::size(kMissingFields); ++i)
        AppendMenuW(missing, MF_STRING, IDM_MISSING_BASE + (UINT)i, FromUtf8(kMissingFields[i].label).c_str());
    AppendMenuW(library, MF_POPUP, (UINT_PTR)missing, L"Fi&nd missing information");
    AppendMenuW(library, MF_STRING, IDM_FETCH_COVERS, L"Fetch missing &covers...");
    AppendMenuW(library, MF_STRING, IDM_DUPLICATES, L"Find duplic&ates...");
    AppendMenuW(library, MF_STRING, IDM_LINT, L"Lint &my library...");
#endif

    HMENU view = CreatePopupMenu();
    // Ids follow ThemeMode so a single radio-check call can index them. Light and Dark lead, then
    // Follow Windows, then the themed palettes (theme_palette.cpp ThemeInfo).
    HMENU themes = CreatePopupMenu();
    for (ThemeMode t : {ThemeMode::Light, ThemeMode::Dark, ThemeMode::System})
        AppendMenuW(themes, MF_STRING, IDM_THEME_BASE + (int)t, ThemeInfo(t).name);
    AppendMenuW(themes, MF_SEPARATOR, 0, nullptr);
    for (int t = (int)ThemeMode::Deltarune; t < (int)ThemeMode::Count; ++t)
        if (ThemeAvailable((ThemeMode)t)) AppendMenuW(themes, MF_STRING, IDM_THEME_BASE + t, ThemeInfo((ThemeMode)t).name);
    AppendPackThemes(themes);
    AppendMenuW(view, MF_POPUP, (UINT_PTR)themes, L"&Theme");
#ifndef CORDINAL_LITE
    HMENU extensions = menuGroup(view, L"E&xtensions");
    AppendMenuW(extensions, MF_POPUP, (UINT_PTR)PacksMenu(), L"Pac&ks");
    AppendMenuW(extensions, MF_POPUP, (UINT_PTR)HelpersMenu(), L"&Helpers");
    AppendMenuW(view, MF_SEPARATOR, 0, nullptr);
    HMENU browse = menuGroup(view, L"Online &music");
    AppendMenuW(browse, MF_STRING, IDM_OPEN_RADIO, L"&Radio\tCtrl+Shift+R");
    AppendMenuW(browse, MF_STRING, IDM_OPEN_ONLINE, L"Online &browse\tCtrl+Shift+B");
#endif
    AppendMenuW(view, MF_STRING, IDM_GROUP_ALBUMS, L"&Group tracks by album");
    HMENU albumSort = CreatePopupMenu();
    static const wchar_t* const kSortLabels[] = {L"&Artist A\x2013Z", L"Al&bum A\x2013Z", L"&Year (newest)",
                                                 L"&Recently added", L"&Most played", L"&Highest rated", L"Ran&dom wall"};
    static_assert(std::size(kSortLabels) == (size_t)ui::AlbumSort::Count);
    for (int i = 0; i < (int)ui::AlbumSort::Count; ++i)
        AppendMenuW(albumSort, MF_STRING, IDM_ALBUM_SORT_BASE + i, kSortLabels[i]);
    AppendMenuW(view, MF_POPUP, (UINT_PTR)albumSort, L"S&ort albums");
    AppendMenuW(view, MF_STRING, IDM_QUICK_FILTER_TOGGLE, L"&Quick filter bar");
    AppendMenuW(view, MF_STRING, IDM_ARTIST_INFO, L"Artist &info...");
    // The panels, the window's sizes, Big mode's panels and the mini player are in the Layout menu.
#ifndef CORDINAL_LITE
    AppendMenuW(view, MF_STRING, IDM_REVIEW, L"Listening &history...\tCtrl+Shift+H");
    AppendMenuW(view, MF_STRING, IDM_LEAN_BACK, L"&Now playing\tCtrl+Shift+F");
#endif
    AppendMenuW(view, MF_STRING, IDM_LIGHTWEIGHT, L"Light&weight mode\tCtrl+Shift+L");
    AppendMenuW(view, MF_STRING, IDM_ALWAYS_ON_TOP, L"&Always on top");
    AppendMenuW(view, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(view, MF_STRING, IDM_COMMAND_PALETTE, L"&Command palette...\tCtrl+Shift+P");
    AppendMenuW(view, MF_SEPARATOR, 0, nullptr);
    // The extras that play with your library and your listening, behind one entry.
#ifndef CORDINAL_NO_GAMES
    HMENU extras = CreatePopupMenu();
    AppendMenuW(extras, MF_STRING, IDM_GAME_NAME_THAT_TRACK, L"&Name That Track...");
    AppendMenuW(extras, MF_STRING, IDM_GAME_WHICH_CAME_FIRST, L"&Which Came First...");
    AppendMenuW(extras, MF_STRING, IDM_GAME_CIRCLE_PONG, L"&Circle Pong...");
    AppendMenuW(extras, MF_STRING, IDM_GAME_GROVE, L"Cardinal &Grove...");
    AppendMenuW(extras, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(extras, MF_STRING, IDM_POINTS, L"cordinal &points...");
    AppendMenuW(extras, MF_STRING, IDM_REVIEW, L"&Year in review...");
    AppendMenuW(view, MF_POPUP, (UINT_PTR)extras, L"Games and &stats");
#endif
    HMENU help = CreatePopupMenu();
    AppendMenuW(help, MF_STRING, IDM_DATA_CACHES, L"&Data and caches...");
    AppendMenuW(help, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(help, MF_STRING, IDM_ABOUT, L"&About cordinal");

    // The titles are shared with the Linux port's menu bar (ui_spec.h).
    HMENU menus[] = {file, edit, playback, playlist, library, view, LayoutMenu(), help};
    static_assert(std::size(menus) == std::size(ui::kMenuBar));
    // The Layout menu is filled again each time it opens (app_custom.cpp), so Essentials leaves it be.
    if (g.essentialMenus && !full)
        for (size_t i = 0; i < std::size(menus); ++i)
            if (i != (size_t)ui::kLayoutMenu) TrimToEssentials(menus[i]);
    for (size_t i = 0; i < std::size(menus); ++i) AppendMenuW(bar, MF_POPUP, (UINT_PTR)menus[i], ui::kMenuBar[i]);
    return bar;
}

// cordinal's own keys in its window. Ctrl+= / Ctrl+- and their keypad and shifted variants all map to
// the same size commands; Ctrl+R jumps straight to Repeat All (the command handler cycles onward).
std::vector<ACCEL> BuiltInAccelerators() {
    return {
        {FCONTROL | FSHIFT | FVIRTKEY, 'R', IDM_OPEN_RADIO},
        {FCONTROL | FSHIFT | FVIRTKEY, 'B', IDM_OPEN_ONLINE},
        {FCONTROL | FSHIFT | FVIRTKEY, 'S', IDM_OPEN_SHELF},
        {FCONTROL | FSHIFT | FVIRTKEY, 'T', IDM_REOPEN_PL},
        {FCONTROL | FSHIFT | FVIRTKEY, 'D', IDM_DUPLICATE_PL},
        {FCONTROL | FSHIFT | FVIRTKEY, VK_PRIOR, IDM_MOVE_PL_LEFT},
        {FCONTROL | FSHIFT | FVIRTKEY, VK_NEXT, IDM_MOVE_PL_RIGHT},
        {FCONTROL | FVIRTKEY, 'J', IDM_PLAYING_PL},
        {FCONTROL | FVIRTKEY, '1', IDM_SELECT_PL_BASE + 0},
        {FCONTROL | FVIRTKEY, '2', IDM_SELECT_PL_BASE + 1},
        {FCONTROL | FVIRTKEY, '3', IDM_SELECT_PL_BASE + 2},
        {FCONTROL | FVIRTKEY, '4', IDM_SELECT_PL_BASE + 3},
        {FCONTROL | FVIRTKEY, '5', IDM_SELECT_PL_BASE + 4},
        {FCONTROL | FVIRTKEY, '6', IDM_SELECT_PL_BASE + 5},
        {FCONTROL | FVIRTKEY, '7', IDM_SELECT_PL_BASE + 6},
        {FCONTROL | FVIRTKEY, '8', IDM_SELECT_PL_BASE + 7},
        {FCONTROL | FVIRTKEY, '9', IDM_SELECT_PL_BASE + 8},
        {FCONTROL | FVIRTKEY, 'O', IDM_ADD_FILES},
        {FALT | FVIRTKEY, VK_RETURN, IDM_PROPERTIES},
        {FCONTROL | FVIRTKEY, 'Z', IDM_UNDO},
        {FCONTROL | FVIRTKEY, 'Y', IDM_REDO},
        {FCONTROL | FVIRTKEY, VK_RETURN, IDM_QUEUE_NEXT},
        {FCONTROL | FVIRTKEY, 'Q', IDM_QUEUE_ADD},
        {FCONTROL | FSHIFT | FVIRTKEY, 'Q', IDM_QUEUE_SHOW},
        {FCONTROL | FSHIFT | FVIRTKEY, 'O', IDM_ADD_FOLDER},
        {FCONTROL | FVIRTKEY, 'S', IDM_EXPORT_M3U},
        {FCONTROL | FVIRTKEY, 'F', IDM_FIND},
        {FCONTROL | FVIRTKEY, 'N', IDM_NEW_PL},
        {FCONTROL | FVIRTKEY, 'D', IDM_FAVORITE},
        {FCONTROL | FVIRTKEY, 'W', IDM_REMOVE_PL},
        {FCONTROL | FVIRTKEY, 'E', IDM_EQUALIZER},
        {FCONTROL | FVIRTKEY, 'M', IDM_MUTE},
        {FCONTROL | FSHIFT | FVIRTKEY, 'M', IDM_MINI_PLAYER},
        {FCONTROL | FSHIFT | FVIRTKEY, 'H', IDM_REVIEW},
        {FCONTROL | FSHIFT | FVIRTKEY, 'F', IDM_LEAN_BACK},
        {FCONTROL | FSHIFT | FVIRTKEY, 'L', IDM_LIGHTWEIGHT},
        {FCONTROL | FVIRTKEY, VK_OEM_MINUS, IDM_SMALLER},
        {FCONTROL | FVIRTKEY, VK_SUBTRACT, IDM_SMALLER},
        {FCONTROL | FVIRTKEY, VK_OEM_PLUS, IDM_LARGER},
        {FCONTROL | FSHIFT | FVIRTKEY, VK_OEM_PLUS, IDM_LARGER},
        {FCONTROL | FVIRTKEY, VK_ADD, IDM_LARGER},
        {FCONTROL | FVIRTKEY, 'L', IDM_LYRICS},
        {FCONTROL | FVIRTKEY, VK_OEM_COMMA, IDM_PREFERENCES},
        {FCONTROL | FSHIFT | FVIRTKEY, 'P', IDM_COMMAND_PALETTE},
        {FCONTROL | FALT | FVIRTKEY, 'K', IDM_KEEP_DISCOVERY},
        {FCONTROL | FVIRTKEY, 'H', IDC_SHUFFLE},
        {FCONTROL | FVIRTKEY, 'R', IDM_REPEAT_BASE + (int)Repeat::All},
        {FVIRTKEY, VK_F2, IDM_RENAME_PL},
        {FSHIFT | FVIRTKEY, VK_F2, IDM_INLINE_EDIT},
        {FCONTROL | FVIRTKEY, VK_TAB, IDM_NEXT_PL},
        {FCONTROL | FSHIFT | FVIRTKEY, VK_TAB, IDM_PREV_PL},
        {FCONTROL | FVIRTKEY, VK_PRIOR, IDM_PREV_PL},
        {FCONTROL | FVIRTKEY, VK_NEXT, IDM_NEXT_PL},
        {FCONTROL | FVIRTKEY, VK_RIGHT, IDM_NEXT},
        {FCONTROL | FVIRTKEY, VK_LEFT, IDM_PREV},
        {FALT | FVIRTKEY, VK_RIGHT, IDM_CHAPTER_NEXT},
        {FALT | FVIRTKEY, VK_LEFT, IDM_CHAPTER_PREV},
    };
}

// Built at start and again when packs or your keys change: cordinal's keys, then the packs', then yours
// (app_keys.cpp), each in front of the last so it wins. The keys from any program follow, and the menus
// show your keys.
HACCEL BuildAccelerators() {
    std::vector<ACCEL> keys = BuiltInAccelerators();
    AppendPackAccelerators(keys);  // in front, so a pack's key wins
    ApplyKeyChanges(keys);         // and yours win over both
    RegisterPackHotkeys();
    RegisterGlobalKeys();
    ApplyShortcutLabels(MainMenuBar());
    return CreateAcceleratorTableW(keys.data(), (int)keys.size());
}

// Syncs checkmarks and enabled state after any state change, for the menu bar or one of its popups.
// Radio groups use their IDM_*_BASE offsets (repeat, reverb, theme, size). The cancel commands come
// and go with the work they stop.
void UpdateMainMenu(HMENU m) {
    const std::vector<TrackId> selectedTracks = SelectedTracks();
    const bool selected = !selectedTracks.empty();
    const bool allFavorite = selected && std::all_of(selectedTracks.begin(), selectedTracks.end(),
                                                     [](TrackId id) { return g_lib.Favorite(id); });
    const struct { UINT id; bool checked; } checks[] = {
        {IDM_SHUFFLE, g.shuffle == kShuffleTracks}, {IDM_SHUFFLE_ALBUMS, g.shuffle == kShuffleAlbums},
        {IDM_RADIO, g.radio}, {IDM_MUTE, g.volumePercent == 0},
        {IDM_RG_ENABLE, g.rgOn}, {IDM_STOP_AFTER, g.stopAfterCurrent}, {IDM_NIGHT_MODE, g.nightMode}, {IDM_BITCRUSH, g.bitcrush.enabled},
        {IDM_EQUALIZER, g.eq.enabled || g.eq.crossfeed}, {IDM_ALWAYS_ON_TOP, g.alwaysOnTop},
        {IDM_GROUP_ALBUMS, g.groupAlbums}, {IDM_LYRICS, LyricsPanelShown()},
        {IDM_QUEUE_SHOW, QueueShown()}, {IDM_LIGHTWEIGHT, g.lightweight},
        {IDM_OPEN_SHELF, ShelfActive()},
        {IDM_FAVORITE, allFavorite},
    };
    for (const auto& item : checks) CheckMenuItem(m, item.id, MF_BYCOMMAND | (item.checked ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuRadioItem(m, IDM_REVERB_BASE, IDM_REVERB_BASE + (int)ReverbPreset::Count - 1,
                       IDM_REVERB_BASE + (int)g.reverb.preset, MF_BYCOMMAND);
    for (int i = 0; i < (int)std::size(kReverbMixes); ++i)
        CheckMenuItem(m, IDM_REVERB_MIX_BASE + i, MF_BYCOMMAND | (std::fabs(g.reverb.mix - kReverbMixes[i]) < 0.005f ? MF_CHECKED : MF_UNCHECKED));
    for (int i = 0; i < (int)std::size(kSpeeds); ++i)
        CheckMenuItem(m, IDM_SPEED_BASE + i, MF_BYCOMMAND | (g.speed == kSpeeds[i] ? MF_CHECKED : MF_UNCHECKED));
    for (int i = 0; i < (int)std::size(kTempos); ++i)
        CheckMenuItem(m, IDM_TEMPO_BASE + i, MF_BYCOMMAND | (g.tempo == kTempos[i] ? MF_CHECKED : MF_UNCHECKED));
    bool tuningMatched = false;
    for (int i = 0; i < (int)std::size(kTunings); ++i) {
        const bool match = std::fabs(g.tuningHz - kTunings[i]) < 0.05;
        if (match) tuningMatched = true;
        CheckMenuItem(m, IDM_TUNING_BASE + i, MF_BYCOMMAND | (match ? MF_CHECKED : MF_UNCHECKED));
    }
    CheckMenuItem(m, IDM_TUNING_CUSTOM, MF_BYCOMMAND | (!tuningMatched ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuRadioItem(m, IDM_REPEAT_BASE, IDM_REPEAT_BASE + (int)Repeat::Count - 1, IDM_REPEAT_BASE + (int)g.repeat, MF_BYCOMMAND);
    // Built-in and pack themes are two id ranges of one radio group.
    for (int t = 0; t < ThemeTotal(); ++t) {
        int item = t < (int)ThemeMode::Count ? IDM_THEME_BASE + t : IDM_PACK_THEME_BASE + t - (int)ThemeMode::Count;
        if (t == (int)g.themeMode) CheckMenuRadioItem(m, item, item, item, MF_BYCOMMAND);
        else CheckMenuItem(m, item, MF_BYCOMMAND | MF_UNCHECKED);
    }
    CheckMenuRadioItem(m, IDM_SIZE_BASE, IDM_SIZE_BASE + (int)ViewSize::Count - 1, IDM_SIZE_BASE + (int)g.size, MF_BYCOMMAND);
    CheckMenuRadioItem(m, IDM_ALBUM_SORT_BASE, IDM_ALBUM_SORT_BASE + (int)ui::AlbumSort::Count - 1,
                       IDM_ALBUM_SORT_BASE + (int)g.albumSort, MF_BYCOMMAND);
    CheckMenuItem(m, IDM_QUICK_FILTER_TOGGLE, MF_BYCOMMAND | (g.quickFilters ? MF_CHECKED : MF_UNCHECKED));
    for (int i = 0; i < kPanelCount; ++i)
        CheckMenuItem(m, IDM_PANEL_BASE + i, MF_BYCOMMAND | (PanelOpen(i) ? MF_CHECKED : MF_UNCHECKED));
    UpdateLayoutMenu(m);
    UpdateConvertMenu(m);
    bool editable = Active().Editable();
    const bool manualScan = g.rgRunning && !g.rgAuto;  // the background measurer gives way to the user
    bool removable = Active().kind != PlaylistKind::Library && Active().kind != PlaylistKind::Inbox;
    bool populated = editable && !Active().items.empty();
    const bool hasInbox = std::any_of(g.playlists.begin(), g.playlists.end(),
                                      [](const Playlist& p) { return p.kind == PlaylistKind::Inbox && !p.items.empty(); });
    std::wstring undoDescription;
    const struct { UINT id; bool enabled; } enables[] = {
        {IDM_STOP, g.playing != kNone},
        {IDM_BACKUP, !BackupBusy()}, {IDM_RESTORE_BACKUP, !BackupBusy()},
        {IDM_ORGANIZE, !OrganizeBusy()}, {IDM_ORGANIZE_UNDO, !OrganizeBusy()},
        {IDM_REOPEN_PL, !g.closedPlaylists.empty()}, {IDM_RELOAD_TAGS, selected},
        {IDM_MOVE_PL_LEFT, g.active > 1}, {IDM_MOVE_PL_RIGHT, g.active > 0 && g.active + 1 < (int)g.playlists.size()},
        {IDM_PLAYING_PL, g.playing != kNone},
        {IDM_PLAYING_SHOW_ALBUM, g.playing != kNone}, {IDM_PLAYING_SHOW_ARTIST, g.playing != kNone},
        {IDM_INBOX_ACCEPT_ALL, hasInbox},
        {IDM_QUEUE_CLEAR, !g.queue.empty()}, {IDM_QUEUE_SAVE_PLAYLIST, !g.queue.empty()}, {IDM_SPOTS, g.resumeOn}, {IDM_PLAY_HISTORY, !PlayLog().empty()}, {IDM_SAVE_SEARCH_AUTO, !g.filter.empty() && !RadioActive() && !OnlineBrowseActive() && !ShelfActive()}, {IDM_EDIT_AUTO, Active().kind == PlaylistKind::Auto},
        {IDM_RENAME_PL, removable}, {IDM_REMOVE_PL, RadioActive() || OnlineBrowseActive() || removable},
        {IDM_REMOVE, selected && (editable || LibraryActive())}, {IDM_CROP, selected && editable},
        {IDM_CLEAR, populated}, {IDM_REMOVE_DUPES, populated}, {IDM_REMOVE_DEAD, populated},
        {IDM_PROPERTIES, selected}, {IDM_EDIT_ALBUM_TAGS, selected}, {IDM_MAKE_ALBUM, selected}, {IDM_PARSE_TAGS, selected}, {IDM_TAG_ALBUM_MB, selected}, {IDM_TAG_UNDO, CanUndoTagEdit(undoDescription)},
        {IDM_CHAPTER_PREV, g.playing != kNone && !RadioPlaying() && !PlayingChapters().empty()},
        {IDM_CHAPTER_NEXT, g.playing != kNone && !RadioPlaying() && !PlayingChapters().empty()},
        {IDM_PASTE_CHAPTERS, (g.playing != kNone && !RadioPlaying()) || selectedTracks.size() == 1},
        {IDM_CLEAR_CHAPTERS, (g.playing != kNone && !RadioPlaying() && HasUserChapters(g.playing)) ||
                                 (selectedTracks.size() == 1 && HasUserChapters(selectedTracks[0]))},
        {IDM_FIND_CHAPTERS, (g.playing != kNone && !RadioPlaying()) || selectedTracks.size() == 1},
        {IDM_RG_SCAN_PL, !manualScan}, {IDM_RG_SCAN_SEL, selected && !manualScan},
        {IDM_RG_SCAN_ALL, replaygain::HasLibraryTracks() && !manualScan},
        {IDM_RG_CLEAR, selected && !manualScan},
        {IDM_RG_WRITE_TAGS, selected && !manualScan},
        {IDM_FAVORITE, selected || (g.playing != kNone && g_lib.Contains(g.playing))},
        {IDM_KEEP_DISCOVERY, DiscoverCanKeep()},
        {IDM_MIX_BASE + (int)MixPreset::LikeThis, g.playing != kNone || selectedTracks.size() == 1},
    };
    for (const auto& item : enables) EnableMenuItem(m, item.id, MF_BYCOMMAND | (item.enabled ? MF_ENABLED : MF_GRAYED));
    // Undo names what it will undo: the newest of a playlist or folder change, a tag edit, or an import.
    std::wstring playlistUndo, redo, migUndo;
    uint64_t plTime = 0;
    bool canPlUndo = CanStepPlaylistEdit(false, &playlistUndo, &plTime);
    bool canRedo = CanStepPlaylistEdit(true, &redo);
    bool canMigUndo = CanUndoMigration(migUndo);

    uint64_t tagTime = !undoDescription.empty() ? NewestTagEditTime() : 0;
    uint64_t migTime = canMigUndo ? NewestMigrationTime() : 0;
    bool canUndo = canPlUndo || !undoDescription.empty() || canMigUndo;
    std::wstring undo = (canMigUndo && migTime >= plTime && migTime >= tagTime) ? migUndo :
                        (canPlUndo && (undoDescription.empty() || plTime >= tagTime)) ? playlistUndo :
                        undoDescription;
    // The names keep their access keys (&Undo, Re&do); a playlist's name may hold a literal '&'.
    auto keyed = [](const std::wstring& text, size_t key) {
        std::wstring out;
        for (size_t i = 0; i < text.size(); ++i) {
            if (i == key) out += L'&';
            out += text[i] == L'&' ? std::wstring(L"&&") : std::wstring(1, text[i]);
        }
        return out;
    };
    // Preserve whatever shortcut suffix ApplyShortcutLabels put on Undo / Redo.
    auto shortcutOf = [m](UINT id) -> std::wstring {
        wchar_t buf[256]{};
        GetMenuStringW(m, id, buf, (int)std::size(buf), MF_BYCOMMAND);
        std::wstring text = buf;
        size_t tab = text.find(L'\t');
        return tab == std::wstring::npos ? std::wstring() : text.substr(tab);
    };
    ModifyMenuW(m, IDM_UNDO, MF_BYCOMMAND | MF_STRING | (canUndo ? 0 : MF_GRAYED), IDM_UNDO,
                (keyed(canUndo ? undo : std::wstring(L"Undo"), 0) + shortcutOf(IDM_UNDO)).c_str());
    ModifyMenuW(m, IDM_REDO, MF_BYCOMMAND | MF_STRING | (canRedo ? 0 : MF_GRAYED), IDM_REDO,
                (keyed(canRedo ? redo : std::wstring(L"Redo"), 2) + shortcutOf(IDM_REDO)).c_str());
    ShowWhileRunning(m, IDM_ADD_FOLDER, IDM_CANCEL_IMPORT, L"Cancel i&mport", g.importRunning);
    ShowWhileRunning(m, IDM_STEAM, IDM_CANCEL_STEAM, L"Cancel soundtrack search", SteamDiscoveryRunning());
    EnableMenuItem(m, IDM_STEAM, MF_BYCOMMAND | (SteamDiscoveryRunning() ? MF_GRAYED : MF_ENABLED));
    ShowWhileRunning(m, IDM_FETCH_COVERS, IDM_FETCH_COVERS_CANCEL, L"Cancel cover search", CoverFetchBusy());
    EnableMenuItem(m, IDM_FETCH_COVERS, MF_BYCOMMAND | (CoverFetchBusy() ? MF_GRAYED : MF_ENABLED));
    ShowWhileRunning(m, IDM_RESCAN, IDM_WATCH_IMPORTED, L"&Watch imported folders", !g.importedFolders.empty());
    ShowWhileRunning(m, IDM_RG_SCAN_ALL, IDM_RG_CANCEL, L"Cancel sc&an", manualScan);
    ShowWhileRunning(m, IDM_CONVERT, IDM_CONVERT_CANCEL, L"Cancel conversion", ConvertBusy());
    ShowWhileRunning(m, IDM_RIP_CD, IDM_RIP_CANCEL, L"Cancel rip", RipBusy());
    EnableMenuItem(m, IDM_RIP_CD, MF_BYCOMMAND | (RipBusy() ? MF_GRAYED : MF_ENABLED));
    ShowWhileRunning(m, IDM_COPY_TO, IDM_COPY_CANCEL, L"Cancel copy", CopyBusy());
    ShowWhileRunning(m, IDM_SEND_PHONE, IDM_SEND_PHONE_CANCEL, L"Cancel send to phone", SendToPhoneBusy());
    ShowWhileRunning(m, IDM_BACKUP, IDM_CANCEL_BACKUP, L"Cancel backup", BackupBusy());
    ShowWhileRunning(m, IDM_IMPORT_COLLECTION, IDM_COLLECTION_CANCEL, CollectionCancelText().c_str(), CollectionRunning());
    for (UINT id : {IDM_EXPORT_COLLECTION, IDM_IMPORT_COLLECTION})
        EnableMenuItem(m, id, MF_BYCOMMAND | (CollectionBusy() ? MF_GRAYED : MF_ENABLED));
    const int tool = HelperToolIndex();
    ShowWhileRunning(m, IDM_HELPER_TOOL_BASE + std::max(tool, 0), IDM_HELPER_CANCEL, HelperCancelText().c_str(), tool >= 0);
    UpdateHelperMenu(m);
    UpdateEditionMenu(m);
    EnableMenuItem(m, IDM_COPY_TO, MF_BYCOMMAND | (CopyBusy() ? MF_GRAYED : MF_ENABLED));
    EnableMenuItem(m, IDM_IPOD_SYNC, MF_BYCOMMAND | (IpodBusy() ? MF_GRAYED : MF_ENABLED));
}

}  // namespace app
