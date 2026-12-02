// Classic iPod and Rockbox sync on Linux, matching Windows' Library > Sync to iPod. Detection,
// database/folder sync, and .scrobbler.log import are the portable src/ipod code; this file owns
// the worker, the device choice and the SDL status/error reporting. Mounted players are ordinary
// folders on Linux.
#include "ui_internal.h"
#include "ipod.h"
#include "playlog.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdlib>
#include <exception>
#include <memory>
#include <string_view>
#include <unordered_map>

namespace lx {
namespace {

struct Progress {
    size_t done = 0, total = 0;
    std::wstring title;
};

std::thread worker;
std::atomic<bool> cancel{false};
bool syncing = false;
bool stopping = false;
std::vector<ipod::Device> detected;

std::string LowerFold(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::wstring Size(uint64_t bytes) {
    wchar_t text[32];
    if (bytes >= 1000000000ull) swprintf_s(text, L"%.1f GB", bytes / 1e9);
    else if (bytes >= 1000000ull) swprintf_s(text, L"%.0f MB", bytes / 1e6);
    else swprintf_s(text, L"%.0f KB", bytes / 1e3);
    return text;
}

std::vector<ipod::SourceTrack> CaptureTracks() {
    std::vector<TrackId> ids = SelectedTracks();
    if (ids.empty()) ids = Active().items;
    std::vector<ipod::SourceTrack> tracks;
    tracks.reserve(ids.size());
    for (TrackId id : ids) {
        if (!g_lib.Contains(id)) continue;
        const Track& track = g_lib[id];
        ipod::SourceTrack item;
        item.path = g_lib.Path(id);
        item.title = ToUtf8(track.title ? g_lib.Str(track.title) : StemOf(g_lib.Str(track.file)));
        item.artist = ToUtf8(track.artist ? g_lib.Str(track.artist) : L"");
        item.album = ToUtf8(track.album ? g_lib.Str(track.album) : L"");
        item.albumArtist = ToUtf8(track.albumArtist ? g_lib.Str(track.albumArtist) : L"");
        item.genre = ToUtf8(track.genre ? g_lib.Str(track.genre) : L"");
        item.composer = ToUtf8(track.composer ? g_lib.Str(track.composer) : L"");
        item.size = track.fileSize;
        item.durationMs = track.durationMs;
        const std::string_view date = g_lib.View(track.date);
        if (date.size() >= 4)
            item.year = (uint32_t)std::clamp(std::atoi(std::string(date.substr(0, 4)).c_str()), 0, 9999);
        item.trackNo = track.trackNo;
        item.discNo = track.disc;
        item.bitrate = track.bitrate;
        item.sampleRate = (uint16_t)std::min<uint32_t>(track.sampleRate, 65535);
        item.playCount = track.playCount;
        item.skipCount = track.skipCount;
        item.rating = track.rating;
        item.missing = (track.flags & Track::kMissing) != 0;
        item.protectedFile = ipod::IsProtectedAudio(item.path);
        item.audiobook = ExtOf(item.path) == L"m4b";
        tracks.push_back(std::move(item));
    }
    return tracks;
}

void ImportScrobblerIfRequested(const ipod::Device& device) {
    if (!device.hasScrobblerLog) return;
    const auto entries = ipod::ReadScrobblerLog(device.mountpoint);
    if (entries.empty()) return;

    std::unordered_map<std::string, std::vector<TrackId>> byKey;
    byKey.reserve(g_lib.Count());
    for (TrackId id = 0; id < g_lib.Count(); ++id) {
        if (!g_lib.Contains(id)) continue;
        const Track& t = g_lib[id];
        if (!t.title) continue;
        std::string key = LowerFold(g_lib.View(t.artist));
        key.push_back('\0');
        key += LowerFold(g_lib.View(t.title));
        byKey[std::move(key)].push_back(id);
    }

    struct Matched {
        TrackId id;
        uint32_t timestamp;
        uint32_t durationSec;
        bool skipped;
    };
    const auto& existing = PlayLog();
    std::vector<Matched> toImport;
    for (const ipod::ScrobbleEntry& entry : entries) {
        std::string key = LowerFold(entry.artist);
        key.push_back('\0');
        key += LowerFold(entry.title);
        auto it = byKey.find(key);
        if (it == byKey.end()) continue;
        TrackId best = it->second.front();
        if (it->second.size() > 1 && !entry.album.empty()) {
            const std::string wantAlbum = LowerFold(entry.album);
            for (TrackId candidate : it->second) {
                if (LowerFold(g_lib.View(g_lib[candidate].album)) == wantAlbum) {
                    best = candidate;
                    break;
                }
            }
        }
        const bool dup = std::any_of(existing.begin(), existing.end(), [&](const PlayEvent& e) {
            const int64_t diff = static_cast<int64_t>(e.time) - static_cast<int64_t>(entry.timestamp);
            return e.id == best && diff >= -5 && diff <= 5;
        });
        if (!dup) toImport.push_back({best, entry.timestamp, entry.durationSec, entry.skipped});
    }
    if (toImport.empty()) return;

    size_t plays = 0, skips = 0;
    for (const Matched& m : toImport) (m.skipped ? skips : plays)++;
    std::string prompt = "Import " + std::to_string(plays) + (plays == 1 ? " play" : " plays");
    if (skips) prompt += " and " + std::to_string(skips) + (skips == 1 ? " skip" : " skips");
    prompt += " from .scrobbler.log on " + ToUtf8(device.name.empty() ? device.mountpoint : device.name) +
              "?\n\n.scrobbler.log will be renamed to .scrobbler.log.imported.";
    if (!Confirm(prompt.c_str(), "Import Rockbox plays")) return;

    for (const Matched& m : toImport) {
        Track& t = g_lib[m.id];
        LogPlay(m.id, m.timestamp, static_cast<double>(m.durationSec), !m.skipped, m.skipped);
        if (m.skipped) {
            ++t.skipCount;
        } else {
            ++t.playCount;
            if (m.timestamp > t.lastPlayed) t.lastPlayed = m.timestamp;
        }
    }
    g.libraryDirty = true;
    RebuildRows();
    g.redraw = true;
    ipod::ArchiveScrobblerLog(device.mountpoint);
}

void BeginSync(ipod::Device device, bool initialize, bool rockbox) {
    if (syncing) return;
    auto tracks = CaptureTracks();
    if (tracks.empty()) {
        ShowMessage(L"Nothing to sync.");
        return;
    }
    ipod::SyncOptions options;
    options.initializeIfNeeded = initialize;
    options.rockbox = rockbox;
    if (rockbox) {
        const Playlist& active = Active();
        if (active.kind != PlaylistKind::Library && !active.name.empty()) {
            options.playlistName = ToUtf8(active.name);
        }
    }
    syncing = true;
    cancel = false;
    if (worker.joinable()) worker.join();
    const std::wstring name = device.name.empty() ? device.mountpoint : device.name;
    ShowMessage(L"Syncing " + std::to_wstring(tracks.size()) + L" songs to " + name + L"...");
    worker = std::thread([mount = device.mountpoint, options = std::move(options), tracks = std::move(tracks)]() mutable {
        auto* result = new ipod::SyncResult;
        try {
            *result = ipod::Sync(tracks, mount, options, [](size_t done, size_t total, const std::wstring& title) {
                auto* progress = new Progress{done, total, title};
                if (!PostMessageW(nullptr, WM_APP_IPOD, 0, (LPARAM)progress)) {
                    delete progress;
                    return false;
                }
                return !cancel.load();
            });
        } catch (const std::exception& exception) {
            result->errors.push_back(exception.what());
        }
        PostMessageW(nullptr, WM_APP_IPOD, 1, (LPARAM)result);
    });
}

void ChooseDevice(const ipod::Device& device) {
    if (device.rockbox) {
        ImportScrobblerIfRequested(device);
        BeginSync(device, false, true);
        return;
    }
    if (!device.classic) {
        ShowMessage(L"This is an iOS or SQLite iPod; its music database cannot be written by cordinal.");
        return;
    }
    bool initialize = false;
    if (!device.initialized) {
        if (!Confirm("This iPod has no iTunes database yet. Write a new one?\n\nDo this only for an iPod whose database "
                     "was erased or never created. Existing files are not indexed by it.",
                     "Sync to iPod"))
            return;
        initialize = true;
    }
    BeginSync(device, initialize, false);
}

}  // namespace

bool IpodBusy() { return syncing; }

void StartIpodSync() {
    if (syncing) return;
    try {
        detected = ipod::Detect();
    } catch (const std::exception& exception) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Sync to iPod", exception.what(), g.window);
        return;
    }
    if (detected.empty()) {
        ShowMessage(L"No iPod or Rockbox player found. Connect one with iPod_Control or .rockbox mounted.");
        return;
    }
    if (detected.size() == 1) {
        ChooseDevice(detected.front());
        return;
    }
    std::vector<std::string> labels;
    for (const auto& device : detected) {
        std::string label = ToUtf8(device.name);
        if (device.rockbox) label += " (Rockbox)";
        label += "  " + ToUtf8(device.mountpoint);
        labels.push_back(std::move(label));
    }
    OpenChoice(100, 100, labels, 0, [](int index) {
        if (index >= 0 && index < (int)detected.size()) ChooseDevice(detected[(size_t)index]);
    });
}

void CancelIpodSync() {
    if (!syncing) return;
    cancel = true;
    ShowMessage(L"Cancelling the iPod sync after the current file...");
}

void OnIpodMessage(WPARAM wp, LPARAM lp) {
    if (!wp) {
        std::unique_ptr<Progress> progress(reinterpret_cast<Progress*>(lp));
        if (syncing && progress)
            ShowMessage(L"Syncing " + std::to_wstring(progress->done + 1) + L" of " +
                        std::to_wstring(progress->total) + L": " + progress->title);
        return;
    }
    if (worker.joinable()) worker.join();
    std::unique_ptr<ipod::SyncResult> result(reinterpret_cast<ipod::SyncResult*>(lp));
    syncing = false;
    if (!result || stopping) return;
    size_t skipped = result->skippedExisting + result->skippedMissing + result->skippedProtected +
                     result->skippedUnsupported + result->failed;
    std::wstring text;
    if (result->rockbox) {
        text = result->added
                   ? L"Synced " + std::to_wstring(result->added) + (result->added == 1 ? L" song" : L" songs") +
                         L" to Music/"
                   : L"Nothing new was copied";
        if (result->playlistWritten) text += L"; updated playlist";
    } else if (result->databaseWritten) {
        text = L"Synced " + std::to_wstring(result->added) + (result->added == 1 ? L" song" : L" songs");
    } else if (result->added) {
        text = L"Copied " + std::to_wstring(result->added) + L" songs, but the database was not written";
    } else {
        text = L"Nothing was added";
    }
    if (result->bytesCopied) text += L" (" + Size(result->bytesCopied) + L")";
    if (skipped) text += L"; skipped " + std::to_wstring(skipped);
    if (result->cancelled) text += L"; cancelled";
    text += L".";
    if (!result->errors.empty()) {
        std::string detail = ToUtf8(text) + "\n\n" + std::to_string(result->errors.size()) + " problem(s):\n\n";
        for (size_t i = 0; i < result->errors.size() && i < 8; ++i) detail += result->errors[i] + "\n";
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_WARNING, "Sync to iPod", detail.c_str(), g.window);
    }
    ShowMessage(text);
    PlaySfx(result->errors.empty() ? Sfx::Organized : Sfx::Oops);
}

void StopIpod() {
    stopping = true;
    cancel = true;
    if (worker.joinable()) worker.join();
}

}  // namespace lx
