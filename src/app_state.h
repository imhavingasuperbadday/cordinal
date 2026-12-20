// Shared state and declarations for the main window modules (app_*.cpp).
// Defines the global `g` App, the App message/control/command ids and small shared
// helpers. State is UI-thread owned; worker threads touch `g` only through the
// mutexes and atomics declared beside their fields, or by posting WM_APP_* messages.
#pragma once
#include "art.h"
#include "autoplaylist.h"
#include "cue.h"
#include "decoder.h"
#include "dsp.h"
#include "engine.h"
#include "headsets.h"
#include "library.h"
#include "playlist_shuffle.h"
#include "points.h"
#include "replaygain.h"
#include "resource.h"
#include "scanner.h"
#include "sfx.h"
#include "sort.h"
#include "tagwriter.h"
#include "tags.h"
#include "theme_palette.h"
#include "theme_win.h"
#include "titleformat.h"
#include "track_set.h"
#include "ui_spec.h"

#include <commctrl.h>
#include <dwmapi.h>
#include <psapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <uxtheme.h>
#include <windowsx.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <random>
#include <thread>
#include <unordered_map>
#include <unordered_set>

using Microsoft::WRL::ComPtr;

// Diagnostics run directly in cordinal-test.exe; the player forwards the same commands to it.
// Empty for ordinary player arguments; otherwise preserves the full diagnostic exit code.
std::optional<int> RunTestMode(const std::vector<std::wstring>& args);

