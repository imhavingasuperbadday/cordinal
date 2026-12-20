// File-menu backup, restore and statistics import. Workers own snapshots; the UI reviews folder
// mappings and import counts before any live state changes. Profile replacement waits for shutdown.
#include "app.h"
#include "backup.h"
#include "playlog.h"
#include <set>

namespace app {
namespace {
enum class Operation { Backup, Restore, Statistics, Review, Stage, Apply };
struct Result {
    Operation operation;
    std::wstring folder, error, stage, sourceLabel;
    LibraryArchive data;
    std::string settings;
    std::vector<migration::Statistics> statistics;
    std::vector<migration::ImportedPlaylist> playlists;
    std::vector<migration::ImportedPlay> plays;
    std::vector<migration::PathMap> maps;
    size_t unlocated = 0, missing = 0;
};
struct TrackStatBackup {
    std::wstring path;
    uint32_t playCount = 0, skipCount = 0, added = 0, firstPlayed = 0, lastPlayed = 0;
    uint8_t rating = 0;
};
struct CreatedPlaylistBackup {
    uint64_t identity = 0;
    std::wstring name;
};
struct MigrationUndo {
    uint64_t when = 0;
    std::wstring description;
    std::vector<TrackStatBackup> tracks;
    std::vector<CreatedPlaylistBackup> createdPlaylists;
    bool hadPlayLog = false;
    std::vector<PlayEvent> playLog;
} migrationUndo;
std::thread worker;
std::atomic<bool> cancel{false};
bool busy = false, stopping = false;
std::wstring restoreStage;
struct Window {
    HWND hwnd = nullptr, hint = nullptr, list = nullptr, change = nullptr, go = nullptr, close = nullptr;
    std::unique_ptr<Result> result;
    bool reviewed = false;
} b;

std::wstring Absolute(const std::wstring& path) {
    wchar_t full[32768];
    DWORD n = GetFullPathNameW(path.c_str(), (DWORD)std::size(full), full, nullptr);
    return n && n < std::size(full) ? std::wstring(full) : std::wstring();
}

std::wstring PickFolder(const wchar_t* title, HWND owner) {
    ComPtr<IFileOpenDialog> dialog;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))))
        return {};
    DWORD options = 0;
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    dialog->SetTitle(title);
    ComPtr<IShellItem> item;
    PWSTR raw = nullptr;
    if (FAILED(dialog->Show(owner)) || FAILED(dialog->GetResult(&item)) ||
        FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &raw)))
        return {};
    std::wstring path = raw;
    CoTaskMemFree(raw);
    return path;
}

void Start(std::function<Result*()> job) {
    if (worker.joinable()) worker.join();
    cancel = false;
    busy = true;
    stopping = false;
    if (b.hwnd) {
        EnableWindow(b.go, FALSE);
        EnableWindow(b.change, FALSE);
    }
    HWND owner = g.hwnd;
    worker = std::thread([owner, job = std::move(job)] {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        Result* result = nullptr;
        try {
            result = job();
        } catch (...) {
            result = new Result{Operation::Backup};
            result->error = L"Couldn't finish the backup operation.";
        }
        CoUninitialize();
        if (!PostMessageW(owner, WM_APP_BACKUP, 0, (LPARAM)result)) delete result;
    });
}

