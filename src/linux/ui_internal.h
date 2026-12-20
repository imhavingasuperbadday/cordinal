// The Linux front end's window, split by responsibility: the state, types and declarations that
// used to share one translation unit. The public surface stays in ui.h; this header is private to
// the UI implementation files, including panels.cpp and panel_*.cpp.
#pragma once

#include "ui.h"

#include "app.h"
#include "atmosphere.h"
#include "search_query.h"
#include "status_line.h"
#include "archive.h"
#include "column_layout.h"
#include "cue.h"
#include "draw.h"
#include "libview.h"
#include "panels.h"
#include "peaks.h"
#include "points.h"
#include "qr.h"
#include "radio_ui.h"
#include "steam.h"
#include "text.h"
#include "titleformat.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cwctype>
#include <deque>
#include <functional>
#include <map>
#include <numeric>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace lx {

using ui::kColumns;

// Menu geometry and the playback-speed steps, shared by the menu bar, its popups and the actions.
inline constexpr float kItemH = ui::kRow + 3, kSeparatorH = 8, kMenuPad = 4, kLabelX = 37, kShortcutRight = 25;
inline constexpr double kSpeeds[] = {0.5, 0.75, 0.9, 1.0, 1.1, 1.25, 1.5, 2.0};
inline constexpr double kTempos[] = {0.75, 0.9, 1.0, 1.1, 1.25, 1.5, 1.75, 2.0};
inline constexpr double kTunings[] = {415.0, 432.0, 440.0, 442.0, 444.0, 452.0};

// --- geometry ------------------------------------------------------------------------------------
// The window's parts, from DoLayout. The names follow ui::kLayout.
struct Layout {
    Rect player, colBody, upNext, menuBar, layoutBar, quickBar, grip, buttons[6], elapsed, seek, remaining, speaker, volume, cover, title, subtitle, chip, lyrics;
    Rect folderPane;
    std::vector<int> folderRows;
    int folderScroll = 0;
    uint64_t expandedFolder = 0;
    Rect tabs, onlineTab, shelfTab, radioTab, search, viewRow, filterRow, libPlaylists, browser, splitter, sideSplit, list, header, rows, scrollbar, online, status, visuals[2];
    Rect radioSaved, radioDiscover, radioGenre, radioCountry, radioState, radioSearch, radioGrid;
    std::vector<Rect> tabRects, barItems;
    std::vector<int> tabSlots;  // the playlist each of tabRects shows (TabSlots): auto-playlists can share one
    Rect views[kViewButtons];
    float rowH = 0;
};
extern Layout L;
enum Button { kBtnPrev, kBtnPlay, kBtnNext, kBtnShuffle, kBtnRepeat, kBtnResume };

// What the mouse is doing.
enum class Drag { None, Seek, Volume, Dock, Scroll, ColumnEdge, ColumnPress, ColumnMove, Tracks, Splitter, SideSplit };
extern uint64_t g_lastInput;
extern Drag g_drag;
extern int g_dragColumn;
extern float g_dragStart, g_dragStartValue;
extern double g_seekPreview;
extern float g_mouseX, g_mouseY;
extern uint64_t g_lastClick;
extern int g_lastClickLine;
extern bool g_altAlone;
extern float g_muteVolume;
extern TrackId g_sectionMenuTrack;
extern double g_sectionMenuPos;
// An input method's composing text in the focused field (UTF-8), with its cursor's byte range
// (ui_input.cpp's TextEditing sets it; drawing shows it inline until the text commits).
extern std::string g_preedit;
extern int g_preeditCursor, g_preeditLen;
// The marks of the focused one-line field whose drawn text `shown` (UTF-8, drawn at tx, ty) holds
// the input method's composition (g_preedit) at byte offset `caret`, the field's own caret: the
// composition underlined, the caret at the composition's cursor (blinking only when there is no
// composition), kept within minX..maxX, and the input method told where it is for its candidates.
// Returns the caret's x.
float DrawComposition(const std::string& shown, size_t caret, float tx, float ty, float minX, float maxX, uint32_t underline,
                      uint32_t caretColor);
struct TrackDrag {
    bool pending = false, collapseOnClick = false;
    float x = 0, y = 0;
    int clicked = -1, target = -1;
    uint64_t playlist = 0;
    std::vector<size_t> sources;
    std::vector<TrackId> snapshot, ids;
};
extern TrackDrag g_trackDrag;