namespace app {

// Posted-message ids the UI thread handles in WndProc; wParam/lParam layouts are
// noted inline where they carry a payload. Keeping work on the UI thread via posted
// messages is what lets workers stay lock-free with respect to the window.
constexpr UINT WM_APP_META = WM_APP + 2;
constexpr UINT WM_APP_RG = WM_APP + 3;
constexpr UINT WM_APP_SCAN = WM_APP + 4;
constexpr UINT WM_APP_BROWSE = WM_APP + 5;
constexpr UINT WM_APP_TAGWRITE = WM_APP + 6;
constexpr UINT WM_APP_ORGANIZE = WM_APP + 7;
constexpr UINT WM_APP_IMPORT = WM_APP + 8;
constexpr UINT WM_APP_ART = WM_APP + 9;
constexpr UINT WM_APP_CONVERT = WM_APP + 10;  // wParam 1: lParam is a ConvertResult; else lParam = files started
constexpr UINT WM_APP_COPY = WM_APP + 11;     // wParam 1: lParam is a CopyResult; else lParam = the plan index started
constexpr UINT WM_APP_RIP = WM_APP + 12;      // wParam 1: lParam is a cdrip::Result; else lParam = track << 8 | percent
// How long conversions stay undoable (Preferences > Conversion), in days, in the order offered.
constexpr unsigned kConvertMemoryDays[] = {1, 3, 7, 49};
// Playback speed (pitch follows), tempo (pitch stays), concert tuning (A4 Hz) and reverb amount, in menu order.
constexpr double kSpeeds[] = {0.5, 0.75, 0.9, 1.0, 1.1, 1.25, 1.5, 2.0};
constexpr double kTempos[] = {0.75, 0.9, 1.0, 1.1, 1.25, 1.5, 1.75, 2.0};
constexpr double kTunings[] = {415.0, 432.0, 440.0, 442.0, 444.0, 452.0};
constexpr double kTuningDefault = 440.0, kTuningMin = 220.0, kTuningMax = 880.0;
constexpr float kReverbMixes[] = {0.25f, 0.4f, 0.55f, 0.75f};
constexpr UINT WM_APP_SMTC = WM_APP + 60;          // wParam = smtc::Button
constexpr UINT WM_APP_LISTENBRAINZ = WM_APP + 61;  // see listenbrainz.h
constexpr UINT WM_APP_PEAKS = WM_APP + 62;         // wParam = peaks request id
constexpr UINT WM_APP_GROUP_ART = WM_APP + 63;     // album group header covers are ready
constexpr UINT WM_APP_TRAY = WM_APP + 64;          // the notification-area icon's callback
constexpr UINT WM_APP_STARTUP = WM_APP + 65;       // first frame is up: finish optional setup
constexpr UINT WM_APP_WEB = WM_APP + 66;           // server status/listening events are ready
constexpr UINT WM_APP_BACKUP = WM_APP + 67;        // lParam owns a backup worker result
constexpr UINT WM_APP_HELPER = WM_APP + 68;        // a helper tool's progress (wParam 0), or its result (1: lParam owns it)
constexpr UINT WM_APP_STEAM = WM_APP + 69;         // lParam owns discovered soundtrack folders
constexpr UINT WM_APP_IPOD = WM_APP + 70;          // iPod scan (1), progress (0) or sync result (2); lParam owns it
constexpr UINT WM_APP_COVERFETCH = WM_APP + 71;    // cover search results and progress (app_coverfetch.cpp)
constexpr UINT WM_APP_COLLECTION = WM_APP + 72;    // collection export/import progress (0), or its result (1: lParam owns it)
constexpr UINT WM_APP_KEYS = WM_APP + 73;          // a Lightweight mode numpad key: wParam = keymap numpad index, lParam = repeat
constexpr UINT WM_APP_SPEAKERS = WM_APP + 74;      // lParam owns the network speakers a search found
constexpr UINT WM_APP_DISCOVER = WM_APP + 75;      // lParam owns a discovered preview (app_discover.cpp)
constexpr UINT WM_APP_ONLINE_SEARCH = WM_APP + 76;  // lParam owns online search results (app_search_online.cpp)
constexpr UINT WM_APP_ONLINE_RESOLVE = WM_APP + 77; // lParam owns a resolved online song (app_search_online.cpp)
constexpr UINT WM_APP_ARTIST_PLAY = WM_APP + 78;    // lParam owns a resolved album track (app_artistinfo.cpp)
constexpr UINT WM_APP_UNINSTALLED_GAMES = WM_APP + 79;  // ask about uninstalled Steam games' folders (app_library.cpp)
constexpr UINT WM_APP_CHAPTERS_ONLINE = WM_APP + 80;    // lParam owns a YouTube chapter lookup's result (app_chapters_online.cpp)
constexpr UINT WM_APP_SEND = WM_APP + 81;               // Send to phone updates & completion (app_send.cpp)
constexpr UINT WM_APP_SHELF_ART = WM_APP + 82;          // Shelf studio cover thumbnails ready (app_shelf.cpp)
constexpr UINT WM_APP_SPOTIFY = WM_APP + 83;            // Spotify theme worker updates (app_spotify.cpp)
constexpr UINT_PTR kSearchTimer = 3;
constexpr UINT_PTR kOnlineSearchTimer = 7;
constexpr UINT_PTR kSpotifySearchTimer = 8;
constexpr UINT_PTR kUiTimer = 1;
constexpr UINT_PTR kBusyTimer = 5;  // animates the busy spinners (app_badges.cpp)
constexpr UINT_PTR kStripTimer = 2;  // the strip's controls show while the mouse is over it
constexpr UINT_PTR kPrefsTimer = 6;  // coalesces settings.ini writes off the click path
constexpr ULONG_PTR kCopyDataPaths = 0x43444650;    // 'CDFP': paths to add and play
constexpr ULONG_PTR kCopyDataAddPaths = 0x43444641;  // 'CDFA': paths to add without playing
constexpr ULONG_PTR kCopyDataCommand = 0x43444643;  // 'CDFC': a transport command
constexpr TrackId kNone = UINT32_MAX;
inline constexpr wchar_t kClassName[] = L"CordinalMainWindow";
inline constexpr wchar_t kEqClass[] = L"CordinalEqualizer";
inline constexpr wchar_t kHeadphonesClass[] = L"CordinalHeadphones";
inline constexpr wchar_t kEqGraphClass[] = L"CordinalEqGraph";
inline constexpr wchar_t kFoldersClass[] = L"CordinalLibraryFolders";
inline constexpr wchar_t kRelocateClass[] = L"CordinalRelocateFolder";
inline constexpr wchar_t kDataCachesClass[] = L"CordinalDataCaches";
inline constexpr wchar_t kAutoClass[] = L"CordinalAutoPlaylist";
inline constexpr wchar_t kAppName[] = L"cordinal";

// Control ids. The base+N blocks (IDC_BROWSER0, IDC_VIEW0, IDC_EQ_SLIDER0, ...) let
// handlers map an id back to an index by subtraction instead of a lookup table.
enum : int {
    IDC_LIST = 2001, IDC_TABS, IDC_SEEK, IDC_VOLUME, IDC_SEARCH, IDC_ORDER, IDC_STATUS,
    IDC_NP_TITLE, IDC_NP_SUB, IDC_TIME, IDC_SPEAKER, IDC_RENAME,
    IDC_PREV, IDC_PLAY, IDC_PAUSE, IDC_STOP, IDC_NEXT,
    IDC_BROWSER0, IDC_BROWSER1, IDC_BROWSER2, IDC_VIEW0, IDC_VIEW1, IDC_VIEW2, IDC_VIEW3, IDC_VIEW4, IDC_LIBVIEW,
    IDC_FOLDERS_LIST, IDC_FOLDERS_ADD, IDC_FOLDERS_REMOVE, IDC_FOLDERS_RESCAN, IDC_FOLDERS_HINT,
    IDC_EQ_ENABLE, IDC_EQ_LABEL, IDC_EQ_PRESET, IDC_EQ_RESET, IDC_EQ_SLIDER0,  // + kEqBands
    IDC_EQ_PARAMETRIC = 2850, IDC_EQ_CROSSFEED, IDC_EQ_IMPORT, IDC_EQ_APPLY, IDC_EQ_TEXT, IDC_EQ_HINT,
    IDC_EQ_DEVICE, IDC_EQ_REMEMBER, IDC_EQ_HARDWARE, IDC_EQ_HW_STATUS, IDC_EQ_HW_REFRESH, IDC_EQ_HW_APPLY,
    IDC_EQ_SIDETONE, IDC_EQ_IDLE, IDC_EQ_DND, IDC_EQ_HW_PRESET, IDC_EQ_SIDETONE_LABEL, IDC_EQ_IDLE_LABEL,
    IDC_EQ_CORDINAL_PAGE, IDC_EQ_HEADPHONE_PAGE, IDC_EQ_PAGE_HINT,
    IDC_EQ_HW_CURVE,
    IDC_EQ_RG_HEADROOM, IDC_EQ_RG_HEADROOM_LABEL,
    IDC_EQ_GRAPH, IDC_EQ_AUTO_PREAMP,
    IDC_EQ_P_FILTER, IDC_EQ_P_ADD, IDC_EQ_P_DEL, IDC_EQ_P_ON, IDC_EQ_P_TYPE,
    IDC_EQ_P_FREQ, IDC_EQ_P_FREQ_EDIT, IDC_EQ_P_GAIN, IDC_EQ_P_GAIN_EDIT, IDC_EQ_P_Q, IDC_EQ_P_Q_EDIT,
    IDC_EQ_SAVE_PRESET,
    IDC_SHUFFLE = 2900, IDC_REPEAT, IDC_RESUME,
    IDC_ELAPSED = 2910, IDC_LYRICS,
    IDC_FB_TREE = 2920, IDC_FB_VIEW, IDC_FB_FILTER, IDC_FB_PROPS,  // the foobar2000 theme's Album List panel
    IDC_FOLDERS_MUSIC,
    IDC_RADIO_TAB = 2930, IDC_SAVE_SEARCH, IDC_ONLINE_TAB, IDC_SHELF_TAB,
};

// Menu/command ids. The trailing ranges (IDM_*_BASE) reserve contiguous blocks so
// menus and the dispatch in app_commands.cpp can decode them by arithmetic.
enum : int {
    IDM_ADD_FILES = 3001, IDM_ADD_FOLDER, IDM_IMPORT_M3U, IDM_EXPORT_M3U, IDM_EXIT,
    IDM_SELECT_ALL, IDM_REMOVE, IDM_CROP, IDM_CLEAR, IDM_REMOVE_DUPES, IDM_REMOVE_DEAD, IDM_FIND,
    IDM_PLAY_PAUSE, IDM_STOP, IDM_PREV, IDM_NEXT, IDM_STOP_AFTER,
    IDM_NEW_PL, IDM_RENAME_PL, IDM_REMOVE_PL, IDM_NEXT_PL, IDM_PREV_PL,
    IDM_ALWAYS_ON_TOP, IDM_ABOUT, IDM_PLAY_SEL, IDM_SHOW_IN_EXPLORER, IDM_PROPERTIES,
    IDM_EQUALIZER, IDM_RG_SCAN_SEL, IDM_RG_SCAN_PL, IDM_RG_ENABLE,
    IDM_RG_AUTO_SCAN, IDM_RG_CANCEL, IDM_RG_CLEAR, IDM_RG_WRITE_TAGS,
    IDM_LIBRARY_FOLDERS, IDM_RESCAN, IDM_REMOVE_MISSING, IDM_RECENT_ADDITIONS, IDM_INBOX_ACCEPT, IDM_INBOX_ACCEPT_ALL, IDM_EXCLUDE,
    IDM_COLUMNS_RESET, IDM_QUEUE_NEXT, IDM_QUEUE_ADD, IDM_QUEUE_CLEAR, IDM_NEW_AUTO, IDM_EDIT_AUTO, IDM_ORGANIZE, IDM_ORGANIZE_UNDO, IDM_WEBFETCH,
    IDM_TAG_UNDO, IDM_OUTPUT_SHARED, IDM_OUTPUT_EXCLUSIVE,
    IDM_SOUND_EFFECTS, IDM_FORMAT, IDM_TASKBAR_PROGRESS, IDM_GAME_NAME_THAT_TRACK, IDM_GAME_WHICH_CAME_FIRST,
    IDM_POINTS, IDM_REVIEW, IDM_LISTENBRAINZ, IDM_STEAM, IDM_DUPLICATES, IDM_MUTE,
    IDM_GROUP_ALBUMS, IDM_MINI_PLAYER, IDM_LYRICS,
    IDM_START_WITH_WINDOWS,
    IDM_SMALLER, IDM_LARGER, IDM_PANELS_RESET, IDM_STARTUP_DEFAULTS,
    IDM_PREFERENCE_ASK, IDM_PREFERENCE_AUTO, IDM_PREFERENCE_MANUAL,
    IDM_REGION_PLAY, IDM_REGION_START, IDM_REGION_END,  // the seek bar's right-click menu (app_region.cpp)
    IDM_WEB_SERVER, IDM_PREFERENCES, IDM_COMMAND_PALETTE,
    IDM_BACKUP, IDM_RESTORE_BACKUP, IDM_IMPORT_STATISTICS,
    IDM_CANCEL_BACKUP, IDM_OPEN_RADIO, IDM_WRITE_STATISTICS, IDM_RG_SCAN_ALL, IDM_SYNC, IDM_SAVE_SEARCH_AUTO, IDM_OPEN_ONLINE,
    IDM_DUPLICATE_PL = 4000, IDM_REOPEN_PL, IDM_MOVE_PL_LEFT, IDM_MOVE_PL_RIGHT, IDM_PLAYING_PL,
    IDM_RELOAD_TAGS, IDM_CANCEL_IMPORT, IDM_WATCH_IMPORTED, IDM_CANCEL_STEAM, IDM_UNDO, IDM_REDO, IDM_QUEUE_SHOW,
    IDM_LIGHTWEIGHT, IDM_QUICK_PICK,  // Lightweight mode and its song picker (app_lightweight.cpp)
    // Commands only keys and the palette reach, and the Keyboard shortcuts window (app_keys.cpp).
    IDM_VOLUME_UP, IDM_VOLUME_DOWN, IDM_SEEK_BACK, IDM_SEEK_FORWARD, IDM_KEYBOARD,
    IDM_SELECT_PL_BASE = 4020,
    // Album editions (album_editions.h): manual grouping, preferred choice and comparison.
    IDM_EDITION_GROUP = 4100, IDM_EDITION_MANAGER, IDM_EDITION_PREFERRED, IDM_EDITION_REMOVE,
    IDM_EDITION_SPLIT, IDM_EDITION_COMPARE, IDM_EDITION_VERSIONS, IDM_EDITION_ART, IDM_EDITION_CLEAR_ART,
    IDM_SHUFFLE = 3200, IDM_REPEAT_BASE = 3201,  // + Repeat
    IDM_RESUME = 3205, IDM_SKIP_SHUFFLE, IDM_RADIO, IDM_HEADPHONES, IDM_SPOTS,
    IDM_REGION_LOOP = 3210, IDM_REGION_CLEAR, IDM_REGION_PLAYER_MENU,
    IDM_SHUFFLE_ALBUMS, IDM_TASTE,
    IDM_THEME_BASE = 3220,
    IDM_THEME_ROBOTIC = 3239,  // the DELTARUNE theme's Chapter 2 sounds (app_deltarune.cpp), after the themes
    IDM_RATE_BASE = 3260,    // + 0..10 half stars
    IDM_FAVORITE = 3271,     // the heart (library.h favorites), beside the rating range
    IDM_KEEP_DISCOVERY = 3272,  // keep the song discovered by Keep playing like this
    IDM_FOLLOW_UP, IDM_FOLLOW_UP_CLEAR,  // a row menu's Always play after (library.h FollowUp)
    IDM_LOOPS_BASE = 3280,   // + 0..3 passes through a game-music loop
    IDM_PANEL_BASE = 3285,   // + big mode panel (app_big.cpp)
    IDM_SIZE_BASE = 3290,    // + ViewSize
    IDM_COLUMN_BASE = 3300,  // + column type
    // Customize layout (app_custom.cpp): where the normal window's player docks and what it shows.
    IDM_LAYOUT_DOCK_BASE = 3400,    // + Dock
    IDM_LAYOUT_WAVE_BASE = 3405,    // + waveform size (slim, medium, tall)
    IDM_LAYOUT_WAVE_ROW = 3408, IDM_LAYOUT_PANELS_LEFT, IDM_LAYOUT_MENUS,
    IDM_LAYOUT_WAVE_SIZE = 3411,
    IDM_LAYOUT_PART_BASE = 3412,    // + part (kLayoutParts, app_custom.cpp)
    IDM_LAYOUT_PRESET_BASE = 3440,  // + preset
    // The waveform's look (app_fountain.cpp): its style, the fountain's toggles and colors.
    IDM_WAVE_STYLE_BASE = 3460,     // + waveform style (bars, fountain bars, Dark Fountain)
    IDM_WAVE_MOTION = 3464, IDM_WAVE_DR_COLORS, IDM_WAVE_GLOW, IDM_WAVE_BLACK,
    IDM_WAVE_COLOR_BASE = 3470,     // + Dock * 3 + (played, unplayed, theme colors)
    // Effects and smart volume (app_playback.cpp).
    IDM_REVERB_BASE = 3500,      // + ReverbPreset
    IDM_REVERB_MIX_BASE = 3505,  // + kReverbMixes index
    IDM_SPEED_BASE = 3510,       // + kSpeeds index
    IDM_TEMPO_BASE = 3520,       // + kTempos index
    IDM_LOUDNESS_COMP = 3530, IDM_NIGHT_MODE, IDM_RG_ESTIMATE, IDM_BITCRUSH,
    // Library > Convert... and undoing its replacements (app_convert.cpp).
    IDM_CONVERT = 3540, IDM_CONVERT_UNDO, IDM_CONVERT_CANCEL, IDM_CONVERT_RECYCLE, IDM_CONVERT_SHOW_ORIGINALS,
    IDM_CONVERT_MEMORY_BASE = 3550,  // + kConvertMemoryDays index
    // Copy to folder or device (app_copy.cpp): the selection or playlist, the playlist tab's, Cancel.
    IDM_COPY_TO = 3560, IDM_COPY_PL, IDM_COPY_CANCEL,
    // Library > Rip CD... and its Cancel (app_rip.cpp).
    IDM_RIP_CD = 3570, IDM_RIP_CANCEL,
    // Packs (app_packs.cpp): View > Packs, one item per pack, and the pack themes in View > Theme.
    IDM_PACK_BASE = 3600,        // + pack index, up to kMaxPacks
    IDM_PACKS_FOLDER = 3680, IDM_PACKS_RELOAD, IDM_PACKS_REPORT, IDM_PACKS_NEW,
    IDM_PACK_THEME_BASE = 3700,  // + pack theme index, up to kMaxPackThemes
    IDM_PACK_AUTO_BASE = 3800,   // + a pack auto-playlist in Playlist > Add auto-playlist from a pack
    IDM_PACK_COLSET_BASE = 3870, // + a column set in the track list header's menu
    // Helpers (app_helpers.cpp): View > Helpers, one item per helper and per visualizer, and the
    // tools in Edit > Run and the track list's right-click menu.
    IDM_HELPER_BASE = 3900,       // + helper index, up to kMaxHelpers
    IDM_HELPERS_FOLDER = 3932, IDM_HELPERS_RELOAD, IDM_HELPERS_REPORT, IDM_HELPER_CANCEL,
    IDM_HELPER_VIS_BASE = 3940,   // + visualizer, up to kMaxHelperVisualizers
    IDM_HELPER_TOOL_BASE = 3960,  // + tool, up to kMaxHelperTools
    // Classic iPod sync (app_ipod.cpp); the 4100 edition block ends before this.
    IDM_IPOD_SYNC = 4200,
    // Covers (app_coverfetch.cpp) and artist info.
    IDM_FIND_COVER = 4210, IDM_FETCH_COVERS, IDM_FETCH_COVERS_CANCEL, IDM_ARTIST_INFO, IDM_RESTORE_COVER,
    IDM_COVER_FILE, IDM_COVER_PASTE, IDM_EDIT_ALBUM_TAGS,  // the track menu's Cover submenu, Edit album tags
    IDM_MAKE_ALBUM,  // Edit > Make album (app_albummaker.cpp)
    IDM_TAG_ALBUM_MB,  // Edit > Tag album from MusicBrainz (app_albumtag.cpp)
    // File > Export collection and Import collection (app_collection.cpp), and Cancel.
    IDM_EXPORT_COLLECTION = 4220, IDM_IMPORT_COLLECTION, IDM_COLLECTION_CANCEL,
    IDM_MISSING_BASE = 4230,  // + kMissingFields index: Library > Find missing information
    IDM_PLAY_HISTORY = 4290,  // Playback > Play history (app_spots.cpp)
    // ASIO output (app_playback.cpp): the third output after IDM_OUTPUT_SHARED and _EXCLUSIVE, the driver
    // picker Preferences > Output links to, and the playing driver's own settings.
    IDM_OUTPUT_ASIO = 4300, IDM_ASIO_DRIVERS, IDM_ASIO_PANEL,
    IDM_ASIO_DRIVER_BASE = 4310,  // + installed driver index, up to kMaxAsioDrivers
    // Network speakers (app_playback.cpp): the chooser Preferences > Output links to, playing on this
    // computer again, searching again, and the speakers the last search found.
    IDM_SPEAKERS = 4350, IDM_SPEAKER_HERE, IDM_SPEAKER_SEARCH,
    IDM_SPEAKER_BASE = 4360,  // + found speaker index, up to kMaxSpeakers
    // The Layout menu's own starts (app_custom.cpp): a blank canvas, and the layouts you saved.
    IDM_LAYOUT_BLANK = 4400, IDM_LAYOUT_SAVE, IDM_LAYOUT_BAR, IDM_LAYOUT_KEEP_DEFAULT, IDM_LAYOUT_SIDE_VERTICAL,
    IDM_LAYOUT_SAVED_BASE = 4410,   // + saved layout, up to ui::kSavedLayouts
    IDM_LAYOUT_FORGET_BASE = 4420,  // + saved layout
    IDM_THEME_RESET_LIGHT = 4430, IDM_THEME_RESET_DARK,
    IDM_QUICKBAR_TOGGLE = 4435, IDM_QUICKBAR_EDIT,
    // Mi&xes (autoplaylist.h): Favorites, On Repeat, Forgotten Favorites, Recently Added,
    // Mix like this song. Each makes a tab, or brings the one with the same rules to the front.
    IDM_MIX_BASE = 4440,     // + MixPreset
    IDM_RELEASE_RADAR = 4450,  // Library > New releases by your favorite artists...
    IDM_LINT = 4451,           // Library > Lint library... (app_lint.cpp)
    IDM_ALBUM_SORT_BASE = 4500,     // + ui::AlbumSort
    IDM_QUICK_FILTER_TOGGLE = 4510,
    IDM_QUICK_FILTER_BASE = 4511,   // + index in ui::kQuickFilters
    IDM_QUEUE_SAVE_PLAYLIST = 4520,
    IDM_PLAYING_SHOW_ARTIST, IDM_PLAYING_SHOW_ALBUM,
    IDM_PARSE_TAGS = 4530,
    IDM_PASTE_CHAPTERS, IDM_CLEAR_CHAPTERS,
    IDM_CHAPTER_PREV, IDM_CHAPTER_NEXT,
    IDM_INLINE_EDIT,
    IDM_COLUMNS_HIDE_EMPTY,
    IDM_FIND_CHAPTERS,  // Playback > Jump to chapter > Find chapters on YouTube (app_chapters_online.cpp)
    IDM_GAME_CIRCLE_PONG,  // View > Games and stats > Circle Pong (app_pong.cpp)
    // Send to phone: Quick Drop QR + native LocalSend (app_send.cpp).
    IDM_SEND_PHONE = 4540, IDM_SEND_PHONE_PL, IDM_SEND_PHONE_CANCEL,
    IDM_RELOCATE_FOLDER = 4545,  // Library > Relocate missing folder... (app_library.cpp)
    IDM_DATA_CACHES = 4546,      // Help > Data & caches... / Preferences > Startup (app_platform.cpp)
    // Shelf (3D bookshelf, crate, disc tray; app_shelf.cpp).
    IDM_OPEN_SHELF = 4550, IDM_SHELF_TO_TRAY, IDM_SHELF_SHOW, IDM_SHELF_NEW, IDM_SHELF_CLEAR,
    IDM_SHELF_ASSIGN_BASE = 4560,  // + custom shelf index (up to 64 custom shelves in context menu)
    IDM_TUNING_BASE = 4630,        // + kTunings index
    IDM_TUNING_CUSTOM = 4645,
    IDM_NEW_FOLDER, IDM_PIN_FOLDER, IDM_DELETE_FOLDER, IDM_COLOR_FOLDER, IDM_FILL_FOLDER, IDM_FILL_PL,
    IDM_SHOW_FAVORITES,
    IDM_GAME_GROVE,
    IDM_LEAN_BACK,  // View > Lean back (app_review.cpp)
    IDM_DEST_BASE = 10000,  // + static playlist index, row popup only
    IDM_DEST_END = 60000,
};
constexpr int kMaxPacks = 64, kMaxPackThemes = 64, kMaxPackAutoPlaylists = 64, kMaxPackColumnSets = 30;
constexpr int kMaxHelpers = 32, kMaxHelperVisualizers = 16, kMaxHelperTools = 40;
constexpr int kMaxAsioDrivers = 32;
constexpr int kMaxSpeakers = 32;
// Column types run from the built-in columns on into the packs' (app_packs.cpp), each a command id.
constexpr int kMaxColumnTypes = 100;
static_assert(ui::kColumnCount < kMaxColumnTypes);

// Shuffle and repeat are independent: shuffle visits the playlist once, in random track or album
// order, then stops unless repeat is on.
enum class Repeat : uint8_t { Off, All, One, Count };

// The main window's sizes, smallest first; Ctrl+- and Ctrl+= step through them (app_sizes.cpp).
enum class ViewSize : uint8_t { Compact, Normal, Spotlight, Big, Count };
enum class PreferenceSaving : uint8_t { Ask, Automatic, Manual, Count };

// Where the normal window's player sits. At a side it becomes a column and its waveform runs down.
enum class Dock : uint8_t { Top, Bottom, Left, Right, Count };

// The normal window's arrangement (app_custom.cpp), kept in [Layout] of settings.ini. The other
// sizes keep their own fixed arrangements.
struct MainLayout {
    Dock player = Dock::Top;
    uint8_t waveSize = 0;     // 0 slim, 1 medium, 2 tall: the band's height, or the column's width
    bool waveOwnRow = false;  // at the top or bottom: the waveform on a line of its own under the buttons
    bool transport = true, order = true, wave = true, times = true, volume = true;
    bool nowPlaying = true, largeCover = false, points = false;
    bool tabs = true, search = true, views = true, upNext = false, panelsLeft = false;
    bool status = true, menuBar = true;
    // ReplayGain / EQ / output in the status bar: on, since they are the buttons that switch them.
    bool statusDetails = true;
    // Extras that crowd the window, off unless asked for: the item count after each tab's name and
    // how-to hints in the now playing line.
    bool tabCounts = false, hints = false;
    int sideWidth = 300;   // side panels' width in 96-DPI pixels (180..480)
    int pad = ui::kPad;    // outer window margin in 96-DPI pixels (0..16)
    bool operator==(const MainLayout&) const = default;
};

// The track list's columns live in ui_spec.h, shared with the Linux port.
using ui::Column;
using ui::kColumns;
using ui::kColumnCount;
using ui::kColRating;
using ui::kColBpm;
using ui::kColCover;
using ui::kColMood;
using ui::kColTrackNo;
using ui::kColTitleArtist;
using ui::kColApolloTitle;
using ui::kColApolloBitrate;
using ui::kColApolloRate;
using ui::kColApolloBits;
using ui::kColApolloSize;
using ui::kColApolloTag;
inline const std::vector<int> kDefaultColumns(std::begin(ui::kDefaultColumns), std::end(ui::kDefaultColumns));

// The Library tab's main view and its column browser.
enum class LibraryMode { Tracks, AlbumTracks, Albums, Artists, Count };

struct StartupPreferences {
    ViewSize size = ViewSize::Normal;
    bool mini = false;
    ThemeMode theme = ThemeMode::Light;
    LibraryMode library = LibraryMode::Albums;
    bool browser = true;
    MainLayout layout;
    int coverSize = 160, browserHeight = 150;
    bool operator==(const StartupPreferences&) const = default;
};
// Saved as indices in settings.ini; append fields so existing panes keep their meaning.
enum class BrowseField : uint8_t { Genre, AlbumArtist, Artist, Album, Composer, Year, Label, Grouping, Folder, Count };
constexpr int kViewButtons = (int)LibraryMode::Count + 1;  // the modes, then the browser toggle

struct BrowserPane {
    HWND list = nullptr;
    BrowseField field = BrowseField::Genre;
    std::vector<StringPool::Handle> values;  // rows 1.. (row 0 is "All")
    std::vector<uint32_t> counts;
    std::vector<StringPool::Handle> selected;  // empty = all
};

// Consecutive tracks of one album in a track list, shown under a two-row header (app_groups.cpp).
struct TrackGroup {
    uint32_t firstView, count;  // g.view positions of its tracks
    uint32_t firstRow;          // list row of its header; its tracks follow
    uint32_t pad = 0;           // empty rows after its tracks (the foobar2000 theme fits its cover)
    StringPool::Handle album, artist, date;  // artist: the album artist, or the one artist of all its tracks, or 0
    double seconds;
    uint64_t collapseKey = 0;
    uint16_t discCount = 1;
    bool multiDisc = false;
    bool collapsed = false;
};

struct TokenInfo {
    TrackId id;
    int pl;
    uint64_t playlistIdentity = 0;
    uint32_t index = UINT32_MAX, following = UINT32_MAX, anchorIndex = UINT32_MAX;
    uint32_t radioNext = UINT32_MAX;  // stable radio choice while the engine decodes ahead
    TrackId anchor = UINT32_MAX;  // playlist position playback continues from (queued tracks: the
                                  // track before the queue); UINT32_MAX = the track itself
    bool queued = false;          // came from the queue and is still at its head
    TrackId chainStart = UINT32_MAX;  // an always-play-after follow-up: the track its chain began with
    uint8_t chain = 0;                // ... and how many follow-ups led here
    bool estimated = false;       // the engine's quick loudness estimate arrived (estimate, LUFS)
    double estimate = 0;
    TrackId Position() const { return anchor != UINT32_MAX ? anchor : id; }
};

// ---------------------------------------------------------------------------
// State

// Worker hand-off records: the UI thread queues requests; workers post results back
// (WM_APP_IMPORT / WM_APP_ART / WM_APP_META / ...) so no UI state is touched off-thread.
struct ImportRequest { uint64_t playlistIdentity; std::vector<std::wstring> inputs; bool playFirst; };
struct ImportBatch {
    uint64_t playlistIdentity;
    std::vector<std::wstring> paths;
    std::vector<std::wstring> folders;  // the final batch: the request's inputs that were folders
    bool playFirst = false, final = false, cancelled = false;
    size_t added = 0, errors = 0;
};
struct ArtRequest { uint64_t generation = 0; std::wstring path; int size = 64; unsigned disc = 0, discTotal = 0; };
struct ArtResult { uint64_t generation; ArtImage image, disc; std::string jpeg; };
struct ClosedPlaylist { Playlist playlist; int index; };


// The single application instance (`g`). Fields below are UI-thread owned except the
// worker-thread groups (art/import/tag/ReplayGain), each of which is guarded by its own
// mutex/atomic and reports back by posting to g.hwnd.
struct App {
    HINSTANCE inst = nullptr;
    HWND hwnd = nullptr, list = nullptr, header = nullptr, tabs = nullptr, seek = nullptr, volume = nullptr,
         status = nullptr, search = nullptr, saveSearch = nullptr, npTitle = nullptr, npSub = nullptr, time = nullptr,
         speaker = nullptr, tips = nullptr, rename = nullptr, eqWnd = nullptr, headphonesWnd = nullptr, foldersWnd = nullptr,
         relocateWnd = nullptr, dataCachesWnd = nullptr,
         elapsed = nullptr;  // left of the seek bar; `time` on its right shows the time left or the length
    bool timeRemaining = true;  // click the time right of the seek bar to switch
    bool waveform = true;      // off uses a regular seek bar, overriding live waveform and fountain settings
    bool liveWaveform = false;  // animate the audio being heard instead of the whole-song overview
    bool liveFountain = false;  // let the DELTARUNE fountain follow audible audio, including radio
    bool fullLiveWaveform = true;  // light the whole live display instead of splitting it at the song position
    bool wave60Fps = false;     // animate the live seek bar 60 times a second instead of 30
    int bandWaveSize = 0;       // normal top/bottom waveform height; 0 follows the layout preset
    int seekStyle = 0;          // the seek bar's look, whole song or live: SeekStyle (peaks.h)
    int moodColors = 0;         // the moodbar's colours: MoodColors (peaks.h)
    int moodWaveColors = 0;     // the mood waveform's: 0 the moodbar's, else MoodColors + 1
    int waveColor = 0;          // the plain waveform's colour and the moodbar's base: WaveColors (peaks.h)
    int waveRestColor = 0;      // the waveform's unplayed part: WaveRestColors (peaks.h)
    bool smoothSeek = false;    // soften the whole song's outline and blend its moodbar colours
    bool volumeWedge = false;   // draw the volume slider as a classic rising wedge with a block handle
    bool batteryStatus = true;  // wireless headphones' and speakers' battery levels in the status bar (battery.h)
    bool smoothScroll = false;  // the library view eases toward wheel and paging moves (off by default)
    bool waveReflection = true; // mirror the waveform below its center line, for the waveform and moodbar styles
    bool waveFullHeight = true; // unmirrored, the waveforms still fill both halves, the lower as bright
    bool seekGlow = true;       // the seek bar's colours glow softly past its edges, every style and source alike
    bool pauseFade = true;      // the waveform fades to its paused colour and back instead of switching at once
    int coverFade = 0;          // the cover's change to the next one: coverfade::Style, off by default (cover_fade.h)
    bool coverDisc = true;      // show the player's album cover printed onto a spinning optical disc (drag to DJ-scratch)
    bool resumeOn = true;       // remember the stopped / last-playing track's position across restarts
    bool resumeInSong = false;  // reopen with that track loaded, paused where it stopped
    bool resumePlay = false;    // start a reopened track at once instead of waiting paused
    bool explorerMenu = true;   // Explorer's folder verbs point at this build (app_platform.cpp)
    HWND buttons[6] = {};
    HWND fbButtons[2] = {};  // stop and pause: the foobar2000 theme's toolbar has its own (app_foobar.cpp)
    HACCEL accel = nullptr;
    UINT dpi = 96;
    HFONT font = nullptr, fontBold = nullptr, fontTitle = nullptr, fontSymbol = nullptr, fontArt = nullptr,
          fontIcons = nullptr,  // Segoe MDL2 Assets: the transport glyphs
          fontIconsBig = nullptr,  // the same, for the compact player's larger buttons
          fontIconsHuge = nullptr;  // and for big mode's
    RECT artRect{};

