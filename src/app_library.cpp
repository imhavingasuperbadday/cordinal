// Library folders: settings, scan results merged into the library, the Inbox, and the
// Library folders window. Everything here runs on the UI thread; the scanner only posts
// WM_APP_SCAN batches, which arrive here as ScanResult owners.
#include "app.h"
#include "migration.h"
#include "steam.h"

namespace app {

namespace { void ResetScanState(); }

std::wstring MusicFolder() {
    PWSTR path = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_Music, 0, nullptr, &path))) return {};
    std::wstring folder = path;
    CoTaskMemFree(path);
    return folder;
}

std::wstring SaveFolder() { return FirstSaveFolder(g.libraryFolders); }

bool PathIsUnder(const std::wstring& path, const std::wstring& dir) {
    return !dir.empty() && path.size() > dir.size() && (path[dir.size()] == L'\\' || dir.back() == L'\\') &&
           CompareStringOrdinal(path.c_str(), (int)dir.size(), dir.c_str(), (int)dir.size(), TRUE) == CSTR_EQUAL;
}

// Folders are stored pipe-separated in settings.ini.
void LoadLibrarySettings() {
    g.libraryFolders.clear();
    std::wstring all = IniRead(L"Library", L"Folders", L"");
    for (size_t start = 0; start < all.size();) {
        size_t bar = all.find(L'|', start);
        if (bar == std::wstring::npos) bar = all.size();
        if (bar > start) g.libraryFolders.push_back(all.substr(start, bar - start));
        start = bar + 1;
    }
    // Watching the system Music folder is off by default. An earlier build added it on its own;
    // a profile whose only folder is that folder and which never chose folders is returned to an
    // empty list once, leaving the tracks and files in place. New profiles start empty.
    if (!IniInt(L"Library", L"FoldersChosen", 0)) {
        std::wstring music = MusicFolder();
        if (g.libraryFolders.size() == 1 && !music.empty() &&
            CompareStringOrdinal(g.libraryFolders[0].c_str(), -1, music.c_str(), -1, TRUE) == CSTR_EQUAL) {
            g.libraryFolders.clear();
            IniWrite(L"Library", L"Folders", L"");
            if (g.message.empty())
                g.message = L"Stopped watching the Music folder automatically; add it again in Library folders to keep it.";
        }
        IniWrite(L"Library", L"FoldersChosen", L"1");
    }
}

void SaveLibrarySettings() {
    std::wstring all;
    for (auto& f : g.libraryFolders) all += (all.empty() ? L"" : L"|") + f;
    IniWrite(L"Library", L"Folders", all);
    IniWrite(L"Library", L"FoldersChosen", L"1");
    FoobarFoldersChanged();
}

// Restarts the watcher over the current folder list; a first scan of a folder goes straight to
// the library, later ones to the Inbox.
void StartScanner() {
    g.scanner.Stop();
    ResetScanState();
    if (g.closing) return;
    if (g.libraryFolders.empty()) return;
    g.scanPending = (int)g.libraryFolders.size();
    g.scanner.Start(g.hwnd, WM_APP_SCAN, g.libraryFolders);
}

// ---------------------------------------------------------------------------
// Merging a scan into the library

