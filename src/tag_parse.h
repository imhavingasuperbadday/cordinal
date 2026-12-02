// Offline tag parser: splits a track's existing title or file stem against a simple placeholder
// pattern ("%artist% - %title%", "%track% - %title%", "%artist% - %album% - %title%", etc.) into
// previewed TagEdits. Portable: no Win32 or UI here. Callers apply the edits atomically through
// WriteTags and TagUndo.
#pragma once

#include "library.h"
#include "tagwriter.h"

#include <string>
#include <string_view>
#include <vector>

namespace tagparse {

enum class Source { Title, Filename };

struct Preset {
    const wchar_t* label;
    const wchar_t* pattern;
};

inline constexpr Preset kPresets[] = {
    {L"Artist - Title",                  L"%artist% - %title%"},
    {L"Artist - Title (Year)",           L"%artist% - %title% (%year%)"},
    {L"Track - Title",                   L"%track% - %title%"},
    {L"Track. Artist - Title",           L"%track%. %artist% - %title%"},
    {L"Artist - Album - Title",          L"%artist% - %album% - %title%"},
    {L"Artist - Album - Track - Title",  L"%artist% - %album% - %track% - %title%"},
};

struct Row {
    TrackId id = UINT32_MAX;
    std::wstring source;
    std::wstring summary;  // human-readable diff summary (e.g. "Artist -> X, Title -> Y")
    bool matched = false;
    bool writable = false;
};

// Matches `input` against `pattern` (supporting %artist%, %title%, %album%, %year%, %track%,
// %albumartist%, %genre%, and %_% to discard a part). Only fills fields that differ from current
// values, or when `overwriteExisting` is false skips fields that are already populated.
bool MatchPattern(std::wstring_view input, std::wstring_view pattern, const Library& lib, TrackId id,
                  bool overwriteExisting, TagEdit& out, std::wstring& summary);

// Plans preview rows for `ids`, and builds the writable batch when applying.
std::vector<Row> Plan(const Library& lib, const std::vector<TrackId>& ids, std::wstring_view pattern,
                      Source source, bool overwriteExisting);
std::vector<std::pair<TrackId, TagEdit>> BuildEdits(const Library& lib, const std::vector<TrackId>& ids,
                                                    std::wstring_view pattern, Source source, bool overwriteExisting);

}  // namespace tagparse