    ThemeMode themeMode = ThemeMode::Light;
    bool dark = false;
    const Palette* pal = &LightPalette();
    HBRUSH fieldBrush = nullptr, surfaceBrush = nullptr;

    std::vector<Playlist> playlists;
    int active = 0;
    uint64_t nextPlaylistIdentity = 1;
    std::deque<ClosedPlaylist> closedPlaylists;
    bool searchPending = false, closing = false, restoringView = false, compactPending = false;
    bool startupTheme = true;  // the first ApplyTheme runs before the window can paint
    bool startupPaths = false;  // the command line named files: they play instead of reopening the last track
    std::vector<uint32_t> view;  // the visible item indices of the active playlist, in order
    std::vector<TrackGroup> groups;  // album headers among them; list rows = view + header and pad rows per group
    std::unordered_set<uint64_t> collapsedGroups;
    bool groupAlbums = true;
    // Now Playing lists only the playing track's album (when it has one), until a search is typed.
    bool npAlbumOnly = true;
    TrackId npAlbumTrack = kNone;  // the track whose album that list was narrowed to, kNone when it wasn't
    // The track whose album Now Playing last gained in full (CompleteAlbumInList), so removing one of its
    // rows isn't undone by the next rebuild. A new snapshot clears it.
    TrackId npCompleted = kNone;
    // The auto-playlists share one tab (TabSlots); it shows the one last opened, by identity.
    bool groupAutoTabs = true;
    uint64_t autoTabShown = 0;
    std::vector<int> tabSlots;  // the playlist each tab shows (RefreshTabs)
    std::vector<int> columns;    // list view subitem -> column type (kColumns index)
    std::wstring filter;
    int sortColumn = -1;  // column type
    bool sortAscending = true;