void Populate() {
    ListView_DeleteAllItems(b.list);
    if (!b.result) return;
    for (size_t i = 0; i < b.result->maps.size(); ++i) {
        const auto& map = b.result->maps[i];
        LVITEMW item{};
        item.mask = LVIF_TEXT;
        item.iItem = (int)i;
        item.pszText = const_cast<wchar_t*>(map.from.c_str());
        ListView_InsertItem(b.list, &item);
        ListView_SetItemText(b.list, (int)i, 1, const_cast<wchar_t*>(map.to.c_str()));
    }
    if (!b.result->maps.empty())
        ListView_SetItemState(b.list, 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
}

void Roots(Result& r) {
    std::set<std::wstring> dirs;
    if (r.operation == Operation::Restore) {
        std::string profile;
        if (backup::ReadBytes(r.folder + L"\\profile-path.txt", profile, 65536) && !profile.empty())
            r.maps.push_back({FromUtf8(profile), Absolute(g.dataDir)});
        // Use the original watched folders before deriving roots for playlist-only tracks.
        auto ini = r.folder + L"\\profile\\settings.ini";
        wchar_t value[32768];
        GetPrivateProfileStringW(L"Library", L"Folders", L"", value, (DWORD)std::size(value), ini.c_str());
        std::wstring roots = value;
        for (size_t at = 0; at < roots.size();) {
            size_t end = std::min(roots.find(L'|', at), roots.size());
            if (end > at) r.maps.push_back({roots.substr(at, end - at), roots.substr(at, end - at)});
            at = end + 1;
        }
        for (TrackId id = 0; id < r.data.library.Count(); ++id)
            dirs.insert(DirectoryOf(r.data.library.Path(id)));
    } else
        for (const auto& s : r.statistics)
            dirs.insert(DirectoryOf(s.path));
    // Consecutive folders on a drive share the longest directory prefix. The result is an
    // editable location, never a filename guess that could join two different songs.
    std::vector<std::wstring> extra;
    for (const auto& dir : dirs) {
        if (dir.empty()) continue;
        bool covered = false;
        for (const auto& m : r.maps)
            if (PathIsUnder(dir + L"\\", m.from)) {
                covered = true;
                break;
            }
        if (covered) continue;
        if (!extra.empty()) {
            auto common = extra.back();
            while (common.size() > 3 && !PathIsUnder(dir + L"\\", common))
                common = DirectoryOf(common);
            // Never collapse unrelated folders to a bare drive root such as C:\.
            if (common.size() > 3 && PathIsUnder(dir + L"\\", common)) {
                extra.back() = common;
                continue;
            }
        }
        extra.push_back(dir);
    }
    for (auto& dir : extra)
        r.maps.push_back({dir, dir});
}

std::wstring Summary(const Result& r) {
    if (r.operation == Operation::Restore || r.operation == Operation::Review)
        return std::to_wstring(r.data.library.Count()) + L" songs, " +
               std::to_wstring(r.data.playlists.size()) + L" playlists, " +
               std::to_wstring(r.data.log.size()) + L" listening events. " + std::to_wstring(r.missing) +
               L" music files unavailable at the chosen locations; their data is kept.\r\n"
               L"Music is not included. Packs, soundfonts and settings are restored. Reconnect scrobbling services "
               L"and pair browser devices again.";
    const auto plan = migration::PlanStatistics(g_lib, r.statistics, r.maps);
    const auto plPlans = migration::PlanPlaylists(g_lib, r.playlists, r.maps);
    const auto playPlan = migration::PlanPlayLog(g_lib, r.plays, r.maps);
    size_t plCount = 0, plTracks = 0;
    for (const auto& p : plPlans) {
        if (!p.tracks.empty()) {
            ++plCount;
            plTracks += p.tracks.size();
        }
    }
    std::wstring s = std::to_wstring(plan.matched.size()) + L" songs matched, " +
                     std::to_wstring(plan.unmatched + r.unlocated) + L" unmatched, " +
                     std::to_wstring(plan.conflicts) + L" rating conflicts or duplicate records.";
    if (!r.playlists.empty())
        s += L" " + std::to_wstring(plCount) + L" playlists (" + std::to_wstring(plTracks) + L" tracks found).";
    if (!r.plays.empty())
        s += L" " + std::to_wstring(playPlan.events.size()) + L" listening events matched.";
    s += L"\r\nKeep higher counts, earliest first-play dates and existing ratings. ";
    s += r.plays.empty() ? L"No listening events are invented. "
                         : L"Timestamped listens are merged without duplicates. ";
    s += L"A backup of the current profile is saved first, and you can undo with Ctrl+Z.";
    return s;
}

void Review() {
    if (!b.result || busy) return;
    if (b.result->operation == Operation::Statistics) {
        SetWindowTextW(b.hint, Summary(*b.result).c_str());
        SetWindowTextW(b.go, L"Import statistics");
        b.reviewed = true;
        return;
    }
    auto r = std::shared_ptr<Result>(b.result.release());
    r->operation = Operation::Review;
    ShowMessage(L"Checking the backup's new music locations...");
    Start([r] {
        auto out = new Result{Operation::Review};
        if (!migration::RemapLibrary(r->data, r->maps, r->error)) {
            out->error = r->error;
            return out;
        }
        r->settings = backup::RemapSettings(r->settings, r->maps);
        r->missing = 0;
        for (TrackId id = 0; id < r->data.library.Count(); ++id) {
            if (cancel) {
                out->error = L"Restore review cancelled.";
                return out;
            }
            auto path = r->data.library.Path(id);
            std::wstring real;
            int index;
            if (SplitSubtrack(path, real, index)) path = real;
            auto attributes = GetFileAttributesW(path.c_str());
            if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY))
                ++r->missing;
        }
        *out = std::move(*r);
        return out;
    });
}

