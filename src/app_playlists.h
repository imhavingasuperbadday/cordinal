// Playlists shared by the application modules: the list view and its columns, selection and
// grouped row mapping, the canvas library view, and playlist (tab) management.
#pragma once
#include "album_editions.h"
#include "app_state.h"

namespace app {

// Sort ranks for a set of library strings: natural, case-insensitive order, empty values last.
// Sorting by rank is an integer compare, which keeps sorting a large library fast.
class StringRanks {
public:
    explicit StringRanks(std::vector<StringPool::Handle> handles);
    uint32_t operator()(StringPool::Handle h) const;

private:
    std::vector<std::pair<StringPool::Handle, uint32_t>> rank_;
};


// Column type (kCol*) ↔ list subitem index. Subitems are created left to right, so a subitem is a
// position on screen; which type sits there comes from the saved layout (app_columns.cpp).
int ColumnType(int subitem);
int SubitemOf(int type);
void LoadColumns();
void SetupColumns();
void SaveColumns();
void ToggleColumn(int type);
void ResetColumns();
void HideEmptyColumns();
void StartInlineCellEdit(int row = -1, int sub = -1);
void EndInlineCellEdit(bool commit);
bool InlineCellEditing();
void ShowColumns(const std::vector<int>& types);  // exactly these, left to right (a pack's column set)
void MoveColumnTo(int from, int slot);            // as a header drag: lands before `slot`
void SetColumnWidth96(int type, int width);       // saved width at 96 DPI (0: default), then refit
void FitListColumns();                            // applies the columns' widths (after a drag or DPI change)
bool ColumnsFollowListWidth();                    // Apollo's Title takes the room left: refit on resize
bool ColumnHeaderInput(HWND h, UINT msg, LPARAM lp, LRESULT& result);
int ColumnHeaderHot();
int ColumnHeaderDropX();
bool ColumnHeaderLive(int subitem);
void ShowColumnMenu(POINT pt);
bool OnLibraryRightEdge(POINT pt);                // list client coords: mouse near the right edge of the columns
bool IsLibraryWidthDragging();
void BeginLibraryWidthDrag(int x);
void UpdateLibraryWidthDrag(int x);
void EndLibraryWidthDrag(bool commit);
void DrawStars(HDC dc, RECT r, uint8_t rating, bool selected, bool hover);
// Where the playing row of a favorite draws its play (or pause) mark and the heart after it, within column 0's
// `cell`. Each rect is as wide as DrawTextW draws its text.
void HeartedMarkRects(HDC dc, const RECT& cell, const std::wstring& mark, HFONT markFont, RECT& markRect,
                      RECT& heartRect);
LONG CellTextRight(int row, int sub, LONG right);
uint8_t RatingAt(int x, uint8_t current);
void SetRating(const std::vector<TrackId>& ids, uint8_t rating);
// Makes every selected track a favorite, or clears them all when they all are one; the library
// is marked dirty so the choice is saved beside the ratings and play counts.
void ToggleFavorites(const std::vector<TrackId>& ids);
// Always play after: what a row menu pairs for `selected` (from -> to; kNone when it pairs nothing),
// its menu items, and the commands that set or clear a pairing (app_playlists.cpp).
struct FollowUpPair { TrackId from = kNone, to = kNone; };
FollowUpPair FollowUpPairFor(const std::vector<TrackId>& selected);
void AppendFollowUpItems(HMENU m, const std::vector<TrackId>& selected);
void ApplyFollowUp(bool clear);
HMENU RatingMenu();
void BrowserValues(TrackId id, BrowseField field, std::vector<StringPool::Handle>& out);
void FilterLibrary(std::vector<TrackId>& items);
void ClearBrowserCaches();
void OnBrowserSelection();
void ResetBrowser();
void SelectBrowserValue(BrowseField field, StringPool::Handle value);
LRESULT OnBrowserNotify(int index, NMHDR* hdr);
void ShowBrowserFieldMenu(int index, POINT pt);
void CreateBrowser(HWND parent);
void LoadBrowserSettings();
void SaveBrowserSettings();
void ThemeBrowser();
// The Library tab's canvas (album/browse) view, an alternative to the flat track list.
bool LibraryActive();
bool CanvasActive();
void SetLibraryMode(LibraryMode mode);
void ToggleBrowser();
void DrawViewButton(const DRAWITEMSTRUCT* di);
int ViewButtonWidth(int i);
void CreateLibView(HWND parent);
void LibViewRebuild();
// Sets the covers' tile size (96-DPI pixels) for this session and relayouts the view.
void LibViewSetCoverSize(int pixels);
void LibViewRelayout();  // Preferences: the cover spacing changed
void LibViewInvalidate();
void LibViewSmoothScrollChanged();  // Preferences: Smooth scrolling was turned off
void LibViewForgetCovers(const std::vector<TrackId>& ids);  // their covers changed on disk
void LibViewBusyTick(bool any);
void LibViewTheme();
void LibViewDpiChanged();
void LibViewReleaseGraphics();
void LibViewTrimMemory();  // release GPU/D2D targets without stopping the thumb loader
std::vector<TrackId> LibViewSelection();
void LibViewPlaySelection();
// Album-canvas edition helpers: selected album tiles in the current order, the group under the
// open panel or keyboard focus, and a session-local edition choice (playback never substitutes).
std::vector<AlbumSelection> LibViewSelectedAlbums();
bool LibViewFocusedEdition(uint32_t& group, uint32_t& edition);
void LibViewChooseEdition(uint32_t group, uint32_t edition);
bool LibViewShowTrack(TrackId id);
void SortLibraryOrder(std::vector<TrackId>& items);
void SortItems(std::vector<TrackId>& items, int column, bool ascending, std::vector<uint32_t>* mapping = nullptr);
void RebuildViewItems(Playlist& pl);
void EnsureSpecialPlaylists();
int FindPlaylist(PlaylistKind kind);
void InsertPlaylist(int at, Playlist pl);
void ErasePlaylist(int index);
void RefreshViewKeepingSelection();
void ExcludeFromLibrary(const std::vector<TrackId>& ids);
void StartScanner();
void OnScanResult(ScanResult* r, bool firstScanDone);
void UpdateInboxTab();
void AcceptInbox(const std::vector<TrackId>& ids);
void RemoveMissingTracks();
void ShowLibraryFolders();
void ShowRelocateFolder();
// The question queued when a startup scan finds a Steam game uninstalled (WM_APP_UNINSTALLED_GAMES).
void AskRemoveUninstalledGames();
std::wstring MusicFolder();
// Where downloads, rips and Organize put new music: the first library folder outside Steam's
// game installs, or empty when every library folder is a Steam one.
std::wstring SaveFolder();
void LoadLibrarySettings();
void SaveLibrarySettings();
bool PathIsUnder(const std::wstring& path, const std::wstring& dir);
void ClearSelection();
void LibViewSelectAll();
void LibViewFocusFirst();
void LibViewRememberPosition(PlaylistPosition& position);
void LibViewRestorePosition(const PlaylistPosition& position);
bool MatchesFilter(TrackId id, const std::vector<std::wstring>& words);
// Library > Find missing information: the Library tab searched for kMissingFields[field].
void ShowMissingInformation(size_t field);
void RebuildView(bool preserveSelection = false);
// Now Playing lists only the playing track's album (Preferences > Window): the track it is narrowed
// to, or kNone when the whole list shows; FollowNowPlayingAlbum rebuilds the list once that changes.
TrackId NowPlayingAlbumTrack();
void FollowNowPlayingAlbum();
// Row ↔ view-position mapping. Album grouping inserts two header rows per album, so a list row is
// a view position plus the groups before it; nothing is stored per track.
bool GroupingActive();
int RowCount();
int ViewPosOfRow(int row);
int ViewPosNear(int row);
int RowOfViewPos(int pos);
int HeaderGroupOfRow(int row);
int HeaderRows();
int GroupOfRow(int row);
const TrackGroup* GroupOfViewPos(int pos);
const ArtImage* GroupCover(const TrackGroup& gr, int size);
TrackId RowTrack(int row);
bool GroupHidesCell(int pos, int column, TrackId id);
void SelectGroup(int group, bool add);
void ToggleGroupCollapse(int group);
RECT GroupToggleRect(int group);
RECT GroupCoverRect(int group);
void SetGroupHover(int group, bool overBtn);
void DrawGroupRow(HDC dc, int row, RECT rc);
void OnGroupArt();
void StopGroupArt();
void TrimGroupArt();  // drop covers without joining decode workers (compact / mini)
size_t GroupArtBytes();
void ReleaseGroupArt();
bool HasBadge(int column, TrackId id);
bool TrackBusy(TrackId id);
bool AnyTrackBusy();
void DrawBusySpinner(HDC dc, int cx, int cy, COLORREF color, COLORREF bg);
void BusyTick();
std::wstring CodecBadgeText(TrackId id);
void DrawBadgeCell(HDC dc, int row, int subitem, TrackId id, COLORREF text, COLORREF bg, HFONT font, bool selected);
// Selection: indices into the active playlist's items, or the tracks themselves.
std::vector<int> SelectedIndices();
std::vector<TrackId> SelectedTracks();
int IndexIn(int pl, TrackId id);
void SetSortArrow(int column, bool ascending);
void UpdateSearchCue();
void SortByColumn(int column);
void RefreshTabs();
HWND FolderPane(bool create = false);
HWND LibraryPlaylistsPane(bool create = false);
int BuildFolderLines();
bool DrawFolderLine(HDC dc, int row, RECT bounds);
bool FolderMouse(UINT msg, WPARAM wp, LPARAM lp);
bool FolderDragging();
bool FolderDragOver(const POINT* screen);
bool DropInFolder(POINT screen, const std::vector<TrackId>& ids);
void AppendToList(int index, const std::vector<TrackId>& ids, uint64_t sourceIdentity = 0);
void FitTabs();  // shares the strip among the tabs (app_tabstrip.cpp)
// Tabs and playlists are not one to one: the auto-playlists can share a tab (TabSlots, g.tabSlots).
int PlaylistOfTab(int tab);  // -1 for no tab
int TabOfPlaylistIndex(int index);
bool IsAutoTab(int tab);  // the shared auto-playlist tab
// The shared tab's menu, under it: every auto-playlist, then New and Edit rules.
void ShowAutoTabMenu(int tab);
void ActivatePlaylist(int index);
std::wstring UniquePlaylistName(const std::wstring& base);
void NewPlaylist(const std::wstring& name);
void RemovePlaylist(int index, bool closeTab = false);
void EndRename(bool commit);
LRESULT CALLBACK RenameSubclass(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR);
void BeginRename(int index);
// Editing the active list: remove / keep only selected, drop duplicates and dead items.
void RemoveTracks(bool keepSelected);
void MoveTrackBlock(const std::vector<int>& sources, int target);
void RemoveDuplicates();
void RemoveDeadItems();
// Undo / redo of the active playlist's contents. `description` names the step ("Undo remove").
int UndoTargetPlaylist(bool redo);
bool CanStepPlaylistEdit(bool redo, std::wstring* description = nullptr, uint64_t* when = nullptr);
void StepPlaylistEdit(bool redo);
// Ctrl+Z: undoes whichever came last, a change to the active playlist or a tag edit.
void UndoLatest();
void ShowListContextMenu(POINT pt);
void ShowTabContextMenu(POINT pt);
HMENU BuildListContextMenu();          // what ShowListContextMenu shows, for the self-test
HMENU BuildTabContextMenu(int index);  // and ShowTabContextMenu
LRESULT OnListNotify(NMHDR* hdr);
LRESULT CALLBACK ListSubclass(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR);
// Playlist persistence bookkeeping: stable identities and remembered cursor positions.
void EnsurePlaylistIdentities();
void ClearCellCache();
void ShrinkCellCache();  // also returns the buffer; Clear keeps it for the next scroll
size_t CellCacheCount();
size_t CellCacheBytes();
bool LookupCachedCell(uint64_t key, std::wstring& out);
void RememberCachedCell(uint64_t key, std::wstring_view text);
void FlushSearch();
void CapturePlaylistPosition();
void RestorePlaylistPosition();
void ReorderPlaylist(int from, int to);
void MoveActiveTab(int direction);  // Move left (-1) / right (1): one tab over
void DuplicatePlaylist();
void ReopenPlaylist();

}  // namespace app
