// Chapters from YouTube on Windows (chapters_online.h): when the playing track is 20 minutes or longer
// and has no chapters, and Preferences > Online > Chapters from YouTube is on, a worker looks it up
// once a session and posts what it found. Playback > Jump to chapter > Find chapters on YouTube asks
// by hand, past a cached miss, and offers to turn the source on first. Found chapters are saved in
// [Chapters] like pasted ones, so Clear pasted chapters removes them and they never touch the file.
#include "app.h"
#include "app_search_online.h"

#include "chapters_online.h"
#include "chapters_user.h"

#include <atomic>
#include <memory>
#include <set>
#include <thread>

namespace app {
namespace {

struct Result {
    TrackId id = kNone;
    std::wstring key;  // ChapterKeyOf when asked: a file changed since then isn't the one looked up
    bool manual = false;
    onlinechapters::Found found;
};

std::thread worker;
std::atomic<bool> busy{false};
std::shared_ptr<std::atomic<bool>> cancel;
std::set<std::wstring> asked;  // this session's automatic lookups, by chapter key
bool shuttingDown = false;

onlinechapters::Query QueryFor(TrackId id, bool manual) {
    const Track& t = g_lib[id];
    onlinechapters::Query q;
    q.fileName = g_lib.Path(id);
    q.title = ToUtf8(t.title ? g_lib.Str(t.title) : StemOf(q.fileName));
    q.seconds = t.Duration();
    q.fresh = manual;
    return q;
}

bool Start(TrackId id, bool manual) {
    if (busy) return false;
    if (worker.joinable()) worker.join();
    auto result = std::make_unique<Result>();
    result->id = id;
    result->key = ChapterKeyOf(id);
    result->manual = manual;
    onlinechapters::Query query = QueryFor(id, manual);
    cancel = std::make_shared<std::atomic<bool>>(false);
    busy = true;
    worker = std::thread([query = std::move(query), result = std::move(result), stop = cancel]() mutable {
        onlinechapters::Lookup(query, *stop, result->found);
        if (*stop || !PostMessageW(g.hwnd, WM_APP_CHAPTERS_ONLINE, 0, (LPARAM)result.get())) {
            busy = false;
            return;
        }
        result.release();
    });
    return true;
}

// A track worth asking about: a long one in the library, played from its own file (a CUE track's
// times aren't the file's), with no chapters yet.
bool Lookable(TrackId id) {
    if (id == kNone || !g_lib.Contains(id) || IsSubtrack(g_lib.Path(id))) return false;
    return g_lib[id].Duration() >= onlinechapters::kMinSeconds;
}

}  // namespace

void OnlineChaptersMaybe() {
    if (shuttingDown || !online::Config().chapters || RadioPlaying() || !Lookable(g.playing)) return;
    if (!PlayingChapters().empty() || HasUserChapters(g.playing)) return;
    const std::wstring key = ChapterKeyOf(g.playing);
    if (key.empty() || asked.count(key)) return;
    if (Start(g.playing, false)) asked.insert(key);
}

void FindChaptersOnline(TrackId id) {
    if (!g_lib.Contains(id)) return;
    if (!Lookable(id)) {
        ShowMessage(L"Chapters are looked up for tracks 20 minutes or longer.");
        return;
    }
    if (!online::Config().chapters) {
        if (MessageBoxW(g.hwnd,
                        L"Chapters from YouTube is off, so cordinal hasn't contacted anyone.\n\n"
                        L"It sends the video id in the file's name, or else the track's title, to youtube.com and "
                        L"reads the chapters from the video's description. They're kept in cordinal; the file "
                        L"isn't changed.\n\nTurn it on? It can be changed in Preferences > Online.",
                        L"Find chapters on YouTube", MB_YESNO | MB_ICONQUESTION) != IDYES)
            return;
        if (const Tweak* tweak = FindTweak("online.chapters")) SetTweak(*tweak, 1);
        if (!online::Config().chapters) return;
    }
    if (!Start(id, true)) {
        ShowMessage(L"Still looking for chapters on YouTube.");
        return;
    }
    ShowMessage(L"Looking for chapters on YouTube...");
}

void OnOnlineChaptersMessage(LPARAM lp) {
    std::unique_ptr<Result> result(reinterpret_cast<Result*>(lp));
    busy = false;
    if (worker.joinable()) worker.join();
    if (!result || shuttingDown || !g_lib.Contains(result->id) || ChapterKeyOf(result->id) != result->key) return;
    const auto& found = result->found;
    if (found.chapters.empty()) {
        if (result->manual)
            ShowMessage(found.error.empty() ? L"YouTube has no chapters for this track." : FromUtf8(found.error));
        return;
    }
    // Chapters the user pasted while the lookup ran win; asked by hand, YouTube's replace the file's own.
    if (HasUserChapters(result->id) || (!result->manual && result->id == g.playing && !PlayingChapters().empty()))
        return;
    IniWrite(L"Chapters", result->key.c_str(), userchapters::Encode(found.chapters));
    if (result->id == g.playing) {
        InvalidateWaveformChapters();
        UpdateNowPlaying();
    }
    ShowMessage(L"Found " + std::to_wstring(found.chapters.size()) + L" chapters on YouTube.");
}

void OnlineChaptersCleared(TrackId id) {
    if (!online::Config().chapters || !g_lib.Contains(id)) return;
    onlinechapters::Dismiss(QueryFor(id, false));
}

void OnlineChaptersShutdown() {
    shuttingDown = true;
    if (cancel) *cancel = true;
    if (worker.joinable()) worker.join();
    busy = false;
    MSG pending{};
    while (PeekMessageW(&pending, g.hwnd, WM_APP_CHAPTERS_ONLINE, WM_APP_CHAPTERS_ONLINE, PM_REMOVE))
        delete reinterpret_cast<Result*>(pending.lParam);
}

}  // namespace app