void Apply() {
    if (!b.result || busy) return;
    if (!b.reviewed) {
        Review();
        return;
    }
    if (b.result->operation == Operation::Statistics) {
        auto plan = migration::PlanStatistics(g_lib, b.result->statistics, b.result->maps);
        auto plPlans = migration::PlanPlaylists(g_lib, b.result->playlists, b.result->maps);
        auto playPlan = migration::PlanPlayLog(g_lib, b.result->plays, b.result->maps);
        bool anyPlaylist = false;
        for (const auto& p : plPlans)
            if (!p.tracks.empty()) anyPlaylist = true;
        if (plan.matched.empty() && !anyPlaylist && playPlan.events.empty()) {
            ShowMessage(L"No songs matched. Add the music to your library and check the folder locations.");
            return;
        }
        auto r = std::shared_ptr<Result>(b.result.release());
        const auto profile = Absolute(g.dataDir);
        r->folder = profile + L".before-statistics-" + std::to_wstring(UnixNow());
        std::string settings;
        if (!SaveBackupSettings(settings)) {
            b.result.reset(new Result(std::move(*r)));
            ShowMessage(L"Couldn't read current settings.");
            return;
        }
        auto snapshot = std::make_shared<LibraryArchive>(CaptureLibraryArchive(g.playlists));
        ShowMessage(L"Saving a backup before importing statistics...");
        Start([r, snapshot, profile, settings] {
            auto out = new Result{Operation::Apply};
            if (backup::Create(r->folder, profile, settings, *snapshot, cancel, out->error)) {
                out->folder = r->folder;
                out->sourceLabel = r->sourceLabel;
                out->statistics = std::move(r->statistics);
                out->playlists = std::move(r->playlists);
                out->plays = std::move(r->plays);
                out->maps = std::move(r->maps);
            }
            return out;
        });
    } else {
        const std::wstring text =
            Summary(*b.result) + L"\r\n\r\nThis replaces the current profile at " + Absolute(g.dataDir) +
            L" and restarts cordinal. The entire previous profile is kept beside it in a "
            L".before-restore folder. Continue?";
        if (MessageBoxW(b.hwnd, text.c_str(), L"Restore backup", MB_OKCANCEL | MB_ICONQUESTION) != IDOK)
            return;
        auto r = std::shared_ptr<Result>(b.result.release());
        const auto profile = Absolute(g.dataDir);
        ShowMessage(L"Preparing the restored profile...");
        Start([r, profile] {
            auto out = new Result{Operation::Stage};
            backup::Stage(r->folder, profile, r->settings, r->data, cancel, out->stage, out->error);
            return out;
        });
    }
}