    Engine engine;
    unsigned long long nextToken = 1, decodingToken = 0, playingToken = 0, firstValidToken = 1;
    std::unordered_map<unsigned long long, TokenInfo> tokens;
    TrackId playing = kNone;
    int playingPl = -1;
    // Where playback stopped (Stop, or quitting while playing): the stopped strip offers to continue.
    TrackId resumeTrack = kNone;
    int resumePl = -1;
    double resumePos = 0;
    unsigned long long resumeToken = 0;  // the token Resume() started; it seeks once it plays
    // Songs left partway, newest first, each with where it was left (app_spots.cpp). A song drops out
    // once it plays to its end. spotLeft is the song just left on purpose, so its start doesn't count.
    std::vector<std::pair<TrackId, double>> spots;
    TrackId spotLeft = kNone;
    int shuffle = kShuffleOff;
    bool skipAwareShuffle = false, radio = false, taste = false;
    Repeat repeat = Repeat::Off;
    bool stopAfterCurrent = false, seeking = false, alwaysOnTop = false;
    bool essentialMenus = false;  // Preferences > View > Menus: the menu bar keeps only ui::kEssentialMenuItems
    uint8_t output = 0;      // the output wanted, an OutputMode: 0 shared, 1 WASAPI exclusive, 2 ASIO
    std::wstring asioDriver; // ASIO output's driver by its registry name; empty is the first installed
    std::string networkSpeaker;  // the network speaker playing instead of this computer (speakers::DeviceId), or empty
    bool upmix = false;      // spread stereo over a surround device's speakers (shared output)
    bool nativeDsd = false;  // play DSF/DSDIFF as DSD (DoP, or ASIO's native mode) on exclusive or ASIO output
    bool soundEffects = false;
    bool taskbarProgress = true;
    bool showFocusBoxes = false;
    // The library view draws through the graphics card. Off draws in software, which avoids the
    // driver's memory and threads; Compact and the mini player always draw in software.
    bool gpuDrawing = false;
    // Lightweight mode (app_lightweight.cpp): cordinal keeps playing with its window put away.
    bool lightweight = false;
    int lightweightShows = 0;      // LightweightShows: what stays on screen
    bool lightweightTrim = true;   // give unused memory back to Windows (app_memory.cpp), in every mode
    bool lightweightPause = true;  // pause background library work (ReplayGain sweep, waveforms)
    int lightweightNumpad = 1;     // LightweightNumpad: the numpad as a remote
    // Converting to .cord: verified originals go to the Recycle Bin, or are kept and, unless shown,
    // left out of the library; conversions stay undoable for kConvertMemoryDays[convertMemory].
    bool convertRecycle = true, convertShowOriginals = false;
    uint8_t convertMemory = 3;
    float ripOffset = 0;  // the CD drive's read offset in samples (Preferences > Conversion)
    ViewSize size = ViewSize::Normal;
    ViewSize defaultSize = ViewSize::Normal;
    bool defaultMiniPlayer = false;
    PreferenceSaving preferenceSaving = PreferenceSaving::Ask;
    bool preferenceSavingChosen = false;
    ThemeMode defaultTheme = ThemeMode::Light;
    LibraryMode defaultLibraryMode = LibraryMode::Albums;
    bool defaultBrowserVisible = true;
    MainLayout defaultLayout;
    RECT stripRect{};  // the spotlight's and big mode's playback strip, when shown
    MainLayout layout;
    bool layoutBar = false;        // the live Layout Top Bar (app_custom.cpp)
    bool quickBar = false;         // optional customizable Quick Top Bar (app_custom.cpp)
    std::string quickBarItems;     // UTF-8 comma-separated widget/command tokens; empty uses default
    RECT sideSplitRect{};          // draggable divider between library and side panels
    bool sideSplitting = false;
    ui::AlbumSort albumSort = ui::AlbumSort::Artist;
    uint32_t albumSortSeed = 1;
    bool quickFilters = false;     // optional one-click quick filter pills row in Library
    int activeQuickFilter = 0;     // index into ui::kQuickFilters
    bool showLibraryPlaylists = false;  // opt-in horizontal playlists strip inside Library in normal themes
    bool sideVerticalWave = false; // side-docked player runs the waveform vertically down the column
    bool sideDetails = true;       // horizontal side-docked player shows format / mix / chapters / up next
    bool primaryPlay = true;       // highlight Play/Pause as a filled accent circle in larger views
    bool calmMood = true;          // Mood column draws a slimmer softened ribbon until hovered or playing
    bool titleSpill = true;        // let long titles spill across empty adjacent text columns
    bool favGutter = true;         // draw favorite hearts in column 0's gutter instead of inline in Title
    bool mixInfo = true;           // show MIX badge & info in list, side column details, and the status bar
    RECT gripRect{};               // the normal window's player handle: drag to dock, click for the layout menu
    std::vector<RECT> dividers;    // lines between the docked player and the rest, painted by the window
    RECT playerRect{};             // the docked player's column or band, on its own background
    double playerHue = -1;         // the hue the player's background is washed with (CoverHue), or -1
    Rgb playerSurface = 0;         // that background (PlayerSurface), and its brush
    HBRUSH playerBrush = nullptr;
    bool stripHover = false;  // its buttons, times and volume are showing
    WINDOWPLACEMENT fullPlacement{};  // where the full-size window goes back to
    HWND pointsChip = nullptr;
    int loops = 2;  // game-music loop points: passes through the loop (0 = ignore loop points)  // rank, level and points in the now-playing strip (app_points.cpp)
    // The section of the playing track that loops (app_region.cpp): seconds into the track, and
    // whether playback wraps at region.end. Only one section per track is kept.
    double regionStart = 0, regionEnd = 0;
    bool regionOn = false;
    int volumePercent = 80, lastAudibleVolume = 80, consecutiveErrors = 0;
    // Playback > Preferences: the slider's curve (VolumeCurveGain), whether cordinal scales the
    // samples at all (off leaves the level to the system), and the crossfade between tracks that
    // follow on their own (kCrossfadeSeconds index), kept gapless within an album unless asked.
    int volumeCurve = 0, crossfade = 0;
    bool softwareVolume = true, crossfadeAlbums = false;
    bool followUps = true;      // Always play after: a track's chosen follow-up plays before the queue
    std::vector<TrackId> history;
    std::vector<uint32_t> shuffleQueue;  // playlist positions; duplicate tracks remain distinct
    std::deque<TrackId> queue;  // "Play next" / "Add to queue": played before the playlist continues
    // Separate queue space for the Spotify theme vs normal themes (Light, Dark, etc.) so switching
    // themes while a song plays never mixes or clobbers the other theme's queue.
    bool spotifyQueueActive = false;
    std::deque<TrackId> altQueue;
    size_t altQueuePicks = 0;
    // Choose by taste's picks are the queue's last `queuePicks` entries, after what you queued
    // yourself; they were drawn from playlist `picksPl` by track shuffle (1) or Keep playing like
    // this (2) in `picksMode` (app_playback.cpp, EnsureTastePicks).
    size_t queuePicks = 0;
    int picksPl = -1, picksMode = 0;
    LibraryMode libMode = LibraryMode::Albums;
    bool browserVisible = true, browserUpdating = false, splitting = false;
    int browserHeight = 150;  // at 96 DPI
    int coverSize = 160;      // the LibView covers' tile, at 96 DPI (Ctrl+wheel, Preferences)
    int coverGap = 16;        // the least space between covers in the grid, at 96 DPI (Preferences)
    // The approved startup defaults for the two sizes; a session change is offered by the review.
    int defaultCoverSize = 160, defaultBrowserHeight = 150;
    BrowserPane panes[3];
    HWND viewButtons[kViewButtons] = {};
    HWND libView = nullptr;  // the Albums / Albums & Tracks / Artists canvas
    RECT splitRect{};        // the drag bar under the browser
    FolderScanner scanner;
    std::vector<std::wstring> libraryFolders;
    // Folders imported into the library that no library folder watches; Watch imported folders adds them.
    std::vector<std::wstring> importedFolders;
    bool inboxEnabled = false;
    int scanPending = 0;  // results still arriving from the first scan
    uint32_t viewRevision = 0;  // library revision the visible view was built from
    ULONGLONG viewBuilt = 0;
    TrackId statTrack = UINT32_MAX;  // play statistics: the track being listened to
    double listened = 0, lastPos = 0;
    int shufflePl = -1;
    bool shuffleStarted = false;  // shuffleQueue holds the rest of a pass (empty = the pass is over)
    unsigned long long shuffleToken = 0;  // a repeated NeedNext must not consume the new pass's last track
    std::mt19937 rng{std::random_device{}()};

