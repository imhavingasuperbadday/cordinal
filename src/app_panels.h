// Cross-module UI entry points: the mini player, the view-size modes, layout, the big-mode and
// spotlight panels, the lyrics panel, and Layout() itself. Declared here so the app_*.cpp modules
// can call one another without including each other's translation units.
#pragma once
#include "app_state.h"

namespace app {

// Player-owned views. The caller still owns the content and its normal WM_CLOSE policy.
HWND OpenPlayerView(const wchar_t* cls, const wchar_t* title, int minW, int minH, bool panel = false, void* summary = nullptr);
void FocusPlayerView(HWND content);
void RaisePlayerLayer(HWND layer);
void SizePlayerViews();
bool PlayerViewKey(MSG* msg);
bool LeanPanelCommand(int id);
void SizeLeanPanel();

// Mini player (app_mini.cpp): a separate round window the main window hides behind.
void ToggleMiniPlayer();
void CloseMiniPlayer(bool showMain = true);
void TrayMiniPlayer();  // the notification-area menu's item: keeps Lightweight mode on
uint32_t MiniPlayerPixel(int x, int y);
HWND MiniPlayerWindow();
void MiniPlayerTick();
// View sizes (app_sizes.cpp): step through the five window modes and their saved geometry.
void SetViewSize(ViewSize size);
void RestoreViewSize(WINDOWPLACEMENT full, int showCmd);
void SaveViewSize();
constexpr unsigned kDefaultWindowSize = 1, kDefaultTheme = 2, kDefaultLibraryView = 4,
                   kDefaultBrowser = 8, kDefaultLayout = 16, kDefaultCoverSize = 32,
                   kDefaultBrowserHeight = 64, kAllStartupDefaults = 127;
StartupPreferences CaptureStartupPreferences();
unsigned PendingStartupDefaults();
void SaveStartupDefaults(const StartupPreferences& choices, unsigned selected);
void SetPreferenceSaving(PreferenceSaving mode);
void FlushAutomaticPreferences();
void ResetPreferenceSuggestions();
void ObservePreferenceChanges(ULONGLONG now);
bool PreferenceSuggestionsDue(ULONGLONG now);
void MaybeOfferPreferenceSuggestions();
void ShowStartupDefaults(bool automatic = false);
HWND StartupDefaultsWindow();
void DetachStartupDefaultsFromMiniPlayer();
bool StartupDefaultsDialogMessage(MSG* msg);
void ShowCompactMenu(POINT pt);
void ViewSmaller();
void ViewLarger();
// Layout (app_layout.cpp): deferred placement of the controls for the current size.
void Place(HDWP& dwp, HWND h, int x, int y, int w, int hgt);
void LayoutLibrary(HDWP& dwp, RECT r, bool show);
int StripHeight();
void LayoutStrip(HDWP& dwp, RECT r);
void StripHoverTick();
// Panels (app_panels.cpp): the spotlight / big-mode Now playing and Up next child windows.
void CreatePanels(HWND parent);
HWND NowPlayingPanel();
HWND UpNextPanel();
TrackId NextInQueue();
void DrawPlayerBackdrop(HDC dc, RECT rc);
bool LeanLyrics();
HWND LeanBackWindow();
void PanelsTick();
// The queue editor (Up next): a track drag from the list shows where it would land and drops there.
bool QueueDragOver(const POINT* screen);
bool QueueDrop(const std::vector<TrackId>& ids);
void FocusQueue();
bool QueueShown();
void ToggleQueue();
void LoadPanels();
// Big mode: the docked, resizable panels painted onto one big surface.
void LayoutBig(HDWP& dwp, RECT r);
void PaintBig(HDC dc);
bool BigMouse(UINT msg, WPARAM wp, LPARAM lp);
bool BigSetCursor();
bool PanelOpen(int panel);
void TogglePanel(int panel);
void ResetPanels();
// Lyrics panel: parsed LRC / plain text synced to playback.
void CreateLyricsPanel(HWND parent);
void StopLyrics();
void ToggleLyricsPanel();
bool LyricsPanelShown();
bool LyricsExpanded();
void ToggleLyricsExpanded();
int LyricsPanelWidth();
void LyricsTrackChanged();
void LyricsLibraryChanged();  // compaction renumbered track ids: drop the loaded lyrics
void LyricsSourcesChanged();  // a lyrics source was turned on or off: look again for the song shown
void LyricsTick();
void LyricsTheme();
std::vector<std::pair<double, std::wstring>> ParseLyrics(const std::wstring& text, bool& timed);
void Layout(bool splitterMove = false);
// Nested HoldLayout calls coalesce Layout into one pass when ReleaseLayout unwinds to zero
// (SetViewSize: Apply, SetWindowPlacement and MakeRoom would otherwise each layout).
void HoldLayout();
void ReleaseLayout();
// Customize layout (app_custom.cpp): the normal window's docked player, its parts and presets.
void LoadMainLayout();
void SaveMainLayout();
std::wstring LayoutIniText(const MainLayout& layout);  // as a pack's layout.ini says it
void ApplyMainLayout();
bool SeekVertical();
void AlignTimes(bool column);
void LayoutNormal(HDWP& dwp, RECT r);
void PaintLayoutChrome(HDC dc);
void ColumnBodyTick();  // repaints the side column details when "ends at" or the current chapter moves
void InvalidateColumnBody();  // repaints only the side column details after a now-playing change
void SetQuickFilterRect(RECT r);
bool LayoutMouse(UINT msg, LPARAM lp);
bool LayoutSetCursor(POINT pt);
HMENU LayoutMenu();                    // the menu bar's Layout menu, also the player's right-click menu
void RefreshLayoutPopup(HMENU popup);  // WM_INITMENUPOPUP: fills the menu bar's Layout menu afresh
void UpdateLayoutMenu(HMENU m);
bool LayoutCommand(int id);
void ShowLayoutMenu(POINT pt);
void SyncMenuBar();
// The menu bar, attached or detached (the compact sizes and a hidden menu bar keep it aside).
HMENU MainMenuBar();
// Puts `bar` in place of the menu bar, attached or kept aside as the old one was; the caller frees the old.
void ReplaceMenuBar(HMENU bar);

}  // namespace app