LRESULT CALLBACK Proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        b.hwnd = h;
        auto make = [&](const wchar_t* cls, const wchar_t* text, DWORD style, int id) {
            HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, h,
                                     (HMENU)(INT_PTR)id, g.inst, nullptr);
            SendMessageW(c, WM_SETFONT, (WPARAM)g.font, TRUE);
            return c;
        };
        b.hint = make(
            WC_STATICW,
            L"Select a music folder and choose its location on this computer, then review the result.", 0, 0);
        b.list = make(WC_LISTVIEWW, L"", LVS_REPORT | LVS_SINGLESEL | WS_TABSTOP, 100);
        ListView_SetExtendedListViewStyle(b.list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
        LVCOLUMNW col{};
        col.mask = LVCF_TEXT | LVCF_WIDTH;
        col.cx = S(310);
        col.pszText = const_cast<wchar_t*>(L"Original folder");
        ListView_InsertColumn(b.list, 0, &col);
        col.pszText = const_cast<wchar_t*>(L"Location on this computer");
        ListView_InsertColumn(b.list, 1, &col);
        for (HWND c : {b.list, ListView_GetHeader(b.list)})
            ApplyControlTheme(c, g.dark);
        ListView_SetBkColor(b.list, Ref(P().surface2));
        ListView_SetTextBkColor(b.list, Ref(P().surface2));
        ListView_SetTextColor(b.list, TextColor());
        b.change = make(WC_BUTTONW, L"Change location...", WS_TABSTOP, 101);
        b.go = make(WC_BUTTONW, L"Review", WS_TABSTOP | BS_DEFPUSHBUTTON, IDOK);
        b.close = make(WC_BUTTONW, L"Cancel", WS_TABSTOP, IDCANCEL);
        for (HWND c : {b.change, b.go, b.close})
            ApplyControlTheme(c, g.dark);
        ApplyWindowTheme(h, P());
        Populate();
        return 0;
    }
    case WM_SIZE: {
        RECT r;
        GetClientRect(h, &r);
        int pad = S(12), width = r.right - pad * 2;
        MoveWindow(b.hint, pad, pad, width, S(98), TRUE);
        MoveWindow(b.list, pad, S(118), width, std::max(S(80), (int)r.bottom - S(170)), TRUE);
        MoveWindow(b.change, pad, r.bottom - S(40), S(142), S(28), TRUE);
        MoveWindow(b.go, r.right - S(256), r.bottom - S(40), S(150), S(28), TRUE);
        MoveWindow(b.close, r.right - S(96), r.bottom - S(40), S(84), S(28), TRUE);
        return 0;
    }
    case WM_COMMAND:
        if (LOWORD(wp) == IDCANCEL) {
            if (busy)
                cancel = true;
            else
                DestroyWindow(h);
        } else if (LOWORD(wp) == IDOK)
            Apply();
        else if (LOWORD(wp) == 101 && b.result && !busy && !b.reviewed) {
            int row = ListView_GetNextItem(b.list, -1, LVNI_SELECTED);
            if (row >= 0 && row < (int)b.result->maps.size()) {
                auto folder = PickFolder(L"Choose this music folder's new location", b.hwnd);
                if (!folder.empty()) {
                    b.result->maps[row].to = folder;
                    Populate();
                }
            }
        }
        return 0;
    case WM_CLOSE:
        if (busy)
            cancel = true;
        else
            DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        b.hwnd = nullptr;
        b.result.reset();
        b.reviewed = false;
        return 0;
    case WM_ERASEBKGND: {
        RECT r;
        GetClientRect(h, &r);
        FillRect((HDC)wp, &r, g.surfaceBrush);
        return 1;
    }
    case WM_CTLCOLORSTATIC:
        return SurfaceControlColor((HDC)wp, TextColor());
    case WM_GETMINMAXINFO:
        ((MINMAXINFO*)lp)->ptMinTrackSize = {S(620), S(360)};
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

void Open(std::unique_ptr<Result> result) {
    if (b.hwnd) DestroyWindow(b.hwnd);
    Roots(*result);
    b.result = std::move(result);
    b.reviewed = false;
    RegisterAppClass(L"CordinalBackup", Proc);
    OpenPlayerView(L"CordinalBackup", b.result->operation == Operation::Statistics ? L"Import playback statistics"
                                                                 : L"Restore backup", 680, 390);
    ShowWindow(b.hwnd, SW_SHOW);
    SetFocus(b.list);
    if (b.result && b.result->operation == Operation::Statistics && b.result->maps.empty()) Review();
}
} // namespace