namespace {

bool SameName(const std::wstring& a, const std::wstring& b) {
    return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
}

// A scope (a library folder, or one changed folder inside it) arrives as one or more chunks
// (ScanResult.first/complete). Between chunks the listing keeps what finishing it needs: the
// tracks found so far, files that may be tracks that moved (they wait for the whole listing:
// only then can a track be asked for), and the counters the folder's report is built from.
struct ScopeScan {
    bool initial = false, rootOk = true;
    bool deferNew = false;  // a track here can be gone: new files must wait for the whole listing
    size_t startCount = 0;  // the library size when the listing began
    std::vector<char> seen;               // tracks found in the listing so far
    std::vector<ScanFile> pending;        // files not in the library, awaiting the moved-file pass
    std::vector<TrackId> toRead, joined;  // tag reads; tracks that just entered the library
    size_t added = 0, moved = 0, missing = 0;
    bool changed = false;  // a flag, size, time or join date on an existing track actually differs
    // Cached 0/1 values share the existing handle-to-uint32_t map implementation.
    std::unordered_map<StringPool::Handle, uint32_t> dirUnder;
    // Library folders that are not readable right now (a drive letter changed, a NAS is off): tracks
    // under them can be the files a new folder brings, so their stats follow them instead of
    // leaving a duplicate library behind.
    std::vector<std::wstring> unreachable;
    std::unordered_map<StringPool::Handle, uint32_t> dirUnreachable;
};
// Live scans by scope (a root folder or one changed folder); entries exist only mid-listing.
std::unordered_map<std::wstring, ScopeScan> g_scans;

void ResetScanState() {
    g_scans.clear();
    MSG pending;
    while (PeekMessageW(&pending, g.hwnd, WM_APP_SCAN, WM_APP_SCAN, PM_REMOVE))
        delete reinterpret_cast<ScanResult*>(pending.lParam);
}

// Library folders of uninstalled Steam games waiting for the remove question, and the ones answered
// Keep, which aren't asked about again until the next launch.
std::vector<std::wstring> g_goneGames, g_keptGames;

bool Listed(const std::vector<std::wstring>& folders, const std::wstring& folder) {
    return std::any_of(folders.begin(), folders.end(), [&](const std::wstring& f) { return SameName(f, folder); });
}

// The library and Inbox tracks under any of `folders`.
std::vector<TrackId> TracksUnder(const std::vector<std::wstring>& folders) {
    std::vector<TrackId> inside;
    for (TrackId id = 0; id < (TrackId)g_lib.Count(); ++id) {
        if (!(g_lib[id].flags & (Track::kInLibrary | Track::kInbox))) continue;
        const std::wstring path = g_lib.Path(id);
        if (std::any_of(folders.begin(), folders.end(), [&](const std::wstring& f) { return PathIsUnder(path, f); }))
            inside.push_back(id);
    }
    return inside;
}

// A library folder whose Steam game was uninstalled: say so in the status bar, and ask (once the
// scan has settled, never inside it) whether to take it out of the library. With the question
// turned off in Preferences the message says where to remove it instead.
void NoteUninstalledGame(const std::wstring& folder) {
    const std::wstring game = FileNameOf(SteamGameFolder(folder));
    const bool ask = g.askRemoveUninstalledGames && !Listed(g_keptGames, folder);
    ShowMessage(game + L" was uninstalled from Steam, so its music isn't there anymore" +
                (ask ? L"." : L"; its tracks were kept. Remove it in Library \x25B8 Library folders."));
    if (!ask || Listed(g_goneGames, folder)) return;
    if (g_goneGames.empty()) PostMessageW(g.hwnd, WM_APP_UNINSTALLED_GAMES, 0, 0);
    g_goneGames.push_back(folder);
}

// Whether a track's folder is the scanned scope or under it (a folder per distinct directory).
bool Under(const std::wstring& scope, ScopeScan& st, const Track& t) {
    auto [it, added] = st.dirUnder.try_emplace(t.dir, uint32_t(0));
    if (added) {
        std::wstring dir = g_lib.Str(t.dir);
        it->second = SameName(dir, scope) || PathIsUnder(dir, scope);
    }
    return it->second != 0;
}

// Whether a track lives under a configured library folder that can't be reached now.
bool UnderUnreachable(ScopeScan& st, const Track& t) {
    if (st.unreachable.empty()) return false;
    auto [it, added] = st.dirUnreachable.try_emplace(t.dir, uint32_t(0));
    if (added) {
        std::wstring dir = g_lib.Str(t.dir);
        for (const std::wstring& root : st.unreachable)
            if (SameName(dir, root) || PathIsUnder(dir, root)) {
                it->second = 1;
                break;
            }
    }
    return it->second != 0;
}

// A file that just entered the library: counted, and put in the Inbox when a later scan found
// it and the Inbox is on. The caller applies the common file flags next. A path the library
// rejects (a malformed cue entry, an over-long name) is skipped: a scan must not index past the
// end of the track store.
TrackId AddScanned(ScopeScan& st, const ScanFile& f) {
    TrackId id = g_lib.Add(f.path);
    if (id == kNone) return kNone;
    Track& t = g_lib[id];
    if (!(t.flags & (Track::kInLibrary | Track::kInbox | Track::kExcluded))) {
        ++st.added;
        if (!st.initial && g.inboxEnabled) t.flags |= Track::kInbox;
    }
    return id;
}

// Everything found is in the library (unless the user excluded it); tags are re-read when the
// file's size or time changed, or were never read.
void FoundScanned(ScopeScan& st, TrackId id, const ScanFile& f) {
    Track& t = g_lib[id];
    if (t.flags & Track::kExcluded) return;
    const uint16_t flagsBefore = t.flags;
    if (!(t.flags & (Track::kInLibrary | Track::kInbox))) { t.added = UnixNow(); st.changed = true; }
    t.flags = (uint16_t)((t.flags | Track::kInLibrary) & ~Track::kMissing);
    if (t.InLibrary() && !(t.flags & Track::kCollected)) st.joined.push_back(id);
    bool changed = t.fileSize != f.size || t.fileTime != f.time;
    if (changed) t.flags &= (uint16_t)~Track::kRgScanFailed;
    t.fileSize = f.size;
    t.fileTime = f.time;
    if (changed || t.flags != flagsBefore) st.changed = true;
    if (changed || !t.Loaded()) st.toRead.push_back(id);
}

// The whole scope has arrived: files not in the library are matched against tracks that left
// this folder or are missing anywhere (same name, size and time: the same song moved, keeping
// its stats and playlists), the rest join the library, and tracks that left every listed
// folder are marked missing.
void FinishScope(const std::wstring& scope, ScopeScan& st) {
    if (st.deferNew) {
        std::vector<std::pair<uint64_t, TrackId>> gone;
        for (TrackId id = 0; id < (TrackId)st.startCount; ++id) {
            const Track& t = g_lib[id];
            if (!(t.flags & (Track::kInLibrary | Track::kInbox)) || st.seen[id]) continue;
            if ((t.flags & Track::kMissing) || (st.rootOk && Under(scope, st, t)) || UnderUnreachable(st, t))
                gone.emplace_back(t.fileSize ^ t.fileTime, id);
        }
        std::vector<char>().swap(st.seen);
        SortRecords(gone.begin(), gone.end());
        for (ScanFile& f : st.pending) {
            TrackId id = kNone;
            uint64_t key = f.size ^ f.time;
            std::pair<uint64_t, TrackId>* match = nullptr;
            auto it = std::lower_bound(gone.begin(), gone.end(), std::make_pair(key, TrackId(0)));
            for (; it != gone.end() && it->first == key; ++it) {
                if (it->second == kNone) continue;
                const Track& t = g_lib[it->second];
                if (t.fileSize == f.size && t.fileTime == f.time && SameName(g_lib.Str(t.file), FileNameOf(f.path))) {
                    match = &*it;
                    break;
                }
            }
            if (match && g_lib.Rename(match->second, f.path)) {
                id = match->second;
                match->second = kNone;
                ++st.moved;
            } else {
                // The destination can already be indexed when another root or an import added it
                // first. Use that record and let the old one stay in `gone`, so the file has one
                // visible row instead of a live old row beside the new one.
                id = g_lib.Find(f.path);
                if (id == kNone) id = AddScanned(st, f);
            }
            if (id != kNone) FoundScanned(st, id, f);
        }
        std::vector<ScanFile>().swap(st.pending);
        if (st.rootOk)
            for (auto& [key, id] : gone) {
                if (id == kNone) continue;
                Track& t = g_lib[id];
                if (!(t.flags & Track::kMissing) && Under(scope, st, t)) {
                    t.flags |= Track::kMissing;
                    ++st.missing;
                }
            }
    }
    QueueTags(st.toRead);
    st.toRead.clear();
    RequestAlbumGrouping();  // after the tag reads settle, not during the scan
    // An unchanged scan has nothing to save and no revision to bump: the unconditional dirty here
    // rewrote library.cdb about twenty seconds into every launch and after every watched-folder
    // event, and the Touch re-sorted the view once a second while it did. Tag reads still dirty
    // the library through their own results when the tags actually differ.
    if (st.added || st.moved || st.missing || st.changed) {
        g_lib.Touch();
        g.dirty = true;
    }
    UpdateInboxTab();
    size_t added = st.added, moved = st.moved, missing = st.missing;
    static ULONGLONG lastChirp = 0;
    if (!st.initial && added && GetTickCount64() - lastChirp > 10000) {  // one chirp for a batch of folders
        lastChirp = GetTickCount64();
        PlaySfx(Sfx::NewFiles);
    }
    if (!st.rootOk && st.initial) {
        // A folder that isn't there at all (an uninstalled game, an unplugged drive) is not a read
        // error: say so, and where to remove it if it is gone for good.
        const bool gone = std::any_of(st.unreachable.begin(), st.unreachable.end(), [&](const std::wstring& root) {
            return CompareStringOrdinal(root.c_str(), -1, scope.c_str(), -1, TRUE) == CSTR_EQUAL;
        });
        if (gone && SteamGameUninstalled(scope)) NoteUninstalledGame(scope);
        else
            ShowMessage(gone ? scope + L" isn't there anymore; its tracks were kept. If it's gone for good, remove it in "
                                      L"Library \x25B8 Library folders."
                               : L"Couldn't read all of " + scope + L"; its tracks were left as they were.");
    } else if ((!st.initial && (added || moved)) || missing) {
        std::wstring msg = L"Library: ";
        if (added) msg += std::to_wstring(added) + (g.inboxEnabled ? L" new in the Inbox" : L" added");
        if (moved) msg += (added ? L", " : L"") + std::to_wstring(moved) + L" moved";
        if (missing) msg += (added || moved ? L", " : L"") + std::to_wstring(missing) + L" missing";
        ShowMessage(msg + L".");
    }
    AnnouncePoints(AwardLibraryAdds(st.joined));
}

}  // namespace

