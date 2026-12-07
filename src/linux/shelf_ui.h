// Linux 3D Bookshelf, Crate, and Disc Tray studio (shelf_ui.cpp), mirroring Windows app_shelf.cpp.
// Uses the shared portable model (shelf.h) and 32-bit BGRA 3D software renderer (shelf_render.h),
// uploaded to an SDL_Texture only while active and freed completely on ShelfUnloadVisuals().
#pragma once
#include "ui_internal.h"

namespace lx {

bool ShelfActive();
bool ShelfTabOpen();
size_t ShelfDiscCount();
size_t ShelfTrayCount();
std::vector<std::wstring> ShelfCustomNames();

void OpenShelf();
void LeaveShelf();
void ToggleShelf();
void ShelfSearchChanged();
void ShelfUnloadVisuals();

// Default-UI bridges (track context menu & quick actions).
void ShelfSendToDiscTray(const std::vector<TrackId>& ids, bool openShelf = false);
void ShelfShowTrackOnShelf(TrackId id);
void ShelfAssignTracksToShelf(const std::vector<TrackId>& ids, const std::wstring& shelfName);

void DrawShelfStudio(const Rect& area, const Palette& pal, float mx, float my);
bool ShelfMouseDown(float x, float y, int button, int clicks);
bool ShelfWheel(float x, float y, float dy);
bool ShelfKey(const SDL_KeyboardEvent& e);
bool ShelfTextInput(const char* text);

}  // namespace lx
