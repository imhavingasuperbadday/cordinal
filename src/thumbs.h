// Album art thumbnails for the library views, decoded on worker threads.
//
// Each successful thumbnail is cached on disk as a small JPEG, keyed
// by the caller's key (path + file time), so a library's covers are decoded once, not on every
// scroll or start. Misses are not persisted: files may be temporarily unavailable or gain a cover.
// The newest requests are served first: whatever is on screen right now.
#pragma once
#include "art.h"

#include <windows.h>

#include <condition_variable>
#include <deque>
#include <mutex>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <vector>

// `img` as JPEG bytes, or empty when it is empty or could not be encoded. Requires COM.
std::string JpegBytes(const ArtImage& img);

struct ThumbResult {
    uint64_t key = 0;
    int size = 0;
    ArtImage image;  // empty: the track has no art
};

class ThumbLoader {
public:
    ~ThumbLoader() { Stop(); }
    // A payload-free message wakes the UI, which drains TakeResult(). At most two completed
    // images wait here (one in reduced memory mode); decoded images cannot accumulate in the
    // Windows message queue. Reduced mode also halves the pending request limit.
    // The `threads` workers start with the first Request, not here.
    void Start(HWND notify, UINT msg, std::wstring cacheDir, int threads = 2, bool reducedMemory = false);
    void Stop();
    void Request(uint64_t key, const std::wstring& mediaPath, int size);
    std::unique_ptr<ThumbResult> TakeResult();
    struct MemoryUsage { size_t pending, ready, readyBytes, workers; };
    MemoryUsage Memory() const;
    void DropPending();  // e.g. after the view jumped somewhere else
    // Queue limits only: keeps workers running so compact/mini switches do not join a decode.
    void SetReducedMemory(bool reduced);
    // Deletes the cached thumbnails of `key` at every size: its cover changed without its file
    // changing (a cover.jpg was saved next to it).
    void Forget(uint64_t key);
    static uint64_t Key(const std::wstring& path, uint64_t fileTime);

private:
    struct Job {
        uint64_t key;
        std::wstring path;
        int size;
        uint64_t generation;
    };
    void Run();
    void WroteCacheFile(uint64_t bytes);  // keeps the disk cache under its budget, on a worker
    std::wstring CacheFile(uint64_t key, int size, const wchar_t* ext) const;

    HWND notify_ = nullptr;
    UINT msg_ = 0;
    std::wstring dir_;
    std::vector<std::thread> threads_;
    std::vector<std::thread::id> exited_;
    size_t activeWorkers_ = 0;
    mutable std::mutex mx_;
    std::condition_variable cv_;
    std::deque<Job> jobs_;                             // pending requests, newest first when taken
    std::deque<std::unique_ptr<ThumbResult>> results_; // completed images waiting for the UI
    std::set<std::pair<uint64_t, int>> active_;        // (key, size) queued or ready, to dedupe
    uint64_t generation_ = 0;                          // bumped to invalidate in-flight work
    bool quit_ = false;
    size_t pendingLimit_ = 128, readyLimit_ = 2;
    int threadCount_ = 0;  // workers to start with the first request
    bool pruned_ = false;  // the one cache listing happens on the first worker, not at Start
    uint64_t cacheBytes_ = 0;  // what the cache folder should hold, from the last listing
};
