// Hidden W.D. Gaster easter egg ("The Grey Door" / room_mysteryman).
//
// Faithful to Undertale's fun == 66 mystery: each launch rolls a quiet Fun value 1..100 (or keeps
// Fun=66 if saved in settings.ini). Only when Fun == 66, crossing between playlists or views rolls
// a 1-in-10 chance for the Grey Door (sourced from spr_shortcut_door) to silently materialize in the
// player chrome. Walking away makes it vanish; entering opens room_mysteryman with synthesized
// Gaster audio, Entry Number Seventeen, and his iconic vanish. Zero startup cost until entered.
#pragma once

#include <cstdint>
#include <string_view>
#include <vector>

namespace mystery {

constexpr int kTargetFun = 66;
constexpr int kDoorW = 36;
constexpr int kDoorH = 49;
constexpr int kManW = 24;
constexpr int kManH = 50;

// Initializes the session's Fun value from `savedFun` (0 if unset). Keeps 66 when saved as 66;
// otherwise rolls a fresh, unbiased 1..100 value using SplitMix32 over `seed` and `savedFun`.
void LoadFun(int savedFun, uint32_t seed);
void RerollFun(uint32_t seed);
int FunValue();
int FunToSave();
void SetFunForTest(int fun);

// Unbiased deterministic mixing derived from the current Fun value (1..100) and `salt`.
// Used by features that vary quietly with the session's Fun value (such as Circle Pong's AI).
uint32_t FunMix(uint32_t salt);
float FunUnit(uint32_t salt);       // uniform in [0, 1)
float FunDifficulty(uint32_t matchSalt);  // well-spread [0, 1] difficulty anchored to FunValue()

// True while the Grey Door has manifested in the current hallway.
bool DoorVisible();
void HideDoor();

// Called when crossing between playlists or views ("hallway step"). Only when Fun == 66, rolls a
// 1-in-10 chance (`roll % 10 == 0`) to manifest the Grey Door; otherwise hides it. Returns true if
// visibility changed.
bool OnHallwayStep(uint32_t roll);

// Optional secondary whisper while Fun == 66: typing "entry 17" or "w.d. gaster" manifests the door.
bool OnSearchWhisper(std::u16string_view loweredUtf16);
bool OnSearchWhisper(std::string_view loweredUtf8);

// Called when the room encounter finishes: hides the door and rerolls Fun away from 66 (just like
// Undertale clearing fun after Mystery Man vanishes).
void ConsumeEncounter(uint32_t seed);
bool Encountered();

// Pixel lookup for the Grey Door (x in 0..kDoorW-1, y in 0..kDoorH-1). Returns 0x00RRGGBB, or
// 0xFFFFFFFF for transparent. `open` fills the doorway with stark white void.
uint32_t DoorPixel(int x, int y, bool open);

// Pixel lookup for Mystery Man (x in 0..kManW-1, y in 0..kManH-1). Returns 0x00RRGGBB, or
// 0xFFFFFFFF for transparent. `startled` shows the iconic wide-eyed shock frame.
uint32_t ManPixel(int x, int y, bool startled);

// Crisp 5x7 bitmap font for ASCII 32..95 (uppercase, digits, punctuation) plus 8 Wingdings-inspired
// cryptic symbols (index 0..7) for the real-time decode flicker in Entry Number Seventeen.
bool GlyphPixel(char ch, int x, int y);
bool CrypticPixel(int symbol, int x, int y);

// Synthesized stereo clips (interleaved float [-1, 1]) played via sfx::PlayClip.
std::vector<float> RenderHallwayDroneClip(unsigned rate);
std::vector<float> RenderDoorOpenClip(unsigned rate);
std::vector<float> RenderGasterThemeClip(unsigned rate);
std::vector<float> RenderGasterBlipClip(unsigned rate, uint32_t seed);
std::vector<float> RenderVanishClip(unsigned rate);

}  // namespace mystery
