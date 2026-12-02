// Chapters from YouTube for a long track that has none of its own (Preferences > Online > Chapters
// from YouTube, off until turned on). YouTube's chapters are the timestamps in a video's description,
// so the description is read and parsed as a pasted tracklist would be (chapters_user.h). The video is
// the one the file name names, as yt-dlp's "Title [id].ext" does; failing that, a YouTube search for
// the title, taking only a video of the same length and, loosely compared, the same title. Found
// chapters are saved like pasted ones (in cordinal, never in the file); answers and misses are kept in
// the online cache (metadata_fetch.h) so a mix with none isn't asked about every time it plays.
// The pure helpers are fixture-tested; Lookup is the blocking network part, run on a worker.
#pragma once
#include "tags.h"

#include <atomic>
#include <string>
#include <string_view>
#include <vector>

namespace onlinechapters {

// Long enough to be worth asking about: a mix, an album in one file, an audiobook.
constexpr double kMinSeconds = 20 * 60;
// How far the video's length may be from the file's and still be the same recording.
constexpr double kLengthSlack = 5;

// The 11-character id in the last "[...]" of a file name, as yt-dlp writes it; "" when there is none.
std::string VideoIdInName(std::wstring_view fileName);
// The title with yt-dlp's file-name substitutes ("⧸" for "/", "：" for ":", "｜" for "|"...) and
// ASCII punctuation and spaces left out, ASCII lower-cased; other letters, digits and emoji stay.
std::string TitleKey(std::string_view title);
// The same video: equal keys, or within 2 seconds of the length one key holds the other whole
// (a file named for the start of a long video title) when the shorter has at least 12 characters.
bool SameTitle(std::string_view fileTitle, std::string_view videoTitle, double lengthDifference);
// A description's chapters by YouTube's own rule: at least three timestamps, the first at 0:00, each
// within the file's length. Empty when the description names no chapters.
std::vector<Chapter> FromDescription(std::string_view description, double seconds);

struct Query {
    std::wstring fileName;  // the file's name, with or without its folder
    std::string title;      // UTF-8: the title tag, or the file name's stem
    double seconds = 0;     // the file's length
    bool fresh = false;     // asked by hand: ignore a cached miss
};
struct Found {
    std::vector<Chapter> chapters;
    std::string videoId;
    std::string error;  // a full sentence when YouTube couldn't be asked; "" for a plain miss
};
// Blocking, on a worker. True with chapters when the video was found and its description has them.
bool Lookup(const Query& query, const std::atomic<bool>& cancel, Found& out);
// After the user clears chapters found this way: the automatic lookup stays away from the track for
// the cache's 30 days. Asking by hand (`fresh`) still looks again.
void Dismiss(const Query& query);

}  // namespace onlinechapters