bool BackupDialogMessage(MSG* msg) { return b.hwnd && IsDialogMessageW(b.hwnd, msg); }
bool CanUndoMigration(std::wstring& description) {
    if (migrationUndo.tracks.empty() && migrationUndo.createdPlaylists.empty() && !migrationUndo.hadPlayLog) return false;
    description = migrationUndo.description;
    return true;
}
uint64_t NewestMigrationTime() {
    return (migrationUndo.tracks.empty() && migrationUndo.createdPlaylists.empty() && !migrationUndo.hadPlayLog) ? 0 : migrationUndo.when;
}
void UndoLastMigration() {
    if (migrationUndo.tracks.empty() && migrationUndo.createdPlaylists.empty() && !migrationUndo.hadPlayLog) return;
    for (const auto& s : migrationUndo.tracks) {
        TrackId id = g_lib.Find(s.path);
        if (id == kInvalidTrack) continue;
        Track& t = g_lib[id];
        t.playCount = s.playCount;
        t.skipCount = s.skipCount;
        t.added = s.added;
        t.firstPlayed = s.firstPlayed;
        t.lastPlayed = s.lastPlayed;
        t.rating = s.rating;
    }
    for (const auto& created : migrationUndo.createdPlaylists) {
        for (int i = (int)g.playlists.size() - 1; i >= 0; --i) {
            if (g.playlists[i].kind == PlaylistKind::Static &&
                (created.identity ? g.playlists[i].identity == created.identity : g.playlists[i].name == created.name)) {
                g.playlists.erase(g.playlists.begin() + i);
                if (g.active >= (int)g.playlists.size()) g.active = std::max(0, (int)g.playlists.size() - 1);
                break;
            }
        }
    }
    if (migrationUndo.hadPlayLog) SetPlayLog(std::move(migrationUndo.playLog));
    if (!migrationUndo.tracks.empty()) g_lib.Touch();
    const std::wstring desc = migrationUndo.description;
    migrationUndo = {};
    g.dirty = true;
    g.statsDirty = true;
    SaveLibraryNow();
    RefreshTabs();
    RebuildView(true);
    ShowMessage(L"Undid " + desc + L".");
}
bool BackupBusy() { return busy; }
void CancelBackup() {
    cancel = true;
    ShowMessage(L"Cancelling the backup operation...");
}
std::wstring BackupStatus() {
    return busy ? cancel ? L"Cancelling backup..." : L"Backup or migration in progress..." : L"";
}

void BackUpProfile() {
    if (busy || b.hwnd) {
        ShowMessage(L"Finish or cancel the current backup operation first.");
        return;
    }
    auto parent = PickFolder(L"Choose where to save the backup", g.hwnd);
    if (parent.empty()) return;
    std::string settings;
    if (!SaveBackupSettings(settings)) {
        ShowMessage(L"Couldn't read settings.ini. The backup wasn't started.");
        return;
    }
    auto data = std::make_shared<LibraryArchive>(CaptureLibraryArchive(g.playlists));
    const auto folder = parent + L"\\cordinal-backup-" + std::to_wstring(UnixNow());
    const auto profile = Absolute(g.dataDir);
    ShowMessage(L"Backing up playlists, statistics, history and settings...");
    Start([data, settings, folder, profile] {
        auto r = new Result{Operation::Backup};
        r->folder = folder;
        backup::Create(folder, profile, settings, *data, cancel, r->error);
        return r;
    });
}

void RestoreProfile() {
    if (busy || b.hwnd) {
        ShowMessage(L"Finish or cancel the current backup operation first.");
        return;
    }
    auto folder = PickFolder(L"Choose the cordinal backup folder", g.hwnd);
    if (folder.empty()) return;
    ReviewBackupFolder(folder);
}