    EqSettings eq;
    EqSettings globalEq;  // unassigned outputs use this curve; remembered device curves stay separate
    std::vector<SavedEqPreset> customEqPresets;
    std::wstring eqOutputId;
    bool rememberOutputEq = false;
    HeadsetController headsets;
    HeadsetInfo headset;
    ReplayGainMode rgMode = ReplayGainMode::Album;
    bool rgOn = true;        // ReplayGain (see RgGainFor in app_workers.cpp)
    bool rgAutoScan = true;  // measure tracks without ReplayGain in the background
    bool musicBrainzLookup = false;  // optional background album-edition lookup (MusicBrainz)
    bool steamSoundEffects = false;  // Add Steam soundtracks also takes games' sound-effect folders
    bool askRemoveUninstalledGames = true;  // offer to remove an uninstalled Steam game's library folder
    bool pongCollision = false;             // Circle Pong: paddles collide and push each other along the circle
    float rgPreamp = 0, rgPreampNoInfo = 0;
    float rgHeadphoneHeadroom = 0;  // explicit per-output reserve for EQ performed inside a headset
    float rgKeep = 0.4f;  // the share of a loud album's cut that is skipped, so loud songs stay louder
    bool rgEstimate = true;  // unmeasured tracks get a quick estimate from their first seconds
    // Effects after the EQ. Speed and tempo are kept in [Player] as they change; the rest are saved.
    ReverbSettings reverb;
    BitcrushSettings bitcrush;
    double speed = 1, tempo = 1, tuningHz = kTuningDefault;
    bool loudnessComp = false, nightMode = false;