// --- album groups --------------------------------------------------------------------------------
// Consecutive tracks of one album (two or more) under a two-row header, as on Windows
// (app_groups.cpp). A display line is a track row (`row` >= 0) or a header's half (`row` < 0).
struct Group {
    int first = 0, count = 0;
    StringPool::Handle album = 0, artist = 0, date = 0;
    double seconds = 0;
    uint64_t collapseKey = 0;
    uint16_t discCount = 1;
    bool multiDisc = false;
    bool collapsed = false;
};
struct Line {
    int row, group, part;
    int runStart = 0, runCount = 0;  // folder album header/item run inside its folder (app_tabs.cpp)
};
extern std::vector<Group> g_groups;
extern std::vector<Line> g_lines;
extern std::vector<int> g_lineOfRow;

// Expanded folder rows in the list (app_tabs.cpp): selected occurrences, keyboard/context actions and
// drag-and-drop between folders or back to the Library.
extern uint64_t folderSelIdentity;
extern std::unordered_set<int> folderSel;
extern int folderAnchor;
struct FolderDragState {
    bool pending = false, dragging = false;
    uint64_t identity = 0;
    int pressIndex = -1;
    float x = 0, y = 0;
    bool wasSelected = false, album = false, simpleClick = false;
    std::vector<int> indices;
    int dropFolder = -1;     // another folder receiving the dragged items
    int reorderFolder = -1;  // source folder while reordering inside it
    int reorderPos = -1;
    int dropLine = -1;
    bool dropAfter = false;
    bool dropLibrary = false;
};
extern FolderDragState g_folderDrag;

// Album covers (the list's album headers and the views), by the album, its first track's folder and
// the size asked for. The views can ask for thousands, so the least recently drawn are let go past
// kThumbsKept.
struct Thumb {
    SDL_Texture* texture = nullptr;
    bool done = false;
    uint64_t used = 0;  // the frame it was last drawn in
    size_t bytes = 0;   // the texture's pixels, counted toward the frame-end byte budget
    double hue = -1;    // the cover's hue (CoverHue), which an open album's panel is washed with
};
inline constexpr size_t kThumbsKept = 600;
extern uint64_t g_frame;
// What the last whole frame drew that the clock moves (RenderClock): the playing row's underline,
// and whether anything outside the status bar showed the playing time (a title-format field).
struct PlayingStrip {
    bool valid = false;
    Rect row{};            // the playing row
    SDL_Rect clip{};       // the list's clip while it was drawn
    int drawn = 0;         // the underline's width in pixels
};
extern PlayingStrip g_playingStrip;
extern bool g_noteTimeFields, g_timeFieldShown;
extern std::unordered_map<uint64_t, Thumb> g_thumbs;
extern size_t g_thumbBytes;  // the sum of every Thumb::bytes
extern std::unordered_map<TrackId, uint64_t> g_thumbFor;  // requests in flight
extern int g_thumbsPending;

