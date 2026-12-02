// Chapters from YouTube on Linux (chapters_online.h), as app_chapters_online.cpp does on Windows: once
// the playing track's own chapters have been read and it has none, a long track is looked up once a
// session when Preferences > Online > Chapters from YouTube is on. Playback > Jump to chapter > Find
// chapters on YouTube asks by hand, past a cached miss. Found chapters are kept with the pasted ones.
#include "app.h"

#include "chapters_online.h"
#include "chapters_user.h"
#include "peaks.h"
#include "ui_internal.h"

#include <atomic>
#include <memory>
#include <set>
#include <thread>

namespace lx {
namespace {

struct Result {
    TrackId id = kNone;
    std::wstring key;  // the chapter key when asked: a file changed since then isn't the one looked up
    bool manual = false;
    onlinechapters::Found found;
};

std::thread worker;
std::atomic<bool> busy{false};
std::shared_ptr<std::atomic<bool>> cancel;
std::set<std::wstring> asked;  // this session's automatic lookups, by chapter key
bool shuttingDown = false;

std::wstring KeyOf(TrackId id) {
    const Track& t = g_lib[id];
    return PeaksKeyName(g_lib.Path(id), t.fileSize, t.fileTime);
}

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
    result->key = KeyOf(id);
    result->manual = manual;
    onlinechapters::Query query = QueryFor(id, manual);
    cancel = std::make_shared<std::atomic<bool>>(false);
    busy = true;
    worker = std::thread([query = std::move(query), result = std::move(result), stop = cancel]() mutable {
        onlinechapters::Lookup(query, *stop, result->found);
        if (*stop || !PostMessageW(nullptr, WM_APP_CHAPTERS_ONLINE, 0, (LPARAM)result.get())) {
            busy = false;
            return;
        }
        result.release();
    });
    return true;
}

bool Lookable(TrackId id) {
    if (id == kNone || !g_lib.Contains(id) || IsSubtrack(g_lib.Path(id))) return false;
    return g_lib[id].Duration() >= onlinechapters::kMinSeconds;
}

}  // namespace

void OnlineChaptersMaybe() {
    if (shuttingDown || !online::Config().chapters || RadioPlaying() || !Lookable(g.playing)) return;
    // Only once the file's own chapters are known (library_sync.cpp, AcceptChapters).
    if (g.chapterTrack != g.playing || !g.chapters.empty() || HasUserChapters(g.playing)) return;
    const std::wstring key = KeyOf(g.playing);
    if (asked.count(key)) return;
    if (Start(g.playing, false)) asked.insert(key);
}

void FindChaptersOnline(TrackId id) {
    if (!g_lib.Contains(id)) return;
    if (!Lookable(id)) {
        ShowMessage(L"Chapters are looked up for tracks 20 minutes or longer.");
        return;
    }
    if (!online::Config().chapters) {
        if (!Confirm("Chapters from YouTube is off, so cordinal hasn't contacted anyone.\n\n"
                     "It sends the video id in the file's name, or else the track's title, to youtube.com and reads "
                     "the chapters from the video's description. They're kept in cordinal; the file isn't changed.\n\n"
                     "Turn it on? It can be changed in Preferences > Online.",
                     "Find chapters on YouTube"))
            return;
        online::Config().chapters = true;
        SaveSettings();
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
    if (!result || shuttingDown || !g_lib.Contains(result->id) || KeyOf(result->id) != result->key) return;
    const auto& found = result->found;
    if (found.chapters.empty()) {
        if (result->manual)
            ShowMessage(found.error.empty() ? L"YouTube has no chapters for this track." : FromUtf8(found.error));
        return;
    }
    // Chapters the user pasted while the lookup ran win; asked by hand, YouTube's replace the file's own.
    const bool playing = result->id == g.playing && g.chapterTrack == g.playing;
    if (HasUserChapters(result->id) || (!result->manual && playing && !g.chapters.empty())) return;
    g.settings.userChapters[result->key] = userchapters::Encode(found.chapters);
    SaveSettings();
    if (playing) {
        g.chapters = found.chapters;
        g.redraw = true;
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
}

}  // namespace lx