void ReviewBackupFolder(const std::wstring& folder) {
    if (busy || b.hwnd) return;
    ShowMessage(L"Validating the backup...");
    Start([folder] {
        auto r = new Result{Operation::Restore};
        r->folder = folder;
        if (backup::Read(folder, r->data, r->settings, r->error) &&
            r->settings.starts_with("# cordinal settings\n"))
            r->error = L"This backup contains Linux settings. Restore it with the Linux player; its "
                       L"statistics.csv can be imported here.";
        return r;
    });
}

void ImportPlaybackStatistics() {
    if (busy || b.hwnd) {
        ShowMessage(L"Finish or cancel the current backup operation first.");
        return;
    }
    ComPtr<IFileOpenDialog> dialog;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))))
        return;
    COMDLG_FILTERSPEC filter[] = {
        {L"All supported exports (*.xml;*.csv;*.tsv;*.txt;*.xspf;*.json)", L"*.xml;*.csv;*.tsv;*.txt;*.xspf;*.json"},
        {L"Spotify Streaming History (*.json)", L"*.json"},
        {L"iTunes / Apple Music Library (*.xml)", L"*.xml"},
        {L"foobar2000 Playback Statistics (*.xml)", L"*.xml"},
        {L"MusicBee Library / Playlist (*.xml;*.csv;*.tsv;*.txt;*.xspf)", L"*.xml;*.csv;*.tsv;*.txt;*.xspf"},
        {L"cordinal Statistics & History (*.csv)", L"*.csv"},
    };
    dialog->SetFileTypes((UINT)std::size(filter), filter);
    dialog->SetTitle(L"Import playback statistics & playlists");
    ComPtr<IShellItem> item;
    PWSTR raw = nullptr;
    if (FAILED(dialog->Show(g.hwnd)) || FAILED(dialog->GetResult(&item)) ||
        FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &raw)))
        return;
    std::wstring file = raw;
    CoTaskMemFree(raw);
    ShowMessage(L"Reading playback statistics...");
    Start([file] {
        auto r = new Result{Operation::Statistics};
        r->sourceLabel = FileNameOf(file);
        std::string bytes;
        if (!backup::ReadBytes(file, bytes)) {
            r->error = L"Couldn't read the selected export file.";
            return r;
        }
        if (ExtOf(file) == L"xml" && bytes.find("<PlaybackStatistics") != bytes.npos) {
            migration::ReadFoobarStatistics(file, r->statistics, r->unlocated, r->error);
            return r;
        }
        migration::ImportBundle bundle;
        migration::ImportFormat format = migration::ImportFormat::Unknown;
        if (migration::ReadImportBytes(bytes, ToUtf8(StemOf(file)), bundle, format, r->error)) {
            r->statistics = std::move(bundle.statistics);
            r->playlists = std::move(bundle.playlists);
            r->plays = std::move(bundle.plays);
            r->unlocated = bundle.unlocated;
        }
        return r;
    });
}

void PreviewImportedStatistics(const std::wstring& sourceLabel, migration::ImportBundle bundle) {
    if (busy || b.hwnd) {
        ShowMessage(L"Finish or cancel the current backup operation first.");
        return;
    }
    auto r = std::make_unique<Result>();
    r->operation = Operation::Statistics;
    r->sourceLabel = sourceLabel;
    r->statistics = std::move(bundle.statistics);
    r->playlists = std::move(bundle.playlists);
    r->plays = std::move(bundle.plays);
    r->unlocated = bundle.unlocated;
    Open(std::move(r));
}