// Popup menus: the menu bar's, the list's and the header's. A stack: [0] is the menu, and each
// open submenu follows it.
enum Action {
    kNoAction,
    kAddFiles, kAddFolder, kOpenPlaylistFile, kSavePlaylistFile, kExit,
    kBackup, kRestore, kStatistics, kExportCollection, kImportCollection, kCancelCollection,
    kSelectAll, kRemove, kKeepSelected, kClear, kReloadTags, kRemoveDuplicates, kRemoveDead, kCancelDead, kFind,
    kPlayPause, kStopAction, kMute, kPrevAction, kNextAction, kShuffleAction, kShuffleAlbumsAction, kRadio, kKeepDiscovery, kRepeatSet, kStopAfter, kSpots, kPlayHistory, kSpeed, kTempo, kTuning, kReverb, kReverbMix, kNightMode, kBitcrush, kHeadphones, kShared, kExclusive,
    kNewFolder, kFillFolder, kFillPl, kPinFolder, kDeleteFolder, kFolderColor, kNewPl, kRenamePl, kClosePl, kDuplicatePl, kReopenPl, kMovePlLeft, kMovePlRight, kNextPl, kPrevPl, kReveal,
    kFolders, kRelocateFolder, kRescan, kAcceptInbox, kAcceptAllInbox, kExcludeLibrary, kDuplicateAudio, kLintLibrary,
    kSteam, kCancelSteam, kWebServer, kConvert, kConvertUndo, kCancelConvert, kOrganize, kOrganizeUndo, kWebFetch, kCopyTo, kCancelCopy, kSendPhone, kCancelSendPhone,
    kIpodSync, kCancelIpodSync,
    kTheme, kOpenRadio, kOpenOnline, kGroupAlbums, kAlwaysOnTop, kStartOnLogin, kNameThatTrack, kWhichCameFirst, kCirclePong, kPoints, kReview, kLeanBack, kPalette, kLyrics, kLayout, kViewSize, kBigPanel, kBigReset, kMini, kLightweight, kPickSong, kVolumeUp, kVolumeDown, kSeekBack, kSeekForward, kKeyboard, kPacks, kPackPlaylist, kHelpers, kHelperTool, kHelperCancel,
    kAbout, kDataCaches,
    kPlay, kPlayNext, kAddToQueue, kClearQueue, kAddToNowPlaying, kAddToPlaylist, kRemoveFromNowPlaying, kOpenFolder, kColumnToggle, kPackColumnSet,
    kFolderItemUp, kFolderItemDown, kFolderRemove,
    kSectionPlay, kSectionLoop, kSectionStart, kSectionEnd, kSectionClear,
    kRating, kFavorite, kEditTags, kUndoTags, kUndo, kRedo, kEqualizer, kPreferences, kListenBrainz, kRgEnable, kRgScanSel, kRgScanPl, kRgCancel, kRgClear, kRgWrite, kWriteStatistics,
    kReleaseRadar,
    kNewAuto, kEditAuto, kMix, kChoice, kGroupEditions, kPreferredEdition, kRemoveEdition, kSplitEditions,
    kAlbumEditions, kEditionVersions, kRgScanAll, kFindCover, kFetchCovers, kCancelFetchCovers, kRecentAdditions,
    kSaveLyricsTags, kSaveLyricsLrc, kCopyLyricsLine, kCopyLyricsAll, kLyricsExpand, kLyricsEarlier, kLyricsLater, kLyricsResetOffset,
    kArtistInfo, kRestoreCover,
    kCoverFile, kCoverPaste, kEditAlbumTags, kMissingInfo, kQueuePanel, kQueueEdit, kMakeAlbum, kTagAlbum, kTopBar,
    // The Layout menu (panel_setup.cpp RunLayoutAction): arg is the preset, saved slot, dock, size or row.
    kLayoutPreset, kLayoutBlank, kLayoutSave, kLayoutSaved, kLayoutForget, kLayoutDock, kLayoutWave, kLayoutWaveRow, kLayoutSideVertical,
    kLayoutPart, kLayoutBar, kQuickBarToggle, kQuickBarEdit, kQuickBarWidget, kQuickBarTokenOp, kLayoutKeepDefault,
    kAccentPreset, kResetCustomTheme, kAlbumSort, kQuickFilterToggle, kQuickFilterPick, kQueueSavePlaylist,
    kPlayingShowArtist, kPlayingShowAlbum, kColumnBrowser, kRipCd, kCancelRip, kOnlineAction, kSyncFolder,
    kFollowUp, kFollowUpClear,
    kParseTags, kPasteChapters, kClearChapters, kChapterPrev, kChapterNext, kHideEmptyColumns, kFindChapters,
    kOpenShelf, kShelfToTray, kShelfShow, kShelfClear, kShelfAssign,
    kCardinalGrove,
};
extern std::function<void(int)> g_choicePick;  // the choice a panel's OpenChoice menu is for
struct MenuItem {
    std::string label, shortcut;
    int action = kNoAction, arg = 0, folder = -1;
    bool checked = false, radio = false, enabled = true, separator = false;
    std::vector<MenuItem> sub;
};
struct Popup {
    float x = 0, y = 0, w = 0, h = 0;
    std::vector<MenuItem> items;
    int hover = -1;
};
extern std::vector<Popup> g_popups;
extern int g_barOpen;  // the menu bar's open menu, or -1

struct ClosedPlaylist { Playlist playlist; int index; };
extern std::deque<ClosedPlaylist> g_closedPlaylists;
extern int g_renameIndex;
extern std::wstring g_renameText;
extern bool g_renameSelected;
extern size_t g_renameCaret;
extern uint64_t g_nextPlaylistIdentity;

