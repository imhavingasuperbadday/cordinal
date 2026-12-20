// Declarations of the application's tools, implemented across the app_*.cpp dialog/editor modules:
// the tag, auto-playlist and organize editors, toasts and points, the games, about, and file
// dialogs. Kept apart from app.h so the main window and panels can call them without their
// definitions.
#pragma once
#include "app_state.h"
#include "convert.h"
#include "webfetch.h"

#include <functional>

namespace online { struct Reply; }
namespace migration { struct ImportBundle; }

namespace app {

void ShowAutoPlaylistEditor(int playlist);
void SaveSearchAsAutoPlaylist();
bool AutoEditorDialogMessage(MSG* msg);
void AddDefaultAutoPlaylists();
// Playlist > Mixes: the ready-made local mixes (autoplaylist.h MixPreset). An existing auto-playlist
// with the same rules comes to the front instead of a second copy.
void OpenMix(MixPreset mix);
void ShowOrganize(const std::vector<TrackId>& ids);
bool OrganizeDialogMessage(MSG* msg);
bool OrganizeBusy();
bool OrganizeUsing(TrackId id);
void OnOrganizeDone(LPARAM lp);
void UndoOrganize();
void StopOrganizer();
// Library > Convert... (app_convert.cpp): the window, the run, and undo for replacements.
void InitConvert();
bool ConvertDialogMessage(MSG* msg);
void ShowConvert(const std::vector<TrackId>& ids);
bool ConvertBusy();
bool ConvertUsing(TrackId id);
void OnConvertMessage(WPARAM wp, LPARAM lp);
void UndoConversion();
bool ConvertCommand(int id);
void UpdateConvertMenu(HMENU m);
void StopConverter();
// Library > Rip CD... (app_rip.cpp).
void ShowRipCd();
bool RipBusy();
bool RipDialogMessage(MSG* msg);
void OnRipMessage(WPARAM wp, LPARAM lp);
bool RipCommand(int id);
void StopRipper();
// Classic iPod sync (app_ipod.cpp).
void ShowIpod();
bool IpodDialogMessage(MSG* msg);
bool IpodBusy();
void OnIpodMessage(WPARAM wp, LPARAM lp);
void StopIpod();
// Covers (app_coverfetch.cpp): the picker for the selected tracks' album (online results, a file,
// a pasted or dropped image), or with `pick` for the tag editor, which receives the chosen image
// instead of it being saved; the batch search for albums without a cover, reviewed before anything
// is written; and the custom covers shown in cordinal only (customcover.h).
void ShowCoverSearch(const std::vector<TrackId>& ids, std::function<void(const std::string&)> pick = {});
bool HasCustomCover(const std::vector<TrackId>& ids);
void RestoreOriginalCovers(const std::vector<TrackId>& ids);
// Covers without the picker: an image file chosen in a dialog, the clipboard's picture, or an image
// file dropped on the main window becomes the cover of the whole album of `ids` (AlbumTracksOf),
// kept as Preferences > Online says. A pasted address still needs the picker to download it.
bool IsCoverImageFile(const std::wstring& path);
void ChooseCoverFile(const std::vector<TrackId>& ids);
void SetCoverFromFile(const std::vector<TrackId>& ids, const std::wstring& file);
bool ClipboardMayHoldCover();
void PasteCover(const std::vector<TrackId>& ids);
// An image file dropped at `client` (main-window client coordinates): the album of the track row
// under it, else the selection, else the playing track's.
void DropCover(const std::wstring& file, POINT client);
bool CoverSearchDialogMessage(MSG* msg);
void FetchMissingCovers();
void CancelCoverFetch();
bool CoverFetchBusy();
void OnCoverFetchMessage(WPARAM wp, LPARAM lp);
void StopCoverFetch();
void OnlineSettingsChanged();  // Preferences > Online changed a source
void ShowCoverMenuForTrack(TrackId id, POINT screenPt);
bool CoverContextMenu(HWND target, POINT pt);
bool ArtLoaded();
void AutoCoverMaybe();
void ClearAutoCoverMissFor(const std::vector<TrackId>& ids);
// Artist info (app_artistinfo.cpp): the selected or playing track's artist, or an explicit artist name.
void ShowArtistInfo();
void ShowArtistInfoFor(const std::string& artist);
bool ArtistInfoDialogMessage(MSG* msg);
void OnArtistPlayMessage(WPARAM wp, LPARAM lp);
void StopArtistInfo();
// Save music from the web (app_webfetch.cpp): pasted SoundCloud, YouTube and Spotify
// links downloaded into the library on a worker.
void ShowWebFetch();
bool WebFetchDialogMessage(MSG* msg);
void StopWebFetch();
// Albums' tracks straight into the save queue (Release Radar): files, not playlist tabs.
void ShowWebFetchLists(std::vector<WebFetchTrackList> lists);
// Library > New releases by your favorite artists... (app_releaseradar.cpp): recent MusicBrainz
// albums of the artists played and hearted most, saved through the queue above.
void ShowReleaseRadar();
bool ReleaseRadarDialogMessage(MSG* msg);
// Copy to folder or device (app_copy.cpp).
bool CopyCommand(int id);
bool CopyBusy();
bool CopyDialogMessage(MSG* msg);
void OnCopyMessage(WPARAM wp, LPARAM lp);
void StopCopier();
// Send to phone: Quick Drop QR + native LocalSend (app_send.cpp).
bool SendToPhoneCommand(int id);
bool SendToPhoneBusy();
bool SendToPhoneDialogMessage(MSG* msg);
void ShowSendToPhone(const std::vector<TrackId>& ids);
void OnSendToPhoneMessage(WPARAM wp, LPARAM lp);
void StopSendToPhone();
// File > Export collection and Import collection (app_collection.cpp). Busy covers the
// choices asked between steps; Running only the worker, which Cancel stops.
void ExportCollection();
void ImportCollection();
void CancelCollection();
bool CollectionBusy();
bool CollectionRunning();
std::wstring CollectionCancelText();
void OnCollectionMessage(WPARAM wp, LPARAM lp);
void StopCollection();
void ShowTagEditor(const std::vector<TrackId>& ids);
bool TagEditorDialogMessage(MSG* msg);
// Edit > Make album (app_albummaker.cpp): the tracks given become one album, in an order you set.
void ShowAlbumMaker(const std::vector<TrackId>& ids);
bool AlbumMakerDialogMessage(MSG* msg);
bool AlbumMakerOpen();
// Edit > Parse tags from title / filename... (app_tagparse.cpp): offline pattern splitter with preview.
void ShowTagParser(const std::vector<TrackId>& ids);
bool TagParseDialogMessage(MSG* msg);
// Edit > Tag album from MusicBrainz (app_albumtag.cpp): the selection's whole album.
void ShowAlbumTagger(const std::vector<TrackId>& selection);
// The self-test's stand-in for MusicBrainz (album_tagger.h); an empty one restores the network.
void SetAlbumTaggerFetch(std::function<online::Reply(const std::string& url)> fetch);
bool AlbumTaggerDialogMessage(MSG* msg);
// Library > Find duplicates (app_duplicates.cpp): copies of each song, cleaned up into the Recycle Bin
// with their history moved to the copy kept. DuplicatesMeasured refreshes it after a ReplayGain scan.
void ShowDuplicates();
bool DuplicatesDialogMessage(MSG* msg);
void DuplicatesMeasured();
void StopDuplicates();
// Library > Lint library... (app_lint.cpp): split albums, near-duplicate artists, mojibake, cover audit.
void ShowLint();
bool LintDialogMessage(MSG* msg);
void StopLint();
void WriteTagsInBackground(const std::vector<TrackId>& ids, const TagEdit& edit, bool announce = true);
bool CanUndoTagEdit(std::wstring& description);
void UndoLastTagEdit();
// Unix time of the newest tag edit that can be undone, 0 without one.
uint64_t NewestTagEditTime();
bool TagWriteBusy();
bool TagWriteUsing(TrackId id);
bool TagWriterRetainsTracks();
std::wstring TagWriteStatus();
void OnTagWriteMessage(WPARAM wp, LPARAM lp);
void FlushDeferredTags();
// Shutdown only, after the engine has stopped: writes edits that waited for a playing file.
bool FlushDeferredTagWrites(std::wstring& error);
void StopTagWriter();
void AnnouncePoints(const PointsAward& a);
void ShowToast(const std::wstring& title, const std::wstring& body);
bool SubmitTagWrites(const std::vector<std::pair<TrackId, TagEdit>>& items, bool announce, bool undoable,
                     std::wstring journalAfter = {});
void BuildRows();
std::vector<std::wstring> PickPaths(bool folders);
void ImportPlaylistFile();
void ExportPlaylistFile();
void BackUpProfile();
void RestoreProfile();
void ReviewBackupFolder(const std::wstring& folder);
void ImportPlaybackStatistics();
void PreviewImportedStatistics(const std::wstring& sourceLabel, migration::ImportBundle bundle);
bool CanUndoMigration(std::wstring& description);
uint64_t NewestMigrationTime();
void UndoLastMigration();
bool BackupDialogMessage(MSG* msg);
void ShowRecentAdditions();
bool RecentAdditionsDialogMessage(MSG* msg);
void OnBackupMessage(LPARAM lp);
void StopBackup();
bool BackupBusy();
void CancelBackup();
std::wstring BackupStatus();
void FinishProfileRestore();
void ShowInExplorer();
void ShowProperties();
void ShowAbout();
void ShowFormatWindow();
void ShowGames(int which);
void ShowPoints();
void ShowReview(bool recentTab = false);
void ToggleLeanBack();
void LeanBackTick();
void CreatePointsChip(HWND parent);
void AnimatePointsChip();
bool FormatDialogMessage(MSG* msg);

}  // namespace app