bool ScanInProgress() { return !g_scans.empty(); }

// Merges one scanner chunk. `firstScanDone` (lParam 1) marks the end of the initial pass over
// every root; a scope still open then had its listing cut short, so it is dropped, not finished.
void OnScanResult(ScanResult* r, bool firstScanDone) {
    if (firstScanDone) {
        g.scanPending = 0;
        g_scans.clear();  // a scope whose listing stopped mid-way has no chunk left to finish it
        UpdateStatus();
        return;
    }
    if (!r) return;
    std::unique_ptr<ScanResult> owned(r);
    ScopeScan& st = g_scans[r->scope];
    if (r->first) {
        st = ScopeScan{};
        st.initial = r->initial;
        st.rootOk = r->rootOk;
        st.startCount = g_lib.Count();
        st.seen.assign(st.startCount, 0);
        for (const std::wstring& root : g.libraryFolders)
            if (GetFileAttributesW(root.c_str()) == INVALID_FILE_ATTRIBUTES) st.unreachable.push_back(root);
        // New files wait for the whole listing only when a track of this scope (or one already
        // missing anywhere, or under a library folder that isn't reachable now) could turn out to
        // have moved. A fresh or unrelated library adds them as they arrive, so a first scan keeps
        // only one chunk at a time in memory.
        for (TrackId id = 0; id < (TrackId)st.startCount && !st.deferNew; ++id) {
            const Track& t = g_lib[id];
            st.deferNew = (t.flags & (Track::kInLibrary | Track::kInbox)) &&
                          ((t.flags & Track::kMissing) || (st.rootOk && Under(r->scope, st, t)) || UnderUnreachable(st, t));
        }
    }
    st.rootOk = st.rootOk && r->rootOk;
    for (const ScanFile& f : r->files) {
        TrackId id = g_lib.Find(f.path);
        if (id == kNone) {
            if (st.deferNew) {
                st.pending.push_back(f);
            } else {
                TrackId addedId = AddScanned(st, f);
                if (addedId != kNone) FoundScanned(st, addedId, f);
            }
            continue;
        }
        if (id < (TrackId)st.seen.size()) st.seen[id] = 1;
        FoundScanned(st, id, f);
    }
    if (r->complete) {
        FinishScope(r->scope, st);
        g_scans.erase(r->scope);
        if (r->initial && g.scanPending > 0) --g.scanPending;
    } else {
        QueueTags(st.toRead);
        st.toRead.clear();
    }
}