struct PlaylistFile {
    bool save = false, ok = false, failed = false, addToExisting = false, checkDead = false;
    bool findSteam = false, cancelled = false;
    bool steamSoundEffects = false;  // copied from the setting on the UI thread for the worker
    std::wstring path;
    std::vector<M3UExportEntry> entries;
    std::vector<std::wstring> paths;
    std::vector<std::wstring> inputs;
    std::vector<std::wstring> watchedFolders;
    std::vector<SteamSong> steamSongs;
    SteamImport steam;
    std::vector<TrackId> snapshot;
    std::vector<TrackId> undoBefore;  // an import's target before its first batch, for Undo
    std::vector<std::pair<TrackId, std::wstring>> checkedPaths, missing;
    size_t done = 0;
    size_t added = 0, failedInputs = 0;
    uint64_t target = 0;
};
extern std::thread g_playlistFileWorker;
extern std::thread g_steamOfferWorker;
extern bool g_playlistFileBusy, g_playlistFileStopping;
extern bool g_checkingDead, g_checkingSteam;
extern std::atomic<bool> g_playlistFileCancel;
extern std::atomic<bool> g_steamOfferCancel;
extern std::unique_ptr<PlaylistFile> g_playlistImport;

// The library folders dialog.
struct Folders {
    bool open = false;
    Rect panel, add, music, done;
    std::vector<Rect> remove;
};
extern Folders g_folders;
struct ExcludeConfirm {
    bool open = false;
    std::vector<TrackId> ids;
    Rect panel, confirm, cancel;
};
extern ExcludeConfirm g_exclude;
// Library > Remove recent additions: the tracks added in the last 24 hours, newest first, with a
// checkbox each (as the Windows window). Checked tracks go through the exclude confirmation.
struct RecentPanel {
    bool open = false;
    std::vector<TrackId> ids;
    std::vector<char> checked;
    int scroll = 0, visible = 1;
    Rect panel, all, remove, close;
    std::vector<Rect> rows;  // the visible rows, from scroll
};
extern RecentPanel g_recent;
void OpenRecentAdditions();
void RefreshRecentAdditions();
void DrawRecentAdditions(const Palette& p);
bool RecentAdditionsClick(float x, float y);
void RecentAdditionsWheel(float dy);
extern bool g_aboutOpen;
extern bool g_dataCachesOpen;
extern bool g_relocateOpen;
void OpenDataCaches();
void DrawDataCaches(const Palette& p);
void DataCachesClick(float x, float y);
void OpenRelocateFolder();
void DrawRelocateDialog(const Palette& p);
void RelocateClick(float x, float y);
void OnRelocateFolderChosen(std::wstring* chosen);
// The Web server window (File > Web server): its controls are 0 the port, 1 Start/Stop, 2 Start with cordinal,
// 3 Pair device, 4 Remove all, 5 Close, 6 Open web player, 7 Copy phone address, 8 Copy code, 9 Listen away
// from home, 10 Check again, 11 Copy internet address, 12 the fixed code and 13 Use this code.
inline constexpr int kWebControls = 15;
struct WebPanel {
    bool open = false;
    std::string port, fixed;
    int focus = 1, scroll = 0;
    Rect panel, controls[kWebControls];
    std::vector<std::pair<Rect, std::string>> addresses, devices;
    std::string qrText;  // what `qr` encodes
    qr::Code qr;
};
extern WebPanel g_web;

// The seek bar's waveform (app_waveform.cpp): the playing track's peaks, computed in the background
// the first time it plays and cached; its columns fill as the worker decodes an uncached track.
struct Wave {
    TrackId track = kNone;  // the track `peaks` belongs to (or is being computed for)
    bool ready = false;
    uint32_t request = 0;   // the background request `track` waits on (0 = none)
    Peaks peaks{};
};
extern Wave g_wave;