    ArtImage art;
    ArtImage disc;  // the playing album's disc art, with alpha (discart.h); usually empty
    // `art` as a JPEG for the media flyout, a few tens of KB. The flyout keeps whatever it is given
    // while the track plays, and the cover file itself can be megabytes.
    std::string artJpeg;
    TrackId artFor = kNone;
    uint64_t artGeneration = 0;
    std::thread artWorker;
    std::mutex artMx;
    std::condition_variable artCv;
    ArtRequest artRequest;
    bool artQuit = false, artReady = false, artOutstanding = false;

    std::thread importWorker;
    std::mutex importMx;
    std::condition_variable importCv;
    std::deque<ImportRequest> importQueue;
    std::atomic<bool> importCancel{false}, importRunning{false};
    std::atomic<uint64_t> importTarget{0};
    bool importQuit = false;
    size_t importOutstanding = 0;

    std::wstring fmtWindow, fmtStatus, fmtTitle, fmtSub;
    std::wstring message, statusParts[3];
    // The middle status part's clickable items: ReplayGain, equalizer and output (none while busy).
    std::vector<std::wstring> statusItems;
    RECT statusItemRects[3]{};
    ULONGLONG messageUntil = 0;
    bool statsDirty = true, dirty = false;
    int ticksSinceSave = 0;
    std::wstring dataDir, iniPath, libraryPath;
    bool safeMode = false;  // started with --safe / --safe-mode or Shift held