// ---------------------------------------------------------------------------
// Inbox and maintenance

// The Inbox tab exists while there's something in it, right after the Library tab.
void UpdateInboxTab() {
    size_t count = 0;
    for (TrackId id = 0; id < (TrackId)g_lib.Count(); ++id)
        if ((g_lib[id].flags & (Track::kInbox | Track::kMissing)) == Track::kInbox) ++count;
    int tab = FindPlaylist(PlaylistKind::Inbox);
    if (!count) {
        if (tab >= 0 && tab != g.active) ErasePlaylist(tab);
        else if (tab >= 0) g.playlists[tab].name = L"Inbox";
        RefreshTabs();
        return;
    }
    std::wstring name = L"Inbox (" + std::to_wstring(count) + L")";
    if (tab < 0) InsertPlaylist(1, Playlist{name, {}, PlaylistKind::Inbox});
    else if (g.playlists[tab].name != name) {
        g.playlists[tab].name = name;
        RefreshTabs();
    }
}

// Moves Inbox tracks into the library proper (clears the Inbox flag), which is what awards points.
void AcceptInbox(const std::vector<TrackId>& ids) {
    for (TrackId id : ids) g_lib[id].flags &= ~Track::kInbox;
    PointsAward points = AwardLibraryAdds(ids);
    g_lib.Touch();
    g.dirty = true;
    ClearSelection();
    RebuildView();
    UpdateInboxTab();
    ShowMessage(L"Added " + std::to_wstring(ids.size()) + (ids.size() == 1 ? L" track" : L" tracks") + L" to the library.");
    AnnouncePoints(points);
}

// Forgets missing files: clears their library flags but keeps the records, so playlists and stats
// still resolve. The user is warned first.
void RemoveMissingTracks() {
    std::vector<TrackId> missing;
    for (TrackId id = 0; id < (TrackId)g_lib.Count(); ++id)
        if ((g_lib[id].flags & Track::kMissing) && (g_lib[id].flags & (Track::kInLibrary | Track::kInbox)))
            missing.push_back(id);
    if (missing.empty()) {
        ShowMessage(L"No missing files in the library.");
        return;
    }
    std::wstring q = std::to_wstring(missing.size()) +
                     (missing.size() == 1 ? L" library file is" : L" library files are") +
                     L" missing. Forget them?\n\nThey leave your library; their play counts and ratings stay in "
                     L"your listening history, and playlists keep their entries.";
    if (MessageBoxW(g.hwnd, q.c_str(), kAppName, MB_YESNO | MB_ICONQUESTION) != IDYES) return;
    for (TrackId id : missing) g_lib[id].flags &= ~(Track::kInLibrary | Track::kInbox);
    g_lib.Touch();
    g.dirty = true;
    RebuildView();
}

void AskRemoveUninstalledGames() {
    std::vector<std::wstring> folders;
    folders.swap(g_goneGames);
    // Reinstalled, or removed by hand, while the question waited: nothing left to ask.
    std::erase_if(folders, [](const std::wstring& f) { return !Listed(g.libraryFolders, f) || !SteamGameUninstalled(f); });
    if (folders.empty() || !g.askRemoveUninstalledGames) return;
    std::wstring games;
    for (const std::wstring& f : folders) {
        const std::wstring game = FileNameOf(SteamGameFolder(f));
        if (games.find(game) == std::wstring::npos) games += (games.empty() ? L"" : L", ") + game;
    }
    const std::vector<TrackId> inside = TracksUnder(folders);
    const std::wstring text =
        games + L" was uninstalled from Steam, so " + std::to_wstring(inside.size()) +
        L" of your tracks can't play.\n\nRemove its folder from the library? Playlists keep their entries, and play "
        L"counts and ratings stay in your listening history.\n\nThis question can be turned off in Preferences.";
    if (MessageBoxW(g.hwnd, text.c_str(), kAppName, MB_YESNO | MB_ICONQUESTION) != IDYES) {
        g_keptGames.insert(g_keptGames.end(), folders.begin(), folders.end());
        return;
    }
    for (TrackId id : inside) g_lib[id].flags &= ~(Track::kInLibrary | Track::kInbox | Track::kMissing);
    std::erase_if(g.libraryFolders, [&](const std::wstring& f) { return Listed(folders, f); });
    if (!inside.empty()) {
        g_lib.Touch();
        g.dirty = true;
    }
    SaveLibrarySettings();
    StartScanner();
    RebuildView();
    ShowMessage(L"Removed " + games + L" from the library (" + std::to_wstring(inside.size()) +
                (inside.size() == 1 ? L" track)." : L" tracks)."));
}