extern SDL_Texture* g_cover;
extern SDL_Texture* g_disc;
extern TrackId g_coverFor, g_coverWanted;
extern double g_coverHue;
// While `shown`'s cover decodes, keep drawing the previous texture instead of blanking the pane.
inline bool CoverVisibleFor(TrackId shown) {
    return shown != kNone && g_cover && (g_coverFor == shown || g_coverWanted == shown);
}
extern atmosphere::ArtProfile g_artProfile;
const atmosphere::TrackFeel& CurrentTrackFeel();
const atmosphere::TrackFeel& TargetTrackFeel();
bool FeelAnimating();
void ReleaseCoverAura();
// g_cover's pixels as 0xAARRGGBB words, g_coverWidth by g_coverHeight (nullptr without a cover),
// read by the change to the next cover (cover_fade.h), which DrawCoverFade in ui_draw.cpp runs as
// Windows' app_art.cpp does. The texture is their only copy.
const uint32_t* CoverPixels();
extern int g_coverWidth, g_coverHeight;
bool CoverFading();       // a change is waiting for the next cover or running: frames keep coming
void ReleaseCoverFade();  // drops the change and its texture, as the renderer goes
void ReleaseIdleCoverFade();  // a trim: the texture kept for the next change, unless one runs
extern uint32_t g_lastRebuild;
extern size_t g_sourceCount;  // active tab's tracks before the search
extern std::vector<SearchSuggestion> g_searchSuggest;
extern int g_searchSuggestSel;
void UpdateLinuxSearchSuggest();
void SaveLinuxSearchAsAutoPlaylist();
extern std::unordered_map<uint64_t, std::string> g_cells;  // formatted cells by track and column
extern uint32_t g_cellsRevision;
extern AudioVisuals g_visuals;
extern uint64_t g_visualAt;

// The About box's cardinal, drawn lazily at the size its panel gives it.
struct AboutBox {
    Rect icon;
    SDL_Texture* texture = nullptr;
    int textureSize = 0;
};
extern AboutBox g_about;
// Radio station icons by URL, kept for the life of the window.
extern std::map<std::pair<std::string, int>, SDL_Texture*> g_radioArt;

// The transport glyphs Windows draws from Segoe MDL2 Assets (and the speaker, from Segoe UI Symbol),
// as Fluent UI System Icons at the Windows glyph size, centred in `r`.
enum class Icon { Prev, Play, Pause, Next, Shuffle, Repeat, RepeatOne, Resume, Speaker, Mute };