    std::thread tagWorker;
    std::mutex tagMx;
    std::condition_variable tagCv;
    std::deque<TrackId> tagQueue;  // compact IDs; paths are captured only for the next batch
    std::vector<TrackPath> tagBatch;
    bool tagBatchInFlight = false;
    bool tagQuit = false;
    TrackIdSet tagPending;   // queued or being read; a first import puts the whole library here
    TrackIdSet tagReading;  // the batch the tag worker has now (UI thread)
    std::vector<TrackId> tagAgain;  // coalesced rereads of changed files in that batch (at most 64)
    bool busyTimer = false;      // kBusyTimer is running
    std::vector<int> busyRows;   // list rows painted with a spinner on the last busy tick

    std::thread rgWorker;
    std::atomic<bool> rgCancel{false}, rgRunning{false};
    std::atomic<int> rgDone{0}, rgTotal{0};
    ULONGLONG rgStart = 0;      // GetTickCount64 when the scan started, for the time left
    std::atomic<std::shared_ptr<Decoder>> rgDecoder;
    std::atomic<TrackId> rgCurrent{kNone};  // the track the ReplayGain worker is measuring
    bool rgAuto = false;            // the running scan is the background measurer (not a manual scan)
    unsigned rgGen = 0;             // the running scan's generation; older runs' final messages are stale
    size_t rgOk = 0, rgFailed = 0;  // the running scan's results so far
    ULONGLONG rgNextAuto = 0;       // the background sweep's next look at the library (0 = not yet)
    uint32_t rgAlbumsRevision = 0;  // library revision whose album gains were last worked out
    TrackIdSet rgRunIds;            // the running scan's tracks
};
extern App g;

struct TagResult {
    TrackId id;
    TagData tags;
    std::string lyrics;
    bool success = false;
    std::wstring path;  // reject a stale read if a track was moved while the batch ran
    uint64_t fileSize = 0, fileTime = 0;
    bool haveStats = false;
};

// A ReplayGain worker's message: some tracks' results; the run's last one is marked final.
struct RgBatch {
    unsigned generation;
    bool background, final;
    std::vector<RgResult> results;
};

// Scales a 96-DPI ("dip") measurement to the window's current DPI; every layout
// constant in the UI code is expressed at 96 DPI and run through this.
inline int S(int px) { return MulDiv(px, (int)g.dpi, 96); }
// The active playlist, and the active theme palette. Both are always valid once the
// window exists; the UI thread owns both.
inline Playlist& Active() { return g.playlists[g.active]; }
inline const Palette& P() { return *g.pal; }

// Colors for the current theme. Everything comes from the active Palette (theme_palette.cpp),
// in light and dark mode alike, so no control can drift out of the active theme.
inline COLORREF WindowBg() { return Ref(P().bg); }
inline COLORREF TextColor() { return Ref(P().text); }
inline COLORREF SubColor() { return Ref(P().sub); }
inline COLORREF SurfaceColor() { return Ref(P().surface); }
// The docked player's own background in the normal window (RefreshPlayerTint), else the surface.
inline COLORREF PlayerColor() { return g.size == ViewSize::Normal ? Ref(g.playerSurface) : SurfaceColor(); }
inline HBRUSH PlayerBrush() { return g.size == ViewSize::Normal && g.playerBrush ? g.playerBrush : g.surfaceBrush; }

struct Region {
    double start = 0, end = 0;
    bool on = false;
};

enum : int { kPanelLibrary, kPanelNowPlaying, kPanelUpNext, kPanelCount };
extern HWND g_hotButton;

}  // namespace app