// ---------------------------------------------------------------------------
// Library folders window

namespace {

struct FoldersControls {
    HWND list = nullptr, add = nullptr, music = nullptr, remove = nullptr, rescan = nullptr, hint = nullptr;
} g_fc;
bool g_foldersChanged = false;

// Add and Remove apply at once, so a folder starts scanning while its window is still open.
void ApplyLibraryFolderChanges() {
    if (!g_foldersChanged) return;
    g_foldersChanged = false;
    SaveLibrarySettings();
    StartScanner();
}

void FoldersFill() {
    SendMessageW(g_fc.list, LB_RESETCONTENT, 0, 0);
    for (auto& f : g.libraryFolders) SendMessageW(g_fc.list, LB_ADDSTRING, 0, (LPARAM)f.c_str());
    EnableWindow(g_fc.remove, SendMessageW(g_fc.list, LB_GETCURSEL, 0, 0) >= 0);
    EnableWindow(g_fc.music, !MusicFolder().empty());
}

void FoldersLayout(HWND h) {
    RECT rc;
    GetClientRect(h, &rc);
    int pad = S(12), bw = S(110), bh = S(28);
    int listW = rc.right - pad * 3 - bw, listH = rc.bottom - pad * 2 - S(28);
    MoveWindow(g_fc.list, pad, pad, listW, listH, TRUE);
    int x = pad * 2 + listW;
    MoveWindow(g_fc.music, x, pad, bw, bh, TRUE);
    MoveWindow(g_fc.add, x, pad + bh + S(6), bw, bh, TRUE);
    MoveWindow(g_fc.remove, x, pad + (bh + S(6)) * 2, bw, bh, TRUE);
    MoveWindow(g_fc.rescan, x, pad + (bh + S(6)) * 3 + S(10), bw, bh, TRUE);
    MoveWindow(g_fc.hint, pad, pad + listH + S(8), rc.right - pad * 2, S(20), TRUE);
}

void AddLibraryFolderPath(std::wstring p) {
    p = NormalizeMediaPath(p);
    if (p.empty()) return;
    while (p.size() > 3 && p.back() == L'\\') p.pop_back();
    // Skip folders already covered; a new parent replaces its subfolders.
    if (std::any_of(g.libraryFolders.begin(), g.libraryFolders.end(), [&](const std::wstring& f) {
            return SameName(f, p) || PathIsUnder(p, f);
        })) return;
    std::erase_if(g.libraryFolders, [&](const std::wstring& f) { return PathIsUnder(f, p); });
    g.libraryFolders.push_back(std::move(p));
    g_foldersChanged = true;
    FoldersFill();
}

void AddLibraryFolder() {
    ComPtr<IFileOpenDialog> dlg;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return;
    DWORD options = 0;
    dlg->GetOptions(&options);
    dlg->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_ALLOWMULTISELECT);
    dlg->SetTitle(L"Add folders to the library");
    std::wstring music = MusicFolder();
    ComPtr<IShellItem> initial;
    if (!music.empty() && SUCCEEDED(SHCreateItemFromParsingName(music.c_str(), nullptr, IID_PPV_ARGS(&initial))))
        dlg->SetDefaultFolder(initial.Get());
    if (FAILED(dlg->Show(g.foldersWnd))) return;
    ComPtr<IShellItemArray> items;
    if (FAILED(dlg->GetResults(&items))) return;
    DWORD count = 0;
    items->GetCount(&count);
    for (DWORD i = 0; i < count; ++i) {
        ComPtr<IShellItem> item;
        PWSTR path = nullptr;
        if (FAILED(items->GetItemAt(i, &item)) || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) continue;
        std::wstring p = path;
        CoTaskMemFree(path);
        AddLibraryFolderPath(std::move(p));
    }
    FoldersFill();
    ApplyLibraryFolderChanges();
}

void RemoveLibraryFolder() {
    int sel = (int)SendMessageW(g_fc.list, LB_GETCURSEL, 0, 0);
    if (sel < 0 || sel >= (int)g.libraryFolders.size()) return;
    std::wstring folder = g.libraryFolders[sel];
    std::vector<TrackId> inside;
    for (TrackId id = 0; id < (TrackId)g_lib.Count(); ++id)
        if ((g_lib[id].flags & (Track::kInLibrary | Track::kInbox)) && PathIsUnder(g_lib.Path(id), folder))
            inside.push_back(id);
    if (!inside.empty()) {
        std::wstring q = L"Also remove its " + std::to_wstring(inside.size()) +
                         L" tracks from the library?\n\nYes: they leave the library (the files stay on disk, and "
                         L"playlists keep their entries).\n"
                         L"No: they stay in the library but the folder is no longer watched.";
        int answer = MessageBoxW(g.foldersWnd, q.c_str(), kAppName, MB_YESNOCANCEL | MB_ICONQUESTION);
        if (answer == IDCANCEL) return;
        if (answer == IDYES) {
            for (TrackId id : inside) g_lib[id].flags &= ~(Track::kInLibrary | Track::kInbox | Track::kMissing);
            g_lib.Touch();
            g.dirty = true;
        }
    }
    g.libraryFolders.erase(g.libraryFolders.begin() + sel);
    g_foldersChanged = true;
    FoldersFill();
    ApplyLibraryFolderChanges();
}

