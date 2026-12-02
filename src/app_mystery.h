// Windows full-window Grey Door hallway and room_mysteryman overlay (app_mystery.cpp).
#pragma once

#include <windows.h>
#include <string_view>

namespace app {

// Called when switching playlists or views; when Fun == 66, rolls 1-in-10 for the black void and
// centered Grey Door to take over the player window.
void OnMysteryHallwayStep();

// Called when the search filter settles; while Fun == 66, typing "entry 17" / "w.d. gaster"
// summons the Grey Door directly.
void OnMysterySearchWhisper(std::wstring_view query);

// Keeps the overlay covering the main window client area on resize; closes it cleanly on shutdown.
void ResizeMysteryOverlay();
void CloseMysteryOverlay();
bool MysteryOverlayOpen();

// Opens the Grey Door hallway overlay directly (used by tests after setting Fun == 66).
void ShowMysteryOverlay();

}  // namespace app
