// Windows 3D Bookshelf, Crate, and Disc Tray studio (app_shelf.cpp), UI thread only.
// Lives as a dedicated top-bar tab (`Shelf`) that hides the player rail while active so the entire
// window becomes a tactile library workbench, and releases 100% of its 3D surface and thumbnail cache
// as soon as you switch back to the default player.
#pragma once
#include "app_state.h"

namespace app {

void CreateShelf(HWND parent);
void DestroyShelf();
HWND ShelfTab();
HWND ShelfView();
bool ShelfActive();
bool ShelfTabOpen();
size_t ShelfDiscCount();
size_t ShelfTrayCount();

void ActivateShelf();
void LeaveShelf();
void ToggleShelf();

// Bridge hooks from the default Library / playlist UI (zero bloat).
void ShelfSendToDiscTray(const std::vector<TrackId>& ids, bool openShelf = false);
void ShelfShowTrackOnShelf(TrackId id);
void ShelfAssignTracksToShelf(const std::vector<TrackId>& ids, const std::wstring& shelfName);
void ShelfPromptNewShelfAndAssign(const std::vector<TrackId>& ids);
std::vector<std::wstring> ShelfCustomNames();

// Main-window lifecycle, search, paint, and worker message hooks.
void DrawShelfTab(const DRAWITEMSTRUCT* di);
void ShelfSearchChanged();
void ShelfFonts();
void ShelfThemeChanged();
void ShelfTick();
void ShelfUnloadVisuals();
void OnShelfArtMessage();
bool ShelfDropFiles(HDROP drop, POINT mainClientPt);
bool ShelfDialogMessage(MSG* msg);
void ShelfFocus();

// Default player printed picture-disc cover bridge (no-op in Lite via stub/lite_off.cpp).
bool ShelfPlayerCoverDisc();
void ShelfSetPlayerCoverDisc(bool on);
bool ShelfPaintPlayerCoverDisc(uint32_t* bgraBits, int bufW, int bufH, RECT coverRect, const ArtImage& art,
                               Rgb fallbackTileColor, float spinAngle, bool active, bool scratching = false);

}  // namespace app