LRESULT CALLBACK FoldersProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE: {
            auto make = [&](DWORD ex, const wchar_t* cls, const wchar_t* text, DWORD style, int id) {
                HWND c = CreateWindowExW(ex, cls, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, h, (HMENU)(INT_PTR)id,
                                         g.inst, nullptr);
                SendMessageW(c, WM_SETFONT, (WPARAM)g.font, TRUE);
                return c;
            };
            g_fc.list = make(WS_EX_CLIENTEDGE, WC_LISTBOXW, L"", LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_TABSTOP,
                             IDC_FOLDERS_LIST);
            g_fc.add = make(0, WC_BUTTONW, L"&Add folder...", BS_PUSHBUTTON | WS_TABSTOP, IDC_FOLDERS_ADD);
            g_fc.music = make(0, WC_BUTTONW, L"Add &Music folder", BS_PUSHBUTTON | WS_TABSTOP, IDC_FOLDERS_MUSIC);
            g_fc.remove = make(0, WC_BUTTONW, L"&Remove", BS_PUSHBUTTON | WS_TABSTOP, IDC_FOLDERS_REMOVE);
            g_fc.rescan = make(0, WC_BUTTONW, L"Re&scan now", BS_PUSHBUTTON | WS_TABSTOP, IDC_FOLDERS_RESCAN);
            g_fc.hint = make(0, WC_STATICW, L"Folders and their subfolders are watched while cordinal runs.",
                             SS_LEFT | SS_ENDELLIPSIS | SS_NOPREFIX, IDC_FOLDERS_HINT);
            for (HWND c : {g_fc.list, g_fc.add, g_fc.music, g_fc.remove, g_fc.rescan}) ApplyControlTheme(c, g.dark);
            ApplyWindowTheme(h, P());
            g_foldersChanged = false;
            FoldersFill();
            return 0;
        }
        case WM_SIZE:
            FoldersLayout(h);
            return 0;
        case WM_ERASEBKGND: {
            RECT rc;
            GetClientRect(h, &rc);
            FillRect((HDC)wp, &rc, g.surfaceBrush);
            return 1;
        }
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN:
            return SurfaceControlColor((HDC)wp, (HWND)lp == g_fc.hint ? SubColor() : TextColor());
        case WM_CTLCOLORLISTBOX:
            return FieldControlColor((HDC)wp);
        case WM_COMMAND:
            switch (LOWORD(wp)) {
                case IDC_FOLDERS_ADD: AddLibraryFolder(); break;
                case IDC_FOLDERS_MUSIC:
                    AddLibraryFolderPath(MusicFolder());
                    ApplyLibraryFolderChanges();
                    break;
                case IDC_FOLDERS_REMOVE: RemoveLibraryFolder(); break;
                case IDC_FOLDERS_RESCAN:
                    if (g_foldersChanged) ApplyLibraryFolderChanges();
                    else g.scanner.RescanAll();
                    break;
                case IDC_FOLDERS_LIST:
                    if (HIWORD(wp) == LBN_SELCHANGE) EnableWindow(g_fc.remove, TRUE);
                    break;
            }
            return 0;
        case WM_KEYDOWN:
            if (wp == VK_ESCAPE) DestroyWindow(h);
            return 0;
        case WM_DESTROY:
            ApplyLibraryFolderChanges();
            g.foldersWnd = nullptr;
            RebuildView();
            return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

}  // namespace

void ShowLibraryFolders() {
    if (g.foldersWnd) {
        SetForegroundWindow(g.foldersWnd);
        return;
    }
    RegisterAppClass(kFoldersClass, FoldersProc);
    RECT r{0, 0, S(560), S(300)};
    AdjustWindowRectExForDpi(&r, WS_CAPTION | WS_SYSMENU | WS_THICKFRAME, FALSE, WS_EX_DLGMODALFRAME, g.dpi);
    RECT owner;
    GetWindowRect(g.hwnd, &owner);
    int w = r.right - r.left, hgt = r.bottom - r.top;
    g.foldersWnd = CreateWindowExW(WS_EX_DLGMODALFRAME | WS_EX_CONTROLPARENT, kFoldersClass, L"Library folders",
                                   WS_CAPTION | WS_SYSMENU | WS_THICKFRAME | WS_POPUP | WS_CLIPCHILDREN,
                                   owner.left + (owner.right - owner.left - w) / 2, owner.top + S(100), w, hgt, g.hwnd,
                                   nullptr, g.inst, nullptr);
    ShowWindow(g.foldersWnd, SW_SHOW);
}

