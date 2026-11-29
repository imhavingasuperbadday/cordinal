// Text for the Linux front end through its own text stack (textlayout.h), with fallback fonts for
// scripts the main one lacks, and caches of shaped strings and glyph atlases so a redraw reuses
// them. The UI font follows the theme the way the Windows build's does (theme_palette.cpp): the
// system face at 9 pt, the theme's own face, or the DELTARUNE pixel font built into the
// executable. Menus keep the system face in every theme, as the Windows menu bar does.
#pragma once
#include "platform/sdl_api.h"

#include <string>
#include <string_view>

struct Theme;

namespace lx {

// Normal and Bold are the UI font; Small is the same face for secondary dialog text; Title is the
// dialogs' heading; Menu is the menu bar's and popup menus' system face.
enum class Font { Normal, Bold, Small, Title, Menu, Heading, Count };  // Heading: Preferences' page titles

bool InitText(SDL_Renderer* renderer, float scale, const Theme& theme);  // again when either changes
void ShutdownText();
void ClearTextCache();
// For a trim (memory.cpp): every cache of laid-out text and the glyph atlas. A trim waits until the
// window has been left alone, and the frames after it bring back only the glyphs they draw (the
// clock's few at once, the rest with the next whole frame, a few milliseconds).
void ReleaseTextCaches();
bool UiSymbolsAvailable();  // the rating stars and auto-playlist mark, including fallback fonts

// Rebuild the enabled packs' private font catalog before InitText. Copies keep the font bytes alive
// across pack reloads; ResetPackFonts closes the active text before releasing its backing bytes.
void ResetPackFonts();
bool AddPackFont(const std::string& bytes);
bool UsesPackFont(Font font);  // font-source inspection for the headless layout checks

// Draws `text` (UTF-8) at (x, y) top-left. With maxWidth > 0, a string that doesn't fit is cut
// with an ellipsis. align: 0 left, 1 center, 2 right (within maxWidth). Returns the width drawn.
float DrawText(Font font, const std::string& text, float x, float y, uint32_t rgb, float maxWidth = 0, int align = 0);
float TextWidth(Font font, const std::string& text);
// Where a caret at byte offset `at` in `text` (UTF-8) sits when the line is drawn at x: the same
// pen position in right-to-left text as in left-to-right, from the shaped line's glyph order.
float CaretX(Font font, const std::string& text, size_t at);
float LineHeight(Font font);

// The DELTARUNE font (the web player serves it too).
const unsigned char* DeltaruneFont(size_t* size);
// The cardinal icon as PNG bytes: the smallest of src/cordinal.ico's images at least `size` pixels wide
// (the largest when none is).
std::string_view AppIcon(int size);

std::string Utf8(const std::wstring& s);

}  // namespace lx