void OnBackupMessage(LPARAM lp) {
    std::unique_ptr<Result> r((Result*)lp);
    if (worker.joinable()) worker.join();
    busy = false;
    if (stopping) return;
    if (cancel) {
        if (b.hwnd) DestroyWindow(b.hwnd);
        ShowMessage(L"Backup operation cancelled.");
        return;
    }
    if (!r->error.empty()) {
        ShowMessage(r->error);
        if (b.hwnd) DestroyWindow(b.hwnd);
        return;
    }
    if (r->operation == Operation::Backup) {
        ShowMessage(L"Backup saved to " + r->folder);
    } else if (r->operation == Operation::Review) {
        b.result = std::move(r);
        b.reviewed = true;
        SetWindowTextW(b.hint, Summary(*b.result).c_str());
        SetWindowTextW(b.go, L"Restore and restart");
        EnableWindow(b.go, TRUE);
        ShowMessage(L"Backup checked. Review the restore summary.");
    } else if (r->operation == Operation::Stage) {
        restoreStage = r->stage;
        if (b.hwnd) DestroyWindow(b.hwnd);
        PostMessageW(g.hwnd, WM_CLOSE, 0, 0);
    } else if (r->operation == Operation::Apply) {
        auto plan = migration::PlanStatistics(g_lib, r->statistics, r->maps);
        auto plPlans = migration::PlanPlaylists(g_lib, r->playlists, r->maps);
        auto playPlan = migration::PlanPlayLog(g_lib, r->plays, r->maps);
        MigrationUndo undo;
        undo.when = UnixNow();
        undo.tracks.reserve(plan.matched.size());
        for (const auto& [id, _] : plan.matched) {
            if (!g_lib.Contains(id)) continue;
            const Track& t = g_lib[id];
            undo.tracks.push_back({g_lib.Path(id), t.playCount, t.skipCount, t.added, t.firstPlayed, t.lastPlayed, t.rating});
        }
        if (!playPlan.events.empty()) {
            undo.hadPlayLog = true;
            undo.playLog = PlayLog();
        }
        migration::ApplyStatistics(g_lib, plan);
        size_t addedPlays = migration::ApplyPlayLog(playPlan);
        size_t createdPlaylists = 0;
        for (auto& pl : plPlans) {
            if (pl.tracks.empty()) continue;
            NewPlaylist(FromUtf8(pl.name));
            const int idx = (int)g.playlists.size() - 1;
            g.playlists[idx].items = std::move(pl.tracks);
            undo.createdPlaylists.push_back({g.playlists[idx].identity, g.playlists[idx].name});
            ++createdPlaylists;
        }
        undo.description = L"Undo import (" + std::to_wstring(plan.matched.size()) + L" tracks" +
                           (addedPlays ? L", " + std::to_wstring(addedPlays) + L" listens" : L"") +
                           (createdPlaylists ? L", " + std::to_wstring(createdPlaylists) + L" playlists" : L"") +
                           L")";
        migrationUndo = std::move(undo);
        g.dirty = true;
        g.statsDirty = true;
        SaveLibraryNow();
        RefreshTabs();
        RebuildView(true);
        std::wstring msg = L"Imported statistics for " + std::to_wstring(plan.matched.size()) + L" songs";
        if (addedPlays) msg += L", " + std::to_wstring(addedPlays) + L" listens";
        if (createdPlaylists) msg += L" and " + std::to_wstring(createdPlaylists) + L" playlists";
        msg += L". Press Ctrl+Z to undo. Previous profile: " + r->folder;
        ShowMessage(msg);
        if (b.hwnd) DestroyWindow(b.hwnd);
    } else
        Open(std::move(r));
}

void StopBackup() {
    stopping = true;
    cancel = true;
    if (worker.joinable()) worker.join();
    MSG msg;
    while (PeekMessageW(&msg, g.hwnd, WM_APP_BACKUP, WM_APP_BACKUP, PM_REMOVE))
        delete (Result*)msg.lParam;
    if (b.hwnd) DestroyWindow(b.hwnd);
    busy = false;
}

void FinishProfileRestore() {
    if (restoreStage.empty()) return;
    std::wstring previous, error;
    if (!backup::Commit(Absolute(g.dataDir), restoreStage, previous, error)) {
        MessageBoxW(nullptr, error.c_str(), L"Couldn't restore the backup", MB_OK | MB_ICONERROR);
        return;
    }
    wchar_t exe[32768];
    GetModuleFileNameW(nullptr, exe, (DWORD)std::size(exe));
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    std::wstring command = L"\"" + std::wstring(exe) + L"\"";
    if (CreateProcessW(exe, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup,
                       &process)) {
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    } else
        MessageBoxW(nullptr, L"The backup was restored. Open cordinal again to use it.", L"Backup restored",
                    MB_OK);
}
} // namespace app
