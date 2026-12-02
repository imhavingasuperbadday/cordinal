// Shared real-time lyrics engine for Windows and Linux: parses standard LRC, Enhanced LRC
// word-by-word timestamps (<mm:ss.xx>), [offset:ms], multi-stamp lines, and plain text; evaluates
// live playback position into active line ranges, word-sweep progress, and instrumental breaks;
// and formats timing offsets for saving back to .lrc or tags.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace lyrics {

struct Word {
    double start, end;    // seconds, after [offset:]
    uint32_t offset;      // UTF-8 byte offset inside the line's text slice
    uint32_t length;      // UTF-8 byte length
};

// Pure POD line record backed by Document::textPool and Document::words (zero per-line heap allocs).
struct Line {
    double time;          // seconds; -1 for plain (unsynced) lyrics
    double endTime;       // seconds; when this line finishes (before next line or break)
    uint32_t textOff;     // UTF-8 byte offset inside Document::textPool
    uint32_t textLen;     // UTF-8 byte length
    uint32_t wordStart;   // range inside Document::words
    uint32_t wordCount;
    bool instrumental;    // explicit blank timed line marking an instrumental break
};

struct Document {
    std::string textPool;     // single flat UTF-8 text buffer for all lines
    std::vector<Line> lines;  // pure POD
    std::vector<Word> words;  // pure POD flat arena for Enhanced LRC word spans
    bool synced = false;
    bool wordSynced = false;
    double lrcOffset = 0;

    bool Empty() const { return lines.empty(); }
    std::string_view LineText(size_t i) const {
        return std::string_view(textPool).substr(lines[i].textOff, lines[i].textLen);
    }
};

struct LiveState {
    int activeFirst = -1;
    int activeLast = -1;
    int focusLine = -1;
    double lineProgress = 0;
    bool inBreak = false;
    int breakAnchor = -1;
    double breakProgress = 0;
};

double ParseStamp(std::string_view tag);
Document Parse(std::string_view utf8);
LiveState Evaluate(const Document& doc, double positionSec, double userOffsetSec = 0.0, double trackDurationSec = 0.0);

struct WordSweep {
    size_t completedBytes = 0;
    size_t activeOffset = 0;
    size_t activeLength = 0;
    double activeFraction = 0;
};
WordSweep EvaluateWords(const Document& doc, size_t lineIdx, double effectivePosSec);

bool LooksSynced(std::string_view utf8);
std::string FormatTimestamp(double seconds);
std::string FormatOffset(double seconds);
std::string PlainText(const Document& doc);
std::string ApplyOffsetToLrc(std::string_view rawLrc, double deltaSec);

}  // namespace lyrics
