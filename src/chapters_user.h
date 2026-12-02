// User-pasted chapters for long mixes and sets: parses standard tracklist timestamp lines
// ("0:00 Intro", "04:12 - Field of Hopes and Dreams", "1:23:45 [Final Boss]", "Track Name 12:30")
// and serializes them compactly for settings.ini [Chapters] keyed by audio identity. Portable.
#pragma once

#include "tags.h"

#include <string>
#include <string_view>
#include <vector>

namespace userchapters {

// Parses pasted tracklist text into sorted, deduplicated chapters. If `maxDuration > 0`, timestamps
// past the track's length are discarded.
std::vector<Chapter> ParseTracklist(std::wstring_view text, double maxDuration = 0);

// Compact single-line INI encoding ("startMs=title\t...") and decoding.
std::wstring Encode(const std::vector<Chapter>& chapters);
std::vector<Chapter> Decode(std::wstring_view encoded);

}  // namespace userchapters