MenuItem Item(std::string label, int action, std::string shortcut = {}, bool checked = false, bool enabled = true);
MenuItem Separator();
MenuItem Radio(std::string label, int action, int arg, bool on, std::string shortcut = {});
MenuItem Submenu(std::string label, std::vector<MenuItem> items);
std::vector<MenuItem> RateItems(const double* rates, size_t count, double selected, int action);
void Circle(float cx, float cy, float r, uint32_t rgb);
std::vector<SDL_FPoint> RoundPath(const Rect& r, float rad);
void FillRound(const Rect& r, float rad, uint32_t rgb, float alpha = 1);
void FrameRound(const Rect& r, float rad, uint32_t rgb);
std::string Plain(const wchar_t* label);
void DrawIcon(Icon icon, const Rect& r, uint32_t rgb);
Playlist& Active();
int NowPlayingIndex();
// Now Playing index of the track that is playing. A queued track's queuePos stays on the slot
// playback continues from, so this finds the track itself when that slot is a different song.
int HeardIndex();
FieldLookup Lookup(TrackId id, bool withPlayback);
const std::string& Cell(TrackId id, int column);
int CompareNatural(const std::wstring& a, const std::wstring& b);
int CompareText(std::wstring_view a, std::wstring_view b);
bool LibraryLess(TrackId x, TrackId y);
std::vector<TrackId> PlaylistTracks(const Playlist& pl);
void SortPlaylistTracks(std::vector<TrackId>& tracks, const Playlist& pl);
bool SortKeepsAlbums(int column);
void BuildLines();
Rect GroupToggleRect(float top);
Rect GroupCoverRect(float top);
void ToggleGroupCollapse(int group);
// A pack's group headers (groups.ini), as on Windows; the foobar2000 theme keeps its own.
const PackGroups* GroupLook();
// One of a pack's header lines over the group's first track, with %group_tracks% and %group_length%.
std::wstring GroupHeaderText(const std::wstring& format, const Group& gr);
bool GroupHidesCell(const Line& line, int column);
float ColumnWidth(int column);
std::vector<ui::ColumnSpec> ColumnSpecs();
int ColumnStretch();
const std::vector<int>& ColumnWidths();
float CellTextWidth(const Line& line, size_t index, float width);
std::string TabName(size_t i);
// Now Playing lists only the playing song's album (Preferences > View): the track it is narrowed to,
// or kNone; FollowNowPlayingAlbum, run before each frame, rebuilds the rows once that changes.
TrackId NowPlayingAlbumTrack();
void FollowNowPlayingAlbum();
// The tabs as playlists (TabSlots, as on Windows): the auto-playlists share one tab that shows the
// one last opened, and clicking it again opens a menu of all of them.
extern uint64_t g_autoTabShown;
std::vector<int> CurrentTabSlots();
int TabOfPlaylistIndex(int index);  // in L.tabSlots; -1 for none
bool IsAutoTab(int tab);
std::string TabLabel(size_t tab);  // the playlist's TabName, with a ▾ on the shared auto-playlist tab
void OpenAutoTabMenu(int tab);
void DoLayout();
// The Spotify-style shell (spotify_ui.cpp): layout, chrome drawing and its own controls.
bool SpotifyMode();
void SpotifyLayout(float width, float height);
void SpotifyDrawBackdrop(const Palette& palette);
void SpotifyDrawChrome(const Palette& palette);
bool SpotifyMouseDown(float x, float y, int button, int clicks);
bool SpotifyWheel(float x, float y, float delta);
bool SpotifyKey(const SDL_KeyboardEvent& event);
float ContentHeight();
float MaxScroll();
void ClampScroll();
void EnsureVisible(int row);
int LineAt(float y);
std::vector<TrackId> SelectedTracks();
void AcceptInbox(const std::vector<TrackId>& ids);
void SetRating(const std::vector<TrackId>& ids, uint8_t rating);
// The heart beside a track: all of `ids` become favorites, or stop being them when every one is.
void ToggleFavorites(const std::vector<TrackId>& ids);
bool JumpChapter(int delta);
bool PasteChaptersFromClipboard(TrackId id);
void ClearUserChapters(TrackId id);
bool HasUserChapters(TrackId id);
void HideEmptyColumns();
// Always play after, as on Windows (app_playlists.cpp): the row menu's items, and their command (clear:
// drop the one selected track's follow-up, else pair or unpair the selection).
void AppendFollowUpItems(std::vector<MenuItem>& items, const std::vector<TrackId>& selected);
void ApplyFollowUp(bool clear);
void ExcludeFromLibrary(const std::vector<TrackId>& ids);
void ConfirmExclude(bool confirm);
std::vector<MenuItem> ReplayGainMenu();
std::vector<MenuItem> PlaylistDestinations();
bool CanvasHasFocusedEdition();
std::vector<MenuItem> BarMenu(int m);      // what the bar shows: trimmed when Essentials menus are on
std::vector<MenuItem> FullBarMenu(int m, bool playerMenu = false);  // every command, for the command palette
// The Layout menu's own parts (panel_setup.cpp), which BarMenu puts together with the window's sizes:
// Start from a preset, Start from a blank canvas and Save this layout; then Show, every part's check.
std::vector<MenuItem> LayoutStartItems();
std::vector<MenuItem> LayoutShowItems();
void RunLayoutAction(int action, int arg);  // the kLayout* actions and kColumnBrowser
void DrawLayoutBar(const Palette& p);
bool LayoutBarMouseDown(float x, float y);
void DrawQuickBar(const Palette& p);
bool QuickBarMouseDown(float x, float y, uint8_t button);
std::vector<int> BarMenus();
float PopupItemHeight(const MenuItem& it);
void OpenPopup(float x, float y, std::vector<MenuItem> items, bool submenu = false);
Rect PopupItemRect(const Popup& p, size_t i);
void CloseMenus();
void OpenBarMenu(int index);
void OpenRowMenu(float x, float y);
void OpenCoverMenu(float x, float y, TrackId id);
void OpenFolderHeaderMenu(float x, float y, int folderIdx);
void OpenFolderItemMenu(float x, float y, int folderIdx);
// The queue editor, the Up next panel (queue_ui.cpp).
void DrawUpNext(const Palette& p);
bool LeanLyrics();
bool LeanSide(int action);
void FocusLeanQueue(bool active);
bool QueueFocused();
bool QueueMouseDown(float x, float y, int button, int clicks, SDL_Keymod mod);
bool QueueMouseMove(float x, float y);
bool QueueMouseUp();
bool QueueWheel(float x, float y, float dy);
int QueueDropSlot(float x, float y);
void QueueDropEnd();
bool QueueKey(const SDL_KeyboardEvent& e);
void OpenQueueMenu(float x, float y, TrackId then, bool after = false);
void QueueEdit(int arg);
bool QueueShown();
void ToggleQueue();
void OpenHeaderMenu(float x, float y);
void ShowFolder(TrackId id);
void InsertIntoNowPlaying(const std::vector<TrackId>& ids, bool next);
void AddToPlaylist(int index, const std::vector<TrackId>& ids);
void AddDropped(const std::vector<std::wstring>& files);
void OpenChoice(float x, float y, const std::vector<std::string>& labels, int selected, std::function<void(int)> pick);
size_t RemoveOccurrences(const std::vector<char>& remove, int index = -1, const wchar_t* what = L"remove");
void RemoveFromPlaylist(bool all, bool keepSelected = false);
// Undo / redo of the active playlist's contents; `description` names the step ("Undo remove").
bool CanStepPlaylistEdit(bool redo, std::wstring* description = nullptr, uint64_t* when = nullptr);
void StepPlaylistEdit(bool redo);
// Ctrl+Z: undoes whichever came last, a change to the active playlist or a tag edit.
void UndoLatest();
void RemoveDuplicateTracks();
void CheckDeadItems();
void AddSteamSoundtracks();
std::vector<std::wstring> NewSteamFolders(const std::vector<std::wstring>& folders, const std::atomic<bool>& cancel, const std::vector<std::wstring>* discovered = nullptr, bool soundEffects = false);
void SetTheme(ThemeMode mode);
void RevealPlaying();
void FilesChosen(void* data, const char* const* list, int);
void FolderDialogCallback(void*, const char* const* list, int);
void ChooseFolder();
std::unique_ptr<PlaylistFile> NewPathImport();
void ChooseImportFolder();
void ChooseFiles();
void PlaylistFileChosen(void* data, const char* const* list, int);
void ChoosePlaylistFile(bool save);
void EndRename(bool commit);
void BeginRename(int index);
void NewPlaylist();
void DuplicatePlaylist();
// Playlist > Mixes: the ready-made local mixes (autoplaylist.h MixPreset), seeded from the playing or
// selected track where one is needed; a tab with the same rules comes to the front.
void OpenMix(MixPreset mix);
void ClosePlaylist(int index, bool closeTab = false);
void ReopenPlaylist();
void ReorderPlaylist(int direction);
void ToggleMute();
void RunAction(const MenuItem& item);
void SelectOnly(int row);
void SelectRange(int from, int to);
void MoveFocus(int row, bool extend);
int FolderSelectionIndex();
bool FolderSelectionActive();
void ClearFolderSelection();
void PruneFolderSelection(int folderIdx);
std::vector<int> SortedFolderSelection(int folderIdx);
std::vector<TrackId> FolderSelectedTracks(int folderIdx);
int FolderIndexByIdentity(uint64_t identity);
void RemoveFolderItems(int folderIdx, const std::vector<int>& indices, const wchar_t* label = L"remove");
void MoveFolderBlock(int folderIdx, const std::vector<int>& indices, int targetPos);
bool MoveFolderItemsToFolder(int sourceIdx, const std::vector<int>& indices, int targetIdx);
bool RemoveSelectedFolderItems();
void DrawFoldersDialog(const Palette& p);
void DrawExcludeConfirm(const Palette& p);
bool FoldersClick(float x, float y);
void WebAction(int control);
void DrawPairingCode(const Rect& r, const Palette& p);
void DrawWeb(const Palette& p);
void WebClick(float x, float y);
std::string AboutMemory();
void DrawAbout(const Palette& p);
void AboutClick(float x, float y);
void DrawMenuBar(const Palette& p);
void DrawPopups(const Palette& p);
void DrawBandButton(const Rect& r, Icon icon, const Palette& p, bool active = false, bool enabled = true);
void DrawSlider(const Rect& r, double frac, bool enabled, bool hot, const Palette& p, bool vertical = false,
                double notch = 0, bool wedge = false);
