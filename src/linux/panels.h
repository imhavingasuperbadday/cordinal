// The Linux window's larger dialogs, drawn over it like the folders and web server panels in ui.cpp:
// the equalizer (Playback > Equalizer), the tag editor (Edit > Edit tags), Preferences (File >
// Preferences) and the rest. One is open at a time, and while it is, it takes the mouse and keyboard.
// panels.cpp dispatches to them; each lives in its own panel_*.cpp (panels_internal.h lists them).
#pragma once
#include "app.h"
#include "webfetch.h"

namespace lx {

// One command of the menu bar, for the command palette.
struct PaletteCommand {
    std::string label, path, shortcut;  // the menu path, e.g. "Playback \xE2\x80\xBA Repeat"
    bool enabled = true, checked = false;
    int action = 0;
    bool listed = true;
};
std::vector<PaletteCommand> MenuCommands();  // ui.cpp: every item of the menu bar as it would show now
void RunMenuCommand(size_t index);           // ui.cpp: runs the index-th item of the last MenuCommands()

// What a file chosen in a dialog is for (WM_APP_FILE's wParam).
enum FilePurpose : int {
    kFileCover = 1, kFileAutoEq = 2, kFileOrganizeRoot = 3, kFileCopyDest = 4, kFilePack = 5, kFileHelper = 6,
    kFileCoverPick = 7,  // the cover picker's From file...
    kFileCoverDirect = 8,  // the track menu's Cover > Choose image file...
    kFileAlbumCover = 9,   // the album maker's Choose cover...
    kFileConvertDest = 10,  // the Convert panel's Browse...
    kFileRipDest = 11,      // the Rip CD panel's Browse...
    kFileImportWeb = 12,    // the web save panel's Import file... (a Spotify export or CSV)
    kFileSyncFolder = 13    // Library > Sync with other PCs: the shared folder (sync.cpp)
};

void OpenEqualizer();
void OpenTagEditor(const std::vector<TrackId>& ids);
// Edit > Make album (panel_album.cpp, as app_albummaker.cpp): the tracks given become one album.
void OpenAlbumMaker(const std::vector<TrackId>& ids);
// Edit > Tag album from MusicBrainz (albumtag_ui.cpp, as app_albumtag.cpp): the selection's whole album.
void OpenAlbumTagger(const std::vector<TrackId>& selection);
void OnAlbumTagMessage(LPARAM lp);  // WM_APP_ALBUMTAG
// Library > Find duplicates (duplicates_ui.cpp, as app_duplicates.cpp). DuplicatesMeasured refreshes it
// after a ReplayGain scan; StopDuplicates applies a clean-up still moving files, before the library is saved.
void OpenDuplicates();
void OnDuplicatesMessage();  // WM_APP_DUPLICATES
void DuplicatesMeasured();
void StopDuplicates();
// Library > Lint library (lint_ui.cpp, as app_lint.cpp).
void OpenLint();
void OnLintMessage();  // WM_APP_LINT
void StopLint();
void OpenPreferences();
int CheckPreferences();  // headless control geometry, state and keyboard checks; saves no images
int CheckTagSuggestions();  // headless tag-editor completion check; saves no images
void OpenRules(int playlist);  // -1: a new auto-playlist; else that auto-playlist's rules
void OpenOutputDevice();  // choose the PipeWire sink or network speaker to play on (Preferences > Output)
void OnSpeakersFound(LPARAM lp);  // WM_APP_SPEAKERS: the network speakers a search found
void OpenPoints();  // cordinal points (View > Games and stats, or the chip)
void OpenReview(bool recentTab = false);  // Listening history (Overview + Recent plays)
void LeanTick();
void OpenLeanBack();                      // View > Lean back (Ctrl+Shift+F)
bool LeanBackOpen();
// games.cpp: Name That Track (0) and Which Came First (1), View > Games and stats. The panel is one with two
// tabs; OpenGames shows it on the game asked for.
void OpenGames(int which);
bool GamesOpen();
bool HeadphonesOpen();  // the Headphones page is the open panel
void ShowGame(int which);
void ResetGameRenderer(bool restore);
void ResetPanelRenderer(bool restore);
void CloseGames();  // from ClosePanel: stops the clip, joins the workers and lets the covers go
void DrawGames(const Palette& p, float mouseX, float mouseY);
void GamesMouseDown(float x, float y);
void GamesKey(const SDL_KeyboardEvent& e);
void GamesText(const std::wstring& text);
bool GamesWantsText(float x, float y);
bool GamesAnimating();  // a clip plays, or the next pair is on its way
void OnGameResult(LPARAM lp);  // WM_APP_GAME
void OpenPong();        // View > Games and stats > Circle Pong... (pong_ui.cpp)
bool PongOpen();
bool PongAnimating();
void OpenHelpers();  // View > Helpers
void OpenPacks();    // View > Packs
void OpenLayout();   // Layout > Customize layout
void OpenPalette();  // View > Command palette (Ctrl+Shift+P)
// Playback > Pick up where you left off (history false) or Play history (panel_comeback.cpp).
void OpenComebacks(bool history);
void OpenFormat();       // the title formatting window (Preferences > View)
void OpenListenBrainz();  // the service connections panel (Preferences > Scrobbling)
void OnListenBrainzMessage(WPARAM wp, LPARAM lp);  // WM_APP_LISTENBRAINZ: a token check's answer
// Album editions: the manager and its track-comparison view. Modeless overlays like every panel.
void EditionsOpenManager(uint32_t group);
void EditionsOpenComparison(uint32_t group, TrackId focusTrack);
void OpenAlbumEditions(uint32_t group);
void OpenAlbumEditionComparison(uint32_t group, TrackId focusTrack = kNone);
void DrawEditionsPanel(const Palette& p);
void EditionsMouseDown(float x, float y, int button, int clicks);
void EditionsKey(const SDL_KeyboardEvent& e);
void EditionsText(const std::string& text);
void EditionsWheel(float x, float y, float dy);
bool EditionsWantsText(float x, float y);
void EditionsClose();
void OpenOrganize(std::vector<TrackId> ids);  // the tracks given, or the whole library when there are none
// Library > Copy to folder or device: `playlist` names the playlist the tracks are (its .m3u8, and the
// copies it owns), empty for a selection.
void OpenCopy(const std::vector<TrackId>& ids, const std::wstring& playlist);
// Library > Send to phone... (send_ui.cpp): Quick Drop QR + native LocalSend v2.1.
void OpenSendToPhone(const std::vector<TrackId>& ids);
bool SendToPhoneBusy();
void CancelSendToPhone();
void OnSendToPhoneMessage(WPARAM wp, LPARAM lp);
void StopSendToPhone();
bool PanelReplanPending();  // the organize, copy or convert preview waits to be replanned once typing pauses
// coverfetch_ui.cpp: covers, as app_coverfetch.cpp does on Windows. The picker (Change cover...) and
// the review of Library > Fetch missing covers are panels; the tag editor opens the picker over
// itself and gets the chosen image back. The picker takes a file chosen for it and a dropped file,
// image or address (false when it isn't open to take one); custom covers are restored per track.
void OpenCoverSearch(const std::vector<TrackId>& ids);
void OpenCoverSearchForTags(const std::vector<TrackId>& ids, std::function<void(const std::string&)> pick);
void CoverPanelFile(const std::wstring& path);
bool CoverPanelDrop(const char* data, bool file);
bool HasCustomCover(const std::vector<TrackId>& ids);
void RestoreOriginalCovers(const std::vector<TrackId>& ids);
// Covers without the picker: an image file chosen in a dialog, the clipboard's picture, or an image
// file dropped on the window becomes the cover of the whole album of `ids` (AlbumTracksOf), kept as
// Preferences > Online says. A pasted address still opens the picker to download it. DropCover is
// false when the drop isn't an image for it (the picker is open, or the file isn't JPEG or PNG).
bool IsCoverImageFile(const std::wstring& path);
void ChooseCoverFile(const std::vector<TrackId>& ids);
void CoverFileChosen(const std::wstring& path);  // kFileCoverDirect
void SetCoverFromFile(const std::vector<TrackId>& ids, const std::wstring& file);
bool ClipboardMayHoldCover();
void PasteCover(const std::vector<TrackId>& ids);
bool DropCover(const char* data, float x, float y);
void FetchMissingCovers();
void CancelCoverFetch();
bool CoverFetchBusy();
void OnCoverFetchMessage(WPARAM wp, LPARAM lp);  // WM_APP_COVERFETCH
void StopCoverFetch();
void AutoCoverMaybe();
void ClearAutoCoverMissFor(const std::vector<TrackId>& ids);
void DrawCoverPanel(const Palette& p, float mouseX, float mouseY);
void CoverPanelMouseDown(float x, float y, int button, int clicks);
void CoverPanelKey(const SDL_KeyboardEvent& e);
void CoverPanelText(const char* text);
void CoverPanelWheel(float x, float y, float dy);
bool CoverPanelWantsText(float x, float y);
void CoverPanelClose();               // from ClosePanel: stops the search and lets the images go
void CoverPanelRenderer(bool restore);  // the renderer is being replaced
// panels.cpp: shows the cover panel (over the tag editor when `overTags`), and leaves it, back to
// the tag editor that opened it or closed.
void ShowCoverPanel(bool overTags);
void CoverPanelDone();
// artistinfo_ui.cpp: Artist info (View > Artist info...), a panel like the others; panels.cpp shows it.
void OpenArtistInfo();
void OpenArtistInfoFor(const std::string& artist);
void OnArtistInfoMessage(WPARAM wp, LPARAM lp);  // WM_APP_ARTISTINFO
void StopArtistInfo();
void DrawArtistPanel(const Palette& p);
void ArtistPanelMouseDown(float x, float y, int clicks);
void ArtistPanelKey(const SDL_KeyboardEvent& e);
void ArtistPanelWheel(float x, float y, float dy);
void ArtistPanelClose();
void ShowArtistPanel();  // panels.cpp
// webfetch_ui.cpp: Save music from the web (Library > Save music from the web...), a panel like the
// others; panels.cpp shows it. The engine's callbacks arrive as the WM_APP_WEBFETCH_* messages.
void OpenWebFetch();
void OnWebFetchAdded(LPARAM lp);                  // WM_APP_WEBFETCH_ADDED
void OnWebFetchUpdated(WPARAM index, LPARAM lp);  // WM_APP_WEBFETCH_UPDATED
void OnWebFetchNotice(LPARAM lp);                 // WM_APP_WEBFETCH_NOTICE
void OnWebFetchLists(LPARAM lp);                  // WM_APP_WEBFETCH_LISTS
void OnWebFetchDone(LPARAM lp);                   // WM_APP_WEBFETCH_DONE
void StopWebFetch();
void DrawWebFetchPanel(const Palette& p);
void WebFetchPanelMouseDown(float x, float y);
void WebFetchPanelKey(const SDL_KeyboardEvent& e);
void WebFetchPanelText(const char* text);
void WebFetchPanelWheel(float x, float y, float dy);
bool WebFetchPanelWantsText(float x, float y);
void WebFetchPanelClose();
void WebFetchPanelFile(const std::wstring& path);  // an export or CSV the dialog chose or a drop landed
bool WebFetchPanelDrop(const std::wstring& path);  // a drop the open panel takes as an import
void ShowWebFetchPanel();  // panels.cpp
// Albums' tracks straight into the save queue (Release Radar): files, not playlist tabs.
void WebFetchLists(std::vector<WebFetchTrackList> lists);
// Quiet Release Radar (panel_radar.cpp): recent albums by the artists the library plays and
// hearts most, one MusicBrainz request at a time, saved through the web-save queue.
void OpenReleaseRadar();
void OnReleaseRadarMessage(WPARAM kind, LPARAM lp);
// collection_run.cpp: File > Export collection's Select what to export, a panel like the others;
// panels.cpp shows it, and ClosePanel calls ExportPanelClose last (Export... then asks for the file).
void ShowExportPanel();  // panels.cpp
void DrawExportPanel(const Palette& p);
void ExportPanelMouseDown(float x, float y);
void ExportPanelKey(const SDL_KeyboardEvent& e);
void ExportPanelWheel(float x, float y, float dy);
void ExportPanelClose();
// ui.cpp: drops the decoded covers of the views and the now-playing pane, after covers changed on disk.
void ForgetCoverArt();
// ui.cpp: the window's own panels, which Preferences links to.
void OpenLibraryFolders();
void OpenWebServer();
bool PanelOpen();
void ClosePanel();

void DrawPanel(const Palette& p, float mouseX, float mouseY);
void PanelMouseDown(float x, float y, int button, int clicks);
void PanelMouseMove(float x, float y);
void PanelMouseUp();
void PanelWheel(float x, float y, float dy);
void PanelKey(const SDL_KeyboardEvent& e);
void PanelKeyUp(const SDL_KeyboardEvent& e);
void PanelText(const char* text);
void PanelFileChosen(int purpose, const std::wstring& path);
bool PanelWantsText(float x, float y);  // over a text field (for the I-beam cursor)
bool PickerOnlinePending();
void PickerOnlineTick();
void OnPickerOnlineMessage(WPARAM wp, LPARAM lp);
void StopPickerOnline();

}  // namespace lx
