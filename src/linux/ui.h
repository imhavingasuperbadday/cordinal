// The Linux front end's window contents, all drawn with the SDL renderer (ui.cpp).
#pragma once
#include "cover.h"

#include <string>
#include <string_view>

#include "platform/sdl_api.h"

namespace lx {

void InitUi();
void ShutdownUi();
void Render();
void RenderSeek();           // the live seek bar alone, between full frames
// The clock's quarter-second frame while a song plays: the player band, the status bar and the
// playing row's underline drawn as parts of the window on their own (SDL_BeginWindowPart), so the
// window's pixels go back between whole frames. False: something else may have changed, so draw
// the whole window.
bool RenderClock();
// Set for a frame where only the clock's parts changed (the main loop's clock tick, a ReplayGain
// progress tick in the status bar): RenderClock draws it unless a whole frame is due anyway.
extern bool g_clockDue;
bool SeekAnimationOnly();    // only the software-rendered live seek bar is moving
void HandleEvent(const SDL_Event& e);
// The e2e test's menu walk by name ("Playback > Speed (pitch follows) > 0.5x"), from the bar or with `open`
// from the menu already open; "ok" or what stopped it (mpris.cpp, TestMenu).
std::string WalkMenu(std::string_view path, bool open);
void SetCover(CoverImage* image);  // takes ownership
// The encoded file of `id`'s cover as SetCover last received it (the one MPRIS shows), or "" when another track's
// cover is up or it has none.
std::string CoverFileFor(TrackId id);
void SetThumb(CoverImage* image);  // an album header's cover; takes ownership
void RefreshTrackArt(TrackId id);  // a file's size or modification time changed
void OnFoldersChosen(std::vector<std::wstring>* folders);  // takes ownership
void OnRelocateFolderChosen(std::wstring* chosen);         // takes ownership
void OnFileChosen(int purpose, std::wstring* path);        // WM_APP_FILE; takes ownership
void OnPlaylistFile(WPARAM kind, LPARAM value);
void TickPlaylistImport();
bool PlaylistImportPending();
void StopPlaylistFiles();
void MaybeOfferSteamSoundtracks();
void OnScaleChanged();
bool SetGpuDrawing(bool enabled);  // rebuild renderer caches and retain a working mode on failure
void ApplyTheme();  // the fonts follow the theme
bool UiAnimating();  // live visualizations request a short frame interval

// `cordinal --check-layout`: lays the window out at ui::kLayoutWidth x kLayoutHeight (under the menu
// bar) and compares every part with ui::kLayout, the Windows build's measured layout. Also checks
// pack fonts, columns, layouts, shortcut portal protocol and EQ presets in an isolated profile.
// Returns the failures, printing each.
int CheckLayout();
// `cordinal --capture-ui DIR`: renders the window in every theme, with each menu open, into DIR as
// PNG files named like docs/ui-reference/windows/ (linux/capture-ui.sh). Returns nonzero on failure.
int CaptureUi(const std::string& dir);
bool UiBusy();       // album covers or the waveform still computing
void PrepareWaveform(TrackId id);
void PrefetchWaveform(TrackId id);
void OnPeaksReady(uint32_t request);  // WM_APP_PEAKS: the seek bar's waveform may be ready
void CapturePump();  // main.cpp: handles what workers posted until the library and covers settle

}  // namespace lx