bool PeakSource(TrackId id, std::wstring& path, double& start, double& end);
bool RequestPeaks(TrackId id, Peaks& peaks, uint32_t& request);
bool LiveWaveformShown();
bool LiveFountainShown();
// The whole song's seek bar while Seek bar glow pulses with it: it then animates like the live one.
bool SeekGlowPulsing();
bool DrawWaveform(const Rect& r, double frac, const Palette& p);
void DrawMoodCell(const Rect& cell, TrackId id, const Palette& p, bool active = false, float hoverX = -1);  // the Mood column
void DrawSection(const Rect& r, double duration, const Palette& p);
double TrackDuration();
void DrawBand(const Palette& p);
int PlayingTab();
void DrawTabs(const Palette& p);
int RadioColumns();
float RadioMaxScroll();
Rect RadioCard(int index);
void DrawRadio(const Palette& p);
void DrawVisuals(const Palette& p);
void DrawGroupCover(const Group& gr, const Rect& r, const Palette& p);
void DrawGroupHeader(const Group& gr, int index, float top, float right, const Palette& p);
void SetListAtmospherePointer(float x, float y, bool inside);
void NudgeListAtmosphereScroll(float deltaY);
void DrawList(const Palette& p);
std::wstring StatusMessage();
// The same line as pieces a narrow status bar can shorten (status_line.h).
std::vector<statusline::Piece> StatusPieces();
void DrawStatus(const Palette& p);
int MenuHit(float x, float y, int* popup);
void HoverMenu(int popup, int item);
int BarItemAt(float x, float y);
float Density();
bool SeekVertical();
double SeekValueAt(float x, float y);
std::string SectionTime(double seconds);
void OpenSectionMenu(float x, float y);
void SectionAction(int action);
float VolumeAt(float x);
int ColumnEdgeAt(float x, float y);
int ColumnAt(float x);
int HeaderHotColumn();
float HeaderDropX();
void SortBy(int c);
void ClickGroup(int group, bool add);
int FolderAt(float x, float y);
void PrepareTrackDrag(float x, float y, int clicked, bool collapseOnClick);
int TrackDropTarget(float y);
void MoveDraggedTracks();
void MouseDown(const SDL_MouseButtonEvent& e);
void MouseMove(const SDL_MouseMotionEvent& e);
void MouseUp(const SDL_MouseButtonEvent& e);
void Wheel(const SDL_MouseWheelEvent& e);
void MenuKey(SDL_Keycode key);
void Key(const SDL_KeyboardEvent& e);
void KeyUp(const SDL_KeyboardEvent& e);
void TextInput(const SDL_TextInputEvent& e);
void TextEditing(const SDL_TextEditingEvent& e);
void Draw();
std::vector<PaletteCommand> MenuCommands();
void RunMenuCommand(size_t index);
uint64_t LastInputTicks();
SDL_Texture* MiniCover();
std::wstring FormatForTrack(const std::wstring& pattern, TrackId id, bool withPlayback);
void UpdateWindowTitle();
void MaybeOfferSteamSoundtracks();
void UpdateInboxTab();
void OpenLibraryFolders();
void OpenWebServer();
const Palette& CurrentPalette();
void ApplyTheme();
bool UiAnimating();
void ShowMessage(const std::wstring& text);
bool Confirm(const std::string& question, const char* title);
void OnPlaylistFile(WPARAM kind, LPARAM value);
bool PlaylistImportPending();
void TickPlaylistImport();
void StopPlaylistFiles();
void InvalidateCellCache();
void RebuildRows();
void SetActiveTab(int tab);
void InitUi();
void ShutdownUi();
void OnScaleChanged();
void RefreshTrackArt(TrackId id);
void SetCover(CoverImage* image);
void SetThumb(CoverImage* image);
void OnFileChosen(int purpose, std::wstring* path);
void OnFoldersChosen(std::vector<std::wstring>* folders);
void Render();
void HandleEvent(const SDL_Event& e);
int CheckLayout();
bool UiBusy();
void PrepareWaveform(TrackId id);
void PrefetchWaveform(TrackId id);
void OnPeaksReady(uint32_t request);
int CaptureUi(const std::string& dir);
void DrawAlbumCover(TrackId first, StringPool::Handle album, const std::wstring& title, const Rect& r, const Palette& p);
double AlbumCoverHue(TrackId first, StringPool::Handle album, float width);
void OpenTrackMenu(float x, float y);
void RateTracks(const std::vector<TrackId>& ids, uint8_t rating);


}  // namespace lx