namespace {

enum {
    IDC_REL_FROM = 401,
    IDC_REL_TO,
    IDC_REL_BROWSE,
    IDC_REL_PREVIEW,
    IDC_REL_APPLY,
    IDC_REL_CLOSE,
};

struct RelocateCtrls {
    HWND fromLabel = nullptr, fromCombo = nullptr;
    HWND toLabel = nullptr, toEdit = nullptr, browse = nullptr;
    HWND preview = nullptr, apply = nullptr, close = nullptr;
} g_rel;

std::wstring ControlText(HWND h) {
    int len = GetWindowTextLengthW(h);
    if (len <= 0) return {};
    std::wstring s((size_t)len, L'\0');
    GetWindowTextW(h, s.data(), len + 1);
    while (!s.empty() && (s.back() == L' ' || s.back() == L'\t')) s.pop_back();
    size_t start = 0;
    while (start < s.size() && (s[start] == L' ' || s[start] == L'\t')) ++start;
    if (start) s.erase(0, start);
    return s;
}

void RelocateUpdatePreview() {
    std::wstring from = ControlText(g_rel.fromCombo);
    std::wstring to = ControlText(g_rel.toEdit);
    if (from.empty() || to.empty()) {
        SetWindowTextW(g_rel.preview,
                       L"Pick the old folder or drive path and the new location. Play counts, ratings, and playlists stay intact.");
        EnableWindow(g_rel.apply, FALSE);
        return;
    }
    auto s = migration::PreviewRelocate(g_lib, g.libraryFolders, from, to);
    if (s.tracks == 0 && s.folders == 0) {
        SetWindowTextW(g_rel.preview, s.conflicts
                                          ? L"Those paths already belong to other tracks in the library."
                                          : L"No tracks or library folders match that old folder.");
        EnableWindow(g_rel.apply, FALSE);
        return;
    }
    std::wstring msg = L"Will update " + std::to_wstring(s.tracks) + (s.tracks == 1 ? L" track" : L" tracks");
    if (s.folders)
        msg += L" and " + std::to_wstring(s.folders) + (s.folders == 1 ? L" library folder" : L" library folders");
    if (s.restored)
        msg += L" (" + std::to_wstring(s.restored) + L" found on disk)";
    if (s.conflicts)
        msg += L"; " + std::to_wstring(s.conflicts) + L" skipped (already in library)";
    msg += L".";
    SetWindowTextW(g_rel.preview, msg.c_str());
    EnableWindow(g_rel.apply, TRUE);
}

void RelocateLayout(HWND h) {
    RECT rc;
    GetClientRect(h, &rc);
    int pad = S(14), gap = S(8), w = rc.right - 2 * pad;
    int lblH = S(18), ctlH = S(26), btnW = S(92), btnH = S(28);
    int y = pad;
    MoveWindow(g_rel.fromLabel, pad, y, w, lblH, TRUE);
    y += lblH + S(4);
    MoveWindow(g_rel.fromCombo, pad, y, w, S(200), TRUE);
    y += ctlH + S(12);
    MoveWindow(g_rel.toLabel, pad, y, w, lblH, TRUE);
    y += lblH + S(4);
    int browseW = S(88);
    MoveWindow(g_rel.toEdit, pad, y, std::max(S(80), w - browseW - gap), ctlH, TRUE);
    MoveWindow(g_rel.browse, pad + w - browseW, y, browseW, ctlH, TRUE);
    y += ctlH + S(12);
    int bottomY = rc.bottom - pad - btnH;
    MoveWindow(g_rel.preview, pad, y, w, std::max(S(32), bottomY - y - gap), TRUE);
    MoveWindow(g_rel.close, rc.right - pad - btnW, bottomY, btnW, btnH, TRUE);
    MoveWindow(g_rel.apply, rc.right - pad - btnW * 2 - gap, bottomY, btnW, btnH, TRUE);
}

void RelocateBrowse(HWND owner) {
    ComPtr<IFileOpenDialog> dlg;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return;
    DWORD options = 0;
    dlg->GetOptions(&options);
    dlg->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    dlg->SetTitle(L"Choose the new folder location");
    std::wstring current = ControlText(g_rel.toEdit);
    if (current.empty()) current = MusicFolder();
    ComPtr<IShellItem> initial;
    if (!current.empty() && SUCCEEDED(SHCreateItemFromParsingName(current.c_str(), nullptr, IID_PPV_ARGS(&initial))))
        dlg->SetDefaultFolder(initial.Get());
    if (FAILED(dlg->Show(owner))) return;
    ComPtr<IShellItem> item;
    PWSTR path = nullptr;
    if (SUCCEEDED(dlg->GetResult(&item)) && SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
        SetWindowTextW(g_rel.toEdit, path);
        CoTaskMemFree(path);
        RelocateUpdatePreview();
    }
}

void RelocateApply(HWND h) {
    std::wstring from = ControlText(g_rel.fromCombo);
    std::wstring to = ControlText(g_rel.toEdit);
    auto s = migration::RelocateFolder(g_lib, g_albumMeasurements, g.libraryFolders, from, to);
    if (s.tracks == 0 && s.folders == 0) {
        RelocateUpdatePreview();
        return;
    }
    g.dirty = true;
    if (s.folders) {
        SaveLibrarySettings();
        if (g.foldersWnd) FoldersFill();
    }
    SaveLibraryNow();
    ResetScanState();
    StartScanner();
    RefreshViewKeepingSelection();
    std::wstring msg = L"Relocated " + std::to_wstring(s.tracks) + (s.tracks == 1 ? L" track" : L" tracks");
    if (s.folders)
        msg += L" and " + std::to_wstring(s.folders) + (s.folders == 1 ? L" library folder" : L" library folders");
    msg += L" to " + to + L".";
    ShowMessage(msg);
    DestroyWindow(h);
}

LRESULT CALLBACK RelocateProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE: {
            auto make = [&](DWORD ex, const wchar_t* cls, const wchar_t* text, DWORD style, int id) {
                HWND c = CreateWindowExW(ex, cls, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, h,
                                         (HMENU)(INT_PTR)id, g.inst, nullptr);
                SendMessageW(c, WM_SETFONT, (WPARAM)g.font, TRUE);
                return c;
            };
            g_rel.fromLabel = make(0, WC_STATICW, L"Old folder or drive prefix:", SS_LEFT | SS_NOPREFIX, 0);
            g_rel.fromCombo = make(0, WC_COMBOBOXW, L"", CBS_DROPDOWN | CBS_AUTOHSCROLL | WS_VSCROLL | WS_TABSTOP,
                                   IDC_REL_FROM);
            g_rel.toLabel = make(0, WC_STATICW, L"New folder location:", SS_LEFT | SS_NOPREFIX, 0);
            g_rel.toEdit = make(WS_EX_CLIENTEDGE, WC_EDITW, L"", ES_AUTOHSCROLL | WS_TABSTOP, IDC_REL_TO);
            g_rel.browse = make(0, WC_BUTTONW, L"&Browse...", BS_PUSHBUTTON | WS_TABSTOP, IDC_REL_BROWSE);
            g_rel.preview = make(0, WC_STATICW, L"", SS_LEFT | SS_NOPREFIX, IDC_REL_PREVIEW);
            g_rel.apply = make(0, WC_BUTTONW, L"&Relocate", BS_DEFPUSHBUTTON | WS_TABSTOP, IDC_REL_APPLY);
            g_rel.close = make(0, WC_BUTTONW, L"Close", BS_PUSHBUTTON | WS_TABSTOP, IDC_REL_CLOSE);
            for (HWND c : {g_rel.fromCombo, g_rel.toEdit, g_rel.browse, g_rel.apply, g_rel.close})
                ApplyControlTheme(c, g.dark);
            ApplyWindowTheme(h, P());
            auto candidates = migration::RelocateCandidates(g_lib, g.libraryFolders);
            for (const auto& c : candidates) SendMessageW(g_rel.fromCombo, CB_ADDSTRING, 0, (LPARAM)c.c_str());
            if (!candidates.empty()) SendMessageW(g_rel.fromCombo, CB_SETCURSEL, 0, 0);
            RelocateUpdatePreview();
            return 0;
        }
        case WM_SIZE:
            RelocateLayout(h);
            return 0;
        case WM_ERASEBKGND: {
            RECT rc;
            GetClientRect(h, &rc);
            FillRect((HDC)wp, &rc, g.surfaceBrush);
            return 1;
        }
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN:
            return SurfaceControlColor((HDC)wp, (HWND)lp == g_rel.preview ? SubColor() : TextColor());
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORLISTBOX:
            return FieldControlColor((HDC)wp);
        case WM_COMMAND:
            switch (LOWORD(wp)) {
                case IDC_REL_FROM:
                    if (HIWORD(wp) == CBN_EDITCHANGE || HIWORD(wp) == CBN_SELCHANGE) {
                        if (HIWORD(wp) == CBN_SELCHANGE) {
                            int sel = (int)SendMessageW(g_rel.fromCombo, CB_GETCURSEL, 0, 0);
                            if (sel >= 0) {
                                int len = (int)SendMessageW(g_rel.fromCombo, CB_GETLBTEXTLEN, sel, 0);
                                if (len > 0) {
                                    std::wstring text((size_t)len, L'\0');
                                    SendMessageW(g_rel.fromCombo, CB_GETLBTEXT, sel, (LPARAM)text.data());
                                    SetWindowTextW(g_rel.fromCombo, text.c_str());
                                }
                            }
                        }
                        RelocateUpdatePreview();
                    }
                    break;
                case IDC_REL_TO:
                    if (HIWORD(wp) == EN_CHANGE) RelocateUpdatePreview();
                    break;
                case IDC_REL_BROWSE: RelocateBrowse(h); break;
                case IDC_REL_APPLY: RelocateApply(h); break;
                case IDC_REL_CLOSE: DestroyWindow(h); break;
            }
            return 0;
        case WM_KEYDOWN:
            if (wp == VK_ESCAPE) DestroyWindow(h);
            return 0;
        case WM_DESTROY:
            g.relocateWnd = nullptr;
            return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

}  // namespace

void ShowRelocateFolder() {
#ifndef CORDINAL_NO_COLLECTIONS
    if (g.relocateWnd) {
        SetForegroundWindow(g.relocateWnd);
        return;
    }
    RegisterAppClass(kRelocateClass, RelocateProc);
    RECT r{0, 0, S(540), S(230)};
    AdjustWindowRectExForDpi(&r, WS_CAPTION | WS_SYSMENU | WS_THICKFRAME, FALSE, WS_EX_DLGMODALFRAME, g.dpi);
    RECT owner;
    GetWindowRect(g.hwnd, &owner);
    int w = r.right - r.left, hgt = r.bottom - r.top;
    g.relocateWnd = CreateWindowExW(WS_EX_DLGMODALFRAME | WS_EX_CONTROLPARENT, kRelocateClass,
                                    L"Relocate missing folder",
                                    WS_CAPTION | WS_SYSMENU | WS_THICKFRAME | WS_POPUP | WS_CLIPCHILDREN,
                                    owner.left + (owner.right - owner.left - w) / 2, owner.top + S(100), w, hgt,
                                    g.hwnd, nullptr, g.inst, nullptr);
    ShowWindow(g.relocateWnd, SW_SHOW);
#endif
}

}  // namespace app
