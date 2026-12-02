// Fits the status bar's playing line to its width (status_line.h), for Windows and Linux alike.
#include "status_line.h"

namespace statusline {

namespace {

// The first `count` characters of `text` and an ellipsis, without a space or colon left dangling
// before it or half of a surrogate pair.
std::wstring CutTo(const std::wstring& text, size_t count) {
    if (count > 0 && count < text.size() && text[count - 1] >= 0xD800 && text[count - 1] <= 0xDBFF) --count;
    std::wstring out = text.substr(0, count);
    while (!out.empty() && (out.back() == L' ' || out.back() == L':' || out.back() == L',' || out.back() == L'-'))
        out.pop_back();
    return out + L"\x2026";
}

std::wstring Line(const std::vector<Piece>& pieces, const std::vector<std::wstring>& shown) {
    std::wstring out;
    for (size_t i = 0; i < pieces.size(); ++i) out += pieces[i].sep + shown[i];
    return out;
}

}  // namespace

std::wstring Join(const std::vector<Piece>& pieces) {
    std::wstring out;
    for (const Piece& p : pieces) out += p.sep + p.full;
    return out;
}

std::wstring Fit(const std::vector<Piece>& pieces, double width, const Measure& measure) {
    std::vector<std::wstring> shown;
    shown.reserve(pieces.size());
    for (const Piece& p : pieces) shown.push_back(p.full);
    auto fits = [&] { return measure(Line(pieces, shown)) <= width; };
    if (fits()) return Line(pieces, shown);
    // The short forms that only drop a name (battery's device names) go first: they cost nothing.
    for (size_t i = 0; i < pieces.size(); ++i)
        if (!pieces[i].cut && !pieces[i].narrow.empty()) shown[i] = pieces[i].narrow;
    if (fits()) return Line(pieces, shown);
    // Then the cut pieces, last first: as much of each as still fits. A cut that would keep only a
    // letter or two of the title reads worse than none, so that shows the short form instead.
    for (size_t i = pieces.size(); i-- > 0;) {
        const Piece& p = pieces[i];
        if (!p.cut || p.narrow.empty() || p.full.size() <= p.narrow.size()) continue;
        shown[i] = p.narrow;
        if (!fits()) continue;  // even the short form is too wide: leave it short, try the one before
        size_t lo = p.narrow.size(), hi = p.full.size() - 1;  // lo always fits (as the short form)
        while (lo < hi) {
            const size_t mid = (lo + hi + 1) / 2;
            shown[i] = CutTo(p.full, mid);
            if (fits()) lo = mid;
            else hi = mid - 1;
        }
        shown[i] = p.narrow;
        if (lo > p.narrow.size())
            if (std::wstring cut = CutTo(p.full, lo); cut.size() >= p.narrow.size() + 6) shown[i] = std::move(cut);
        return Line(pieces, shown);
    }
    return Line(pieces, shown);
}

Piece Chapter(const std::wstring& sep, const std::wstring& label) {
    const size_t colon = label.find(L": ");
    return {sep, label, colon == std::wstring::npos ? std::wstring() : label.substr(0, colon), true};
}

}  // namespace statusline
