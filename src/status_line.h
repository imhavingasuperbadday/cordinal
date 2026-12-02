// The status bar's playing line, fitted to the room it has; shared by Windows and Linux. The line is
// a run of pieces (what's playing, the chapter, tempo, "ends at", battery), and a narrow window
// shortens the wordy ones first so the small details at the end stay in view instead of being the
// part that gets cut: battery levels drop their device names, then the chapter title is cut back,
// as far as its bare number.
#pragma once
#include <functional>
#include <string>
#include <vector>

namespace statusline {

struct Piece {
    std::wstring sep;     // what goes before it: "  \x2022  " for most, nothing for the first
    std::wstring full;
    std::wstring narrow;  // the shorter form; empty when there is none
    bool cut = false;     // `full` may be cut short with an ellipsis, though never past `narrow`
    bool operator==(const Piece&) const = default;
};

// The pixel width of a line in the font it's drawn with.
using Measure = std::function<double(const std::wstring&)>;

// Every piece at full length.
std::wstring Join(const std::vector<Piece>& pieces);
// The longest line that fits `width`: every piece full when it fits; otherwise the short forms
// (battery's "80%"), then the cut pieces as long as still fits. Too narrow even then, it returns the
// shortest line and the caller's own ellipsis cuts the end.
std::wstring Fit(const std::vector<Piece>& pieces, double width, const Measure& measure);

// A chapter label ("Chapter 3/15: The great Hidden pizzeria") as a piece that cuts its title down
// to "Chapter 3/15".
Piece Chapter(const std::wstring& sep, const std::wstring& label);

}  // namespace statusline
