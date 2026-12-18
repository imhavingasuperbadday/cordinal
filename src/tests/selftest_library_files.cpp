// Library file checks of the self test (see selftest.cpp): folder scanning, organize, tag undo,
// Find duplicates and scan merging. RunSelfTest calls each one inside its own testlog
// group, in the order the groups appear in the log.
#include "selftest_common.h"

#include "decoder.h"
#include "duplicates.h"
#include "playlog.h"
#include "replaygain.h"

// Organize: planned paths, sanitizing, collisions, covers moving along, cleanup, and undo.
#ifndef CORDINAL_NO_LIBEXTRAS
void TestOrganize(const std::wstring& media, const std::wstring& scratch) {
    testlog::Batch batch;
    batch.Next(L"ORGANIZE plans safe paths and refuses without an undo log");
    Check(SafePathComponent(L"AC:DC? <live>") == L"AC_DC_ _live_" && SafePathComponent(L"CON") == L"CON_" &&
              SafePathComponent(L"nul.txt") == L"nul_.txt" && SafePathComponent(L"CON", 3) == L"CO_" &&
              SafePathComponent(L"Trailing dots... ") == L"Trailing dots",
          L"ORGANIZE safe path components");
    g_lib = Library();
    std::wstring root = scratch + L".org", in = root + L"\\in", out = root + L"\\out", logs = root + L"\\logs";
    for (auto d : {root, in, in + L"\\A", in + L"\\B", out}) CreateDirectoryW(d.c_str(), nullptr);
    CopyFileW((media + L"\\sine.flac").c_str(), (in + L"\\A\\one.flac").c_str(), FALSE);
    CopyFileW((media + L"\\sine.mp3").c_str(), (in + L"\\A\\two.mp3").c_str(), FALSE);
    CopyFileW((media + L"\\sine.flac").c_str(), (in + L"\\A\\cover.jpg").c_str(), FALSE);  // contents don't matter
    CopyFileW((media + L"\\sine.flac").c_str(), (in + L"\\B\\same.flac").c_str(), FALSE);  // same tags as one.flac
    std::vector<TrackId> ids;
    for (auto f : {in + L"\\A\\one.flac", in + L"\\A\\two.mp3", in + L"\\B\\same.flac"}) {
        TrackId id = g_lib.Add(f);
        TagData t;
        ReadTags(f, t);
        if (f.find(L"two") != std::wstring::npos) t.artist = "AC/DC";  // a slash in a tag can't make a folder
        g_lib.ApplyTags(id, t);
        ids.push_back(id);
    }
    auto plan = PlanOrganize(ids, out, kDefaultOrganizePattern);
    std::wstring blockedLogs = root + L"\\blocked-logs";
    WriteTestBytes(blockedLogs, "a regular file, not a log directory");
    auto refused = ExecuteOrganize(plan, blockedLogs, {in, out});
    Check(refused.moved.empty() && refused.failed.size() == plan.size() &&
              GetFileAttributesW(plan[0].from.c_str()) != INVALID_FILE_ATTRIBUTES,
          L"ORGANIZE leaves every source in place when the undo log cannot be created");
    std::wstring safeDevice = out + L"\\" + SafePathComponent(L"nul.txt");
    Check(WriteTestBytes(safeDevice, "regular file") && ReadTestBytes(safeDevice) == "regular file",
          L"ORGANIZE sanitized device names with extensions create real files");
    DeleteFileW(safeDevice.c_str());
    std::wstring album = out + L"\\Test Artist\\Test Album\\";
    bool planned = plan.size() == 3 && plan[0].to == album + L"07 Sine \x00DCn\x00EF" L"code.flac" &&
                   plan[1].to == out + L"\\AC-DC\\Test Album\\07 Sine \x00DCn\x00EF" L"code.mp3" &&
                   plan[2].to == album + L"07 Sine \x00DCn\x00EF" L"code (2).flac" && plan[2].skip.empty();
    Check(planned, L"ORGANIZE plan: %ls | %ls | %ls", plan.size() > 0 ? plan[0].to.c_str() : L"", plan.size() > 1 ? plan[1].to.c_str() : L"",
          plan.size() > 2 ? plan[2].to.c_str() : L"");
    auto result = ExecuteOrganize(plan, logs, {in, out});
    batch.Next(L"ORGANIZE move, undo and collision retry leave sources and logs consistent");
    bool moved = result.moved.size() == 3 && result.failed.empty() && GetFileAttributesW(plan[0].to.c_str()) != INVALID_FILE_ATTRIBUTES &&
                 GetFileAttributesW((in + L"\\A\\one.flac").c_str()) == INVALID_FILE_ATTRIBUTES;
    // A's audio went to two folders (AC-DC and Test Artist), so its cover stays; B moved whole.
    bool cover = GetFileAttributesW((in + L"\\A\\cover.jpg").c_str()) != INVALID_FILE_ATTRIBUTES;
    bool cleaned = GetFileAttributesW((in + L"\\B").c_str()) == INVALID_FILE_ATTRIBUTES &&
                   GetFileAttributesW(in.c_str()) != INVALID_FILE_ATTRIBUTES;
    Check(moved && cover && cleaned, L"ORGANIZE moved=%zu failed=%zu, split folder keeps its cover=%d, emptied folder removed=%d",
          result.moved.size(), result.failed.size(), cover, cleaned);
    std::wstring error;
    auto undone = UndoLastOrganize(logs, {in, out}, error);
    bool back = undone.size() == 3 && GetFileAttributesW((in + L"\\A\\one.flac").c_str()) != INVALID_FILE_ATTRIBUTES &&
                GetFileAttributesW((in + L"\\B\\same.flac").c_str()) != INVALID_FILE_ATTRIBUTES &&
                GetFileAttributesW((out + L"\\Test Artist").c_str()) == INVALID_FILE_ATTRIBUTES;
    Check(back, L"ORGANIZE undo moved %zu file(s) back and removed the empty folders %ls", undone.size(), error.c_str());
    // A whole folder moving to one place takes its cover along.
    DeleteFileW((in + L"\\A\\two.mp3").c_str());  // now A holds only one.flac and its cover
    auto plan2 = PlanOrganize({ids[0]}, out, L"Solo\\%title%");
    auto r2 = ExecuteOrganize(plan2, logs, {in, out});
    Check(r2.moved.size() == 1 && GetFileAttributesW((out + L"\\Solo\\cover.jpg").c_str()) != INVALID_FILE_ATTRIBUTES,
          L"ORGANIZE a folder moved whole takes cover.jpg along");
    SHCreateDirectoryExW(nullptr, DirectoryOf(plan2[0].from).c_str(), nullptr);
    bool blockerCreated = WriteTestBytes(plan2[0].from, "a newly created file must not be overwritten");
    auto partial = UndoLastOrganize(logs, {in, out}, error);
    Check(blockerCreated && !error.empty() && GetFileAttributesW(r2.log.c_str()) != INVALID_FILE_ATTRIBUTES &&
              ReadTestBytes(plan2[0].from) == "a newly created file must not be overwritten" &&
              GetFileAttributesW(plan2[0].to.c_str()) != INVALID_FILE_ATTRIBUTES,
          L"ORGANIZE a blocked undo keeps its log and never overwrites a new file");
    DeleteFileW(plan2[0].from.c_str());
    auto retried = UndoLastOrganize(logs, {in, out}, error);
    Check(error.empty() && retried.size() == 1 && GetFileAttributesW(plan2[0].from.c_str()) != INVALID_FILE_ATTRIBUTES &&
              GetFileAttributesW(r2.log.c_str()) == INVALID_FILE_ATTRIBUTES,
          L"ORGANIZE a partial undo can be retried after resolving the collision");
    auto r3 = ExecuteOrganize(plan2, logs, {in, out});
    batch.Next(L"ORGANIZE rapid successive runs preserve distinct undo logs");
    std::string firstLog = ReadTestBytes(r3.log);
    OrganizeMove nextMove{ids[0], plan2[0].to, out + L"\\again.flac", L""};
    auto r4 = ExecuteOrganize({nextMove}, logs, {in, out});
    Check(r3.moved.size() == 1 && r4.moved.size() == 1 && r3.log != r4.log &&
              !firstLog.empty() && ReadTestBytes(r3.log) == firstLog,
          L"ORGANIZE rapid successive runs preserve distinct undo logs");
    // Two copies of one song already organized as "name" and "name (2)": a new run leaves both alone
    // instead of moving the second to "(3)", and back to "(2)" on the run after.
    batch.Next(L"ORGANIZE leaves a numbered duplicate in place");
    std::wstring twin = out + L"\\Twins\\";
    SHCreateDirectoryExW(nullptr, twin.c_str(), nullptr);
    const std::wstring first = twin + L"Song.flac", second = twin + L"Song (2).flac";
    CopyFileW((media + L"\\sine.flac").c_str(), first.c_str(), FALSE);
    CopyFileW((media + L"\\sine.flac").c_str(), second.c_str(), FALSE);
    g_lib = Library();
    std::vector<TrackId> twins{g_lib.Add(first), g_lib.Add(second)};
    auto twinPlan = PlanOrganize(twins, out, L"Twins\\Song");
    Check(twinPlan.size() == 2 && twinPlan[0].skip == L"already in place" && twinPlan[1].skip == L"already in place",
          L"ORGANIZE numbered duplicate: %ls (%ls) | %ls (%ls)", twinPlan.size() > 0 ? twinPlan[0].to.c_str() : L"",
          twinPlan.size() > 0 ? twinPlan[0].skip.c_str() : L"", twinPlan.size() > 1 ? twinPlan[1].to.c_str() : L"",
          twinPlan.size() > 1 ? twinPlan[1].skip.c_str() : L"");
    SHFILEOPSTRUCTW op{};
    std::wstring from = root + L'\0';
    op.wFunc = FO_DELETE;
    op.pFrom = from.c_str();
    op.fFlags = FOF_NO_UI;
    SHFileOperationW(&op);
    g_lib = Library();
}

// Folder scanner: the first listing, then watched changes (a new file, a deleted file and a
// new subfolder) arriving as debounced re-lists of just the changed folders.
#endif
void TestScanner(const std::wstring& media, const std::wstring& scratch) {
    testlog::Batch batch;
    batch.Next(L"SCANNER initial listing and watched changes arrive without duplicates");
    std::wstring root = scratch + L".scan";
    CreateDirectoryW(root.c_str(), nullptr);
    CreateDirectoryW((root + L"\\Album").c_str(), nullptr);
    CopyFileW((media + L"\\sine.flac").c_str(), (root + L"\\Album\\01.flac").c_str(), FALSE);
    CopyFileW((media + L"\\sine.mp3").c_str(), (root + L"\\Album\\02.mp3").c_str(), FALSE);
    CopyFileW((media + L"\\sine.flac").c_str(), (root + L"\\cover.txt").c_str(), FALSE);  // not audio

    const std::wstring placeholder = root + L"\\Album\\placeholder.ogg";
    if (!Ready(WriteTestBytes(placeholder, ""), L"SCANNER an empty game-audio placeholder is prepared")) return;

    std::vector<ScanResult*> results;
    bool firstDone = false;
    static std::vector<ScanResult*>* s_results;
    static bool* s_done;
    s_results = &results;
    s_done = &firstDone;
    WNDCLASSW wc{};
    wc.lpfnWndProc = [](HWND h, UINT msg, WPARAM wp, LPARAM lp) -> LRESULT {
        if (msg == WM_APP + 9) {
            if (wp == 1) *s_done = true;
            else s_results->push_back(reinterpret_cast<ScanResult*>(lp));
            return 0;
        }
        return DefWindowProcW(h, msg, wp, lp);
    };
    wc.lpszClassName = L"CordinalScanTest";
    RegisterClassW(&wc);
    HWND hwnd = CreateWindowW(wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
    FolderScanner scanner;
    scanner.Start(hwnd, WM_APP + 9, {root + L"\\"}, 200);
    Pump(5000, [&] { return firstDone; });
    bool initial = firstDone && results.size() == 1 && results[0]->initial && results[0]->rootOk &&
                   results[0]->files.size() == 2 && results[0]->files[0].size > 0;
    Check(initial, L"SCANNER initial scan: %zu result(s), %zu file(s)", results.size(),
          results.empty() ? (size_t)0 : results[0]->files.size());

    for (auto* r : results) delete r;
    results.clear();
    // A placeholder populated after the first scan becomes a normal watched track.
    CopyFileW((media + L"\\sine.ogg").c_str(), placeholder.c_str(), FALSE);
    DeleteFileW((root + L"\\Album\\02.mp3").c_str());
    CreateDirectoryW((root + L"\\New").c_str(), nullptr);
    CopyFileW((media + L"\\sine.flac").c_str(), (root + L"\\New\\a.flac").c_str(), FALSE);
    // Debounced: nothing until the folders have been quiet for a while, then one re-list each.
    Pump(6000, [&] {
        size_t n = 0;
        for (auto* r : results) n += r->files.size();
        return n >= 3;
    });
    std::vector<std::wstring> names;
    for (auto* r : results)
        for (auto& f : r->files) names.push_back(FileNameOf(f.path));
    std::sort(names.begin(), names.end());
    bool watched = names == std::vector<std::wstring>{L"01.flac", L"a.flac", L"placeholder.ogg"};
    Check(watched, L"SCANNER watch: %zu re-list(s) with %zu file(s) after add/delete/new folder", results.size(), names.size());
    scanner.Stop();
    for (auto* r : results) delete r;
    results.clear();

    batch.Next(L"SCANNER empty game-audio placeholders stay out and can become ordinary tracks");
    std::vector<ScanFile> populated, emptied;
    bool restored = ListAudioFiles(root, populated) && populated.size() == 3;
    bool emptiedFile = WriteTestBytes(placeholder, "");
    bool ignored = ListAudioFiles(root, emptied) && emptied.size() == 2;
    Check(initial && watched && restored && emptiedFile && ignored,
          L"SCANNER ignores empty placeholders, notices populated files and leaves them out again when emptied");

    HANDLE blocked = CreateFileW((root + L"\\Album").c_str(), FILE_LIST_DIRECTORY, 0, nullptr,
                                 OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    batch.Next(L"SCANNER unreadable children and cancellation never produce partial results");
    if (Ready(blocked != INVALID_HANDLE_VALUE, L"a scratch child folder is locked against enumeration")) {
        std::vector<ScanFile> partial, recovered;
        bool incomplete = !ListAudioFiles(root, partial);
        CloseHandle(blocked);
        bool complete = ListAudioFiles(root, recovered);
        Check(incomplete && complete && recovered.size() == 2,
              L"SCANNER an unreadable child makes the listing incomplete, and unlocking restores it");
    }

    std::atomic<bool> cancelled{true};
    std::vector<ScanFile> cancelledFiles;
    Check(!ListAudioFiles(root, cancelledFiles, &cancelled) && cancelledFiles.empty(), L"SCANNER cancelled listing stops");

    std::vector<std::wstring> roots;
    batch.Next(L"SCANNER many watched folders, the 64-handle wait limit and manual rescan");
    for (int i = 0; i < 70; ++i) {
        roots.push_back(root + L"\\Watch" + std::to_wstring(i));
        CreateDirectoryW(roots.back().c_str(), nullptr);
    }
    firstDone = false;
    scanner.Start(hwnd, WM_APP + 9, roots, 200);
    Pump(5000, [&] { return firstDone; });
    Check(firstDone && results.size() == roots.size(), L"SCANNER initial scan of 70 watched folders");
    for (auto* r : results) delete r;
    results.clear();
    CopyFileW((media + L"\\sine.flac").c_str(), (roots.back() + L"\\late.flac").c_str(), FALSE);
    Pump(6000, [&] { return !results.empty(); });
    Check(results.size() == 1 && results[0]->scope == roots.back() && !results[0]->initial &&
              results[0]->files.size() == 1 && FileNameOf(results[0]->files[0].path) == L"late.flac",
          L"SCANNER watches changes beyond the 64-handle wait limit");
    scanner.RescanAll();
    Pump(5000, [&] { return results.size() >= roots.size() + 1; });
    Check(results.size() >= roots.size() + 1, L"SCANNER manual rescan wakes with 70 watched folders");
    scanner.Stop();
    for (auto* r : results) delete r;
    results.clear();
    Pump(100);  // drain any batches posted just before Stop returned
    for (auto* r : results) delete r;
    DestroyWindow(hwnd);
    SHFILEOPSTRUCTW op{};
    std::wstring from = root + L'\0';
    op.wFunc = FO_DELETE;
    op.pFrom = from.c_str();
    op.fFlags = FOF_NO_UI;
    SHFileOperationW(&op);
}

// Watching the system Music folder is off by default. The auto-added folder from the earlier
// build is cleaned up once; a folder list the user chose (including none) stays as it is. MP4 is
// one of the scanner's audio types.
void TestLibraryFolders(const std::wstring& scratch) {
    using namespace app;
    testlog::Batch batch;
    batch.Next(L"LIBRARY FOLDERS defaults, one-time cleanup and remembering choices");
    const std::wstring originalIni = g.iniPath;
    const auto originalFolders = g.libraryFolders;
    const std::wstring profile = scratch + L"\\folder-settings.ini";
    DeleteFileW(profile.c_str());
    g.iniPath = profile;
    g.libraryFolders.clear();
    const std::wstring music = MusicFolder();
    LoadLibrarySettings();
    Check(g.libraryFolders.empty(), L"LIBRARY FOLDERS a new profile watches no folder, even the system Music folder");

    IniDelete(L"Library", L"FoldersChosen");
    IniWrite(L"Library", L"Folders", music);
    LoadLibrarySettings();
    Check(g.libraryFolders.empty() && IniInt(L"Library", L"FoldersChosen", 0) != 0,
          L"LIBRARY FOLDERS the auto-added system Music folder is cleared once and never added again");

    g.libraryFolders = {music};
    SaveLibrarySettings();
    g.libraryFolders.clear();
    LoadLibrarySettings();
    Check(g.libraryFolders == std::vector<std::wstring>{music},
          L"LIBRARY FOLDERS a Music folder the user chose is kept");

    g.libraryFolders = {L"D:\\Custom Music"};
    SaveLibrarySettings();
    g.libraryFolders.clear();
    LoadLibrarySettings();
    Check(g.libraryFolders == std::vector<std::wstring>{L"D:\\Custom Music"},
          L"LIBRARY FOLDERS a chosen folder list is read back without adding a default");

    g.libraryFolders.clear();
    SaveLibrarySettings();
    LoadLibrarySettings();
    Check(g.libraryFolders.empty(), L"LIBRARY FOLDERS removing every folder is remembered");

    batch.Next(L"LIBRARY FOLDERS MP4 is an audio type and the open dialog offers it");
    Check(IsSupportedAudioFile(L"video.mp4") && OpenFileFilterSpec().find(L"*.mp4") != std::wstring::npos,
          L"LIBRARY FOLDERS MP4 audio is discovered, and the open dialog offers it");

    g.iniPath = originalIni;
    g.libraryFolders = originalFolders;
}

// Tag undo: an edit on a copy is recorded, applied, then reversed from its journal. The audio
// must come back bit-identical and the tags must read as before.
void TestTagUndo(const std::wstring& media, const std::wstring& scratch) {
    using namespace app;
    testlog::Batch batch;
    batch.Next(L"TAG UNDO journals edits, restores audio and keeps the newest 10 journals");
    const std::wstring dir = scratch + L"\\tagundo_test";
    DeleteTestFolder(dir);
    CreateDirectoryW(dir.c_str(), nullptr);
    testlog::Cases journalled, reversed;
    for (const wchar_t* name : {L"sine.flac", L"sine.mp3"}) {
        const std::wstring copy = scratch + L"\\undo_" + name;
        WriteTestBytes(copy, ReadTestBytes(media + L"\\" + name));
        TagData before;
        ReadTags(copy, before);
        unsigned rate = 0;
        const auto audioBefore = DecodeAll(copy, rate);

        TagEdit edit;
        edit.title = "Undo test title";
        edit.artist = "Undo test artist";
        edit.musicBrainzReleaseGroup = "a1b2c3d4-0000-4000-8000-000000000002";  // the journal's newest field
        std::wstring error, file;
        uint32_t count = 0;
        TagJournal journal;
        journal.files.emplace_back();
        bool captured = CaptureTagUndo(copy, edit, journal.files[0]);
        bool saved = captured && SaveTagJournal(dir, journal, error);
        bool written = saved && WriteTags(copy, edit, error);
        TagData changed;
        ReadTags(copy, changed);
        bool applied = written && changed.title == "Undo test title" && changed.artist == "Undo test artist" &&
                       changed.musicBrainzReleaseGroup == *edit.musicBrainzReleaseGroup;
        // Named by the time of the edit: Ctrl+Z compares it with the newest playlist edit's time.
        uint64_t when = 0;
        const uint64_t now = (uint64_t)std::time(nullptr);
        bool found = FindNewestTagJournal(dir, file, count, &when) && count == 1 && when + 60 >= now && when <= now + 60;
        TagJournal back;
        bool loaded = found && LoadTagJournal(file, back) && back.files.size() == 1;
        const TagUndoFile* old = loaded ? &back.files[0] : nullptr;
        bool fields = loaded && old->path == copy && old->coverRestorable && old->old.title &&
                      *old->old.title == before.title && old->old.artist && *old->old.artist == before.artist &&
                      old->old.musicBrainzReleaseGroup && *old->old.musicBrainzReleaseGroup == before.musicBrainzReleaseGroup &&
                      !old->old.album && !old->old.cover;
        journalled.Add(applied && fields, std::wstring(name) + L" (old title \"" + FromUtf8(before.title) + L"\")");

        bool restored = loaded && WriteTags(copy, old->old, error);
        TagData after;
        ReadTags(copy, after);
        unsigned rate2 = 0;
        const auto audioAfter = DecodeAll(copy, rate2);
        bool same = restored && after.title == before.title && after.artist == before.artist &&
                    after.musicBrainzReleaseGroup == before.musicBrainzReleaseGroup && !audioBefore.empty() &&
                    audioAfter == audioBefore;
        DeleteTagJournal(file);
        reversed.Add(same && !FindNewestTagJournal(dir, file, count),
                     std::wstring(name) + L" " + std::to_wstring(audioAfter.size()) + L" samples");
    }
    Check(journalled.Passed(), L"TAG UNDO FLAC and MP3 edits are applied and journalled with the old values%ls",
          journalled.failed.c_str());
    Check(reversed.Passed(), L"TAG UNDO restores the tags with the audio bit-identical, and the journal goes%ls",
          reversed.failed.c_str());
    for (int i = 0; i < 12; ++i) {
        TagJournal journal;
        journal.files.push_back(TagUndoFile{L"C:\\x.flac", TagEdit{}, true});
        journal.files[0].old.title = "t";
        std::wstring error;
        SaveTagJournal(dir, journal, error);
    }
    size_t kept = 0;
    for (const auto& entry : std::filesystem::directory_iterator(dir))
        kept += entry.path().extension() == L".cdu";
    Check(kept == 10, L"TAG UNDO keeps the newest 10 journals (%zu kept of 12)", kept);

    // A file the engine has open waits for playback, then is written during shutdown. This is the
    // path that used to drop the edit silently when cordinal closed while the song was playing.
    batch.Next(L"TAG UNDO deferred and unsupported writes are handled");
    const std::wstring deferredCopy = scratch + L"\\deferred.flac";
    Ready(WriteTestBytes(deferredCopy, ReadTestBytes(media + L"\\sine.flac")), L"deferred tag fixture is written");
    const std::wstring savedDataDir = g.dataDir;
    g.dataDir = scratch;
    g_lib = Library();
    TrackId deferredId = g_lib.Add(deferredCopy);
    g.playing = deferredId;
    TagEdit deferredEdit;
    deferredEdit.title = "Deferred title";
    WriteTagsInBackground({deferredId}, deferredEdit, false);
    TagData deferredBefore;
    ReadTags(deferredCopy, deferredBefore);
    const bool waited = deferredBefore.title != "Deferred title";
    g.playing = kNone;
    std::wstring deferredError;
    const bool flushed = FlushDeferredTagWrites(deferredError);
    TagData deferredAfter;
    ReadTags(deferredCopy, deferredAfter);
    Check(waited && flushed && deferredError.empty() && deferredAfter.title == "Deferred title" &&
              !TagWriterRetainsTracks(),
          L"TAG UNDO a playing file's deferred edit is written when playback lets go and at shutdown");

    // A format cordinal can't rewrite is reported instead of closing as if the edit was saved.
    const std::wstring unsupported = scratch + L"\\unsupported.wav";
    Ready(WriteTestBytes(unsupported, ReadTestBytes(media + L"\\sine.wav")), L"unsupported tag fixture is written");
    g_lib = Library();
    TrackId unsupportedId = g_lib.Add(unsupported);
    TagEdit unsupportedEdit;
    unsupportedEdit.title = "Not writable";
    g.message.clear();
    WriteTagsInBackground({unsupportedId}, unsupportedEdit, false);
    TagData unsupportedAfter;
    ReadTags(unsupported, unsupportedAfter);
    Check(g.message.find(L"can't be written") != std::wstring::npos && unsupportedAfter.title != "Not writable",
          L"TAG UNDO files whose format can't be written are named instead of silently skipped");
    g_lib = Library();
    g.dataDir = savedDataDir;
}

// Find duplicates (duplicates.h): identical audio by a FLAC's stored MD5 and, for every other format,
// by the hash measuring computes; the same song in other encodes; the copy suggested to keep; and a
// clean-up that carries plays, ratings, play log entries and playlist places over and back again.
#ifndef CORDINAL_NO_LIBEXTRAS
void TestAudioHash(const std::wstring& media, const std::wstring& scratch) {
    testlog::Batch batch(L"DUPLICATES FLAC copies with different tags share the stored MD5");
    const std::wstring a = scratch + L"\\hash_a.flac", b = scratch + L"\\hash_b.flac", w = scratch + L"\\hash_c.wav",
                       w2 = scratch + L"\\hash_d.wav", mp3 = scratch + L"\\hash_e.mp3";
    WriteTestBytes(a, ReadTestBytes(media + L"\\sine.flac"));
    WriteTestBytes(b, ReadTestBytes(media + L"\\sine.flac"));
    WriteTestBytes(w, ReadTestBytes(media + L"\\sine.wav"));
    WriteTestBytes(w2, ReadTestBytes(media + L"\\sine.wav"));
    WriteTestBytes(mp3, ReadTestBytes(media + L"\\sine.mp3"));
    TagEdit edit;
    edit.title = "Same audio, other tags";
    edit.artist = "Other artist";
    std::wstring error;
    const bool retagged = WriteTags(b, edit, error);
    g_lib = Library();
    std::vector<TrackId> ids;
    bool read = true;
    for (const auto& path : {a, b, w, w2, mp3}) {
        TagData d;
        read &= ReadTags(path, d);
        const TrackId id = g_lib.Add(path);
        g_lib[id].flags |= Track::kInLibrary;
        g_lib.ApplyTags(id, d);
        ids.push_back(id);
    }
    const TrackId ia = ids[0], ib = ids[1], iw = ids[2], iw2 = ids[3], im = ids[4];
    Check(retagged && read && g_lib[ia].audioHash && g_lib[ia].audioHash == g_lib[ib].audioHash && !g_lib[iw].audioHash,
          L"DUPLICATES two FLAC copies, different tags, share the stored MD5 %016llx; a WAV has none until measured",
          (unsigned long long)g_lib[ia].audioHash);
    auto has = [](const duplicates::Group& g, TrackId id) { return std::find(g.tracks.begin(), g.tracks.end(), id) != g.tracks.end(); };
    auto groupOf = [&](const std::vector<duplicates::Group>& groups, TrackId id) -> const duplicates::Group* {
        for (const auto& g : groups)
            if (has(g, id)) return &g;
        return nullptr;
    };
    const std::vector<TrackId> unmeasured = duplicates::Unmeasured(g_lib);
    Check(unmeasured.size() == 3 && std::find(unmeasured.begin(), unmeasured.end(), ia) == unmeasured.end(),
          L"DUPLICATES the formats without a stored hash are the ones left to measure (%zu)", unmeasured.size());

    batch.Next(L"DUPLICATES measuring hashes every format; identical copies match, other audio doesn't");
    std::atomic<bool> cancel{false};
    std::atomic<std::shared_ptr<Decoder>> current;
    const uint64_t flacMd5 = g_lib[ia].audioHash;
    for (TrackId id : {ia, iw, iw2, im}) replaygain::Apply(replaygain::Measure(g_lib.SnapshotPath(id), 0, 0, cancel, current, nullptr));
    Check(g_lib[iw].audioHash && g_lib[iw].audioHash == g_lib[iw2].audioHash && g_lib[im].audioHash &&
              g_lib[im].audioHash != g_lib[iw].audioHash && g_lib[ia].audioHash == flacMd5 && duplicates::Unmeasured(g_lib).empty(),
          L"DUPLICATES WAV copies hash alike (%016llx), the MP3 differently, and FLAC keeps its stored MD5",
          (unsigned long long)g_lib[iw].audioHash);
    AudioHasher whole, split, shorter;
    const float frames[8] = {0.1f, -0.1f, 0.2f, -0.2f, 0.3f, -0.3f, 0.4f, -0.4f};
    whole.Add(frames, 4);
    split.Add(frames, 1);
    split.Add(frames + 2, 3);
    shorter.Add(frames, 3);
    Check(whole.Finish() == split.Finish() && whole.Finish() != shorter.Finish() && AudioHasher().Finish() != 0,
          L"DUPLICATES the audio hash doesn't depend on how reads are split, counts length, and is never 0");

    batch.Next(L"DUPLICATES a measured hash survives re-reading tags, not a replaced file");
    TagData wavTags;
    ReadTags(w, wavTags);
    const uint64_t measured = g_lib[iw].audioHash;
    g_lib.ApplyTags(iw, wavTags);
    const bool kept = g_lib[iw].audioHash == measured;
    TagData replaced = wavTags;
    replaced.duration += 5;
    g_lib.ApplyTags(iw, replaced);
    const bool dropped = g_lib[iw].audioHash == 0;
    g_lib.ApplyTags(iw, wavTags);
    g_lib[iw].audioHash = measured;
    Check(kept && dropped, L"DUPLICATES re-reading tags keeps the measured hash; a different length drops it");

    batch.Next(L"DUPLICATES groups identical audio and the same song in other files, best copy first");
    // The MP3 becomes another encode of the FLACs' song: same artist and title, length within a second.
    g_lib[im].artist = g_lib[ia].artist;
    g_lib[im].title = g_lib[ia].title;
    g_lib[im].durationMs = g_lib[ia].durationMs + 400;
    auto groups = duplicates::Find(g_lib);
    const auto* flacs = groupOf(groups, ib);
    const auto* wavs = groupOf(groups, iw);
    const auto* song = groupOf(groups, im);
    Check(flacs && flacs->identical && has(*flacs, ia) && wavs && wavs->identical && has(*wavs, iw2) && !has(*wavs, ia) && song &&
              !song->identical && song->tracks.size() == 2 && song->tracks[1] == im && has(*song, flacs->tracks[0]),
          L"DUPLICATES %zu group(s): FLACs and WAVs identical, the MP3 the same song as the FLACs' best copy", groups.size());
    g_lib[ib].playCount = 3;
    Check(duplicates::Better(g_lib, ib, ia) && duplicates::Better(g_lib, ia, im) && duplicates::Better(g_lib, ia, iw),
          L"DUPLICATES lossless beats lossy, FLAC beats WAV, and history breaks a tie");
    g_lib[ib].playCount = 0;
    {
        Library durations;
        auto addSame = [&](const wchar_t* name, uint32_t ms) {
            TrackId id = durations.Add(scratch + L"\\" + name);
            Track& t = durations[id];
            t.flags = Track::kInLibrary | Track::kLoaded;
            t.artist = durations.Intern("Same Artist");
            t.title = durations.Intern("Length Chain");
            t.durationMs = ms;
            return id;
        };
        const TrackId d1 = addSame(L"durare1.flac", 100000);
        const TrackId d2 = addSame(L"durare2.flac", 100800);
        const TrackId d3 = addSame(L"durare3.flac", 101600);
        const auto chainGroups = duplicates::Find(durations);
        Check(chainGroups.size() == 1 && chainGroups[0].tracks.size() == 2 &&
                  groupOf(chainGroups, d1) && groupOf(chainGroups, d2) && !groupOf(chainGroups, d3),
              L"DUPLICATES same-song duration is bounded by the group's first length, not chained neighbours");
    }

    batch.Next(L"DUPLICATES a clean-up moves history to the copy kept and undo returns it");
    g_lib[iw].playCount = 2;
    g_lib[iw].lastPlayed = 1000;
    g_lib[iw].added = 500;
    g_lib[iw2].playCount = 5;
    g_lib[iw2].skipCount = 1;
    g_lib[iw2].lastPlayed = 2000;
    g_lib[iw2].firstPlayed = 100;
    g_lib[iw2].added = 400;
    g_lib[iw2].rating = 80;
    g_lib.SetFavorite(iw2, true);  // the removed copy's heart moves to the copy kept, and comes back on undo
    const std::vector<PlayEvent> savedLog = PlayLog();
    SetPlayLog({{iw2, 1500, 60, PlayEvent::kCounted}, {iw, 1600, 60, PlayEvent::kCounted}, {ia, 1700, 60, PlayEvent::kCounted}});
    std::vector<Playlist> playlists(2);
    playlists[0].identity = 1;
    playlists[0].items = {iw2, ia, iw};  // already lists the kept copy: the extra entry goes
    playlists[1].identity = 2;
    playlists[1].items = {iw2, ia};
    // The WAV pair, with the first WAV kept and the second ticked.
    const std::vector<duplicates::Group> pair{{true, {iw, iw2}}};
    const std::vector<std::vector<bool>> ticks{{false, true}};
    size_t all = 0;
    const auto moves = duplicates::Plan(g_lib, pair, ticks, kInvalidTrack, &all);
    Check(moves.size() == 1 && moves[0].extra == w2 && moves[0].keep == w && !all &&
              duplicates::Plan(g_lib, pair, ticks, iw2).empty(),
          L"DUPLICATES the plan removes the ticked copy in favour of the unticked one, never a playing track");
    duplicates::Plan(g_lib, pair, {{true, true}}, kInvalidTrack, &all);
    Check(all == 1, L"DUPLICATES a song with every copy ticked is left alone");

    const auto cleanup = duplicates::Merge(g_lib, playlists, moves, {true});
    const Track& keep = g_lib[iw];
    Check(keep.playCount == 7 && keep.skipCount == 1 && keep.lastPlayed == 2000 && keep.firstPlayed == 100 && keep.added == 400 &&
              keep.rating == 80 && g_lib.Favorite(iw) && !g_lib.Favorite(iw2) &&
              g_lib[iw2].playCount == 0 && (g_lib[iw2].flags & Track::kMissing) && PlayLog()[0].id == iw &&
              PlayLog()[2].id == ia && playlists[0].items == std::vector<TrackId>{ia, iw} &&
              playlists[1].items == std::vector<TrackId>{iw, ia} && !playlists[0].history.undo.empty(),
          L"DUPLICATES plays, skips, dates, rating, favorites, listens and playlist places move to the copy kept");
    Check(duplicates::Merge(g_lib, playlists, moves, {false}).Empty(), L"DUPLICATES a copy that stayed on disk keeps its history");

    playlists[1].items.push_back(ia);  // changed since: left as it is
    size_t skipped = 0;
    const auto reread = duplicates::Undo(g_lib, playlists, cleanup, {true}, &skipped);
    Check(reread == std::vector<TrackId>{iw2} && g_lib[iw].playCount == 2 && g_lib[iw].lastPlayed == 1000 && g_lib[iw].added == 500 &&
              g_lib[iw].rating == 0 && g_lib.Favorite(iw2) && !g_lib.Favorite(iw) &&
              g_lib[iw2].playCount == 5 && g_lib[iw2].rating == 80 && !(g_lib[iw2].flags & Track::kMissing) &&
              PlayLog()[0].id == iw2 && PlayLog()[1].id == iw && playlists[0].items == std::vector<TrackId>{iw2, ia, iw} && skipped == 1,
          L"DUPLICATES undo returns the history, favorites, listens and unchanged playlists to the restored copy");
    SetPlayLog(std::vector<PlayEvent>(savedLog));
    g_lib = Library();
}

// The scanner sends a folder's listing in chunks (ScanResult.first/complete); the merge must
// behave exactly as with one result per folder. Synthetic chunks drive OnScanResult directly:
// moves found across chunks, files still listed later, missing tracks, the Inbox, and the
// first-scan fast path that does not defer new files.
#endif
void TestScanMerge() {
    using namespace app;
    testlog::Batch batch;
    batch.Next(L"SCANMERGE folder membership and moves found across chunks");
    Check(!PathIsUnder(L"C:\\Music\\a.flac", L"") && PathIsUnder(L"C:\\Music\\a.flac", L"C:\\Music") &&
              !PathIsUnder(L"C:\\MusicOther\\a.flac", L"C:\\Music"),
          L"SCANMERGE folder membership rejects empty roots and partial folder names");
    const std::wstring scope = L"C:\\ScanMerge";
    auto add = [](const wchar_t* path, uint64_t size, uint64_t time, uint32_t plays) {
        TrackId id = g_lib.Add(path);
        Track& t = g_lib[id];
        t.flags = (uint16_t)(Track::kInLibrary | Track::kLoaded);
        t.fileSize = size;
        t.fileTime = time;
        t.playCount = plays;
        return id;
    };
    auto post = [&](bool initial, bool first, bool complete, bool rootOk, std::vector<ScanFile> files) {
        OnScanResult(new ScanResult{scope, rootOk, initial, first, complete, std::move(files)}, false);
    };
    auto reset = [&] {
        g_lib = Library();
        g.playlists = {{L"Library", {}, PlaylistKind::Library}};
        g.active = 0;
    };
    std::vector<ScanFile> none;

    // A move found across chunks keeps the track, its stats and its playlists: the new file
    // waits for the whole listing before it may take a gone track's place.
    reset();
    g.inboxEnabled = true;
    TrackId t2 = add(L"C:\\ScanMerge\\Album\\01 Song.flac", 111, 222, 7);
    post(false, true, false, true, {{L"C:\\ScanMerge\\Other\\01 Song.flac", 111, 222}});
    bool held = g_lib.Count() == 1 && g_lib.Find(L"C:\\ScanMerge\\Album\\01 Song.flac") == t2 && g_lib[t2].playCount == 7;
    post(false, false, true, true, {});
    Check(held && g_lib.Count() == 1 && g_lib.Find(L"C:\\ScanMerge\\Other\\01 Song.flac") == t2 && g_lib[t2].playCount == 7,
          L"SCANMERGE a move found across chunks renames the track, no duplicate (%zu tracks)", g_lib.Count());

    // A destination indexed by another root or import keeps its row; the stale row is hidden as
    // missing instead of remaining live beside it.
    batch.Next(L"SCANMERGE indexed destinations and still-listed files are not treated as moves");
    reset();
    TrackId stale = add(L"C:\\ScanMerge\\Z\\Song.flac", 111, 222, 7);
    post(false, true, false, true, {{L"C:\\ScanMerge\\A\\Song.flac", 111, 222}});
    TrackId destination = add(L"C:\\ScanMerge\\A\\Song.flac", 111, 222, 0);
    post(false, false, true, true, {});
    Check(g_lib.Count() == 2 && (g_lib[stale].flags & Track::kMissing) &&
              !(g_lib[destination].flags & Track::kMissing) && g_lib[destination].InLibrary() &&
              g_lib[stale].playCount == 7,
          L"SCANMERGE a move onto an already indexed path leaves one visible track");

    // The track's old file appears in a later chunk: the new file is a new track, nothing moves.
    reset();
    TrackId t3 = add(L"C:\\ScanMerge\\Album\\01 Song.flac", 111, 222, 7);
    post(false, true, false, true, {{L"C:\\ScanMerge\\Other\\01 Song.flac", 111, 222}});
    post(false, false, true, true, {{L"C:\\ScanMerge\\Album\\01 Song.flac", 111, 222}});
    Check(g_lib.Count() == 2 && g_lib.Find(L"C:\\ScanMerge\\Album\\01 Song.flac") == t3 &&
              g_lib.Find(L"C:\\ScanMerge\\Other\\01 Song.flac") != UINT32_MAX,
          L"SCANMERGE a still-listed file is not taken as moved (%zu tracks)", g_lib.Count());

    // Tracks gone from the scope are missing; tracks outside it are untouched.
    batch.Next(L"SCANMERGE deletions, automatic additions and Inbox waits");
    reset();
    TrackId t4 = add(L"C:\\ScanMerge\\Album\\Gone.flac", 1, 2, 0);
    TrackId outside = add(L"C:\\Elsewhere\\Kept.flac", 1, 2, 0);
    post(false, true, true, true, {});
    Check((g_lib[t4].flags & Track::kMissing) && !(g_lib[outside].flags & Track::kMissing),
          L"SCANMERGE a deleted file is missing, one outside the folder is not");

    // Automatic additions still respect existing Inbox tracks and exclusions.
    reset();
    g.inboxEnabled = false;
    TrackId kept = add(L"C:\\ScanMerge\\Album\\Kept.flac", 1, 2, 0);
    TrackId waiting = add(L"C:\\ScanMerge\\Album\\Waiting.flac", 3, 4, 0);
    g_lib[waiting].flags |= Track::kInbox;
    TrackId excluded = add(L"C:\\ScanMerge\\Album\\Excluded.flac", 5, 6, 0);
    g_lib[excluded].flags = Track::kExcluded | Track::kLoaded;
    post(false, true, false, true, {{L"C:\\ScanMerge\\Album\\Kept.flac", 1, 2},
                                   {L"C:\\ScanMerge\\Album\\Waiting.flac", 3, 4},
                                   {L"C:\\ScanMerge\\Album\\Excluded.flac", 5, 6},
                                   {L"C:\\ScanMerge\\Album\\Automatic.flac", 7, 8}});
    post(false, false, true, true, {});
    TrackId automatic = g_lib.Find(L"C:\\ScanMerge\\Album\\Automatic.flac");
    Check(automatic != kNone && g_lib[automatic].InLibrary() && !(g_lib[automatic].flags & Track::kInbox) &&
              !(g_lib[kept].flags & Track::kMissing) && (g_lib[waiting].flags & Track::kInbox) &&
              (g_lib[excluded].flags & Track::kExcluded) && !g_lib[excluded].InLibrary(),
          L"SCANMERGE automatic additions enter the library without accepting Inbox tracks or restoring exclusions");

    // A new file in a folder whose tracks may have moved waits and joins the Inbox when requested.
    reset();
    g.inboxEnabled = true;
    TrackId t5 = add(L"C:\\ScanMerge\\Album\\Kept.flac", 1, 2, 0);
    post(false, true, false, true, {{L"C:\\ScanMerge\\Album\\Kept.flac", 1, 2}, {L"C:\\ScanMerge\\Album\\New.flac", 3, 4}});
    post(false, false, true, true, {});
    TrackId added = g_lib.Find(L"C:\\ScanMerge\\Album\\New.flac");
    Check(added != UINT32_MAX && (g_lib[added].flags & Track::kInbox) && !(g_lib[t5].flags & Track::kMissing),
          L"SCANMERGE a new file waits for the listing and joins the Inbox");

    // The first scan of an empty library adds files as their chunks arrive.
    batch.Next(L"SCANMERGE first scans, malformed paths and unreachable roots");
    reset();
    post(true, true, false, true, {{L"C:\\ScanMerge\\A.flac", 1, 2}, {L"C:\\ScanMerge\\B.flac", 3, 4}});
    bool early = g_lib.Count() == 2;
    post(true, false, true, true, {{L"C:\\ScanMerge\\C.flac", 5, 6}});
    Check(early && g_lib.Count() == 3 && (g_lib[g_lib.Find(L"C:\\ScanMerge\\A.flac")].flags & Track::kInLibrary),
          L"SCANMERGE an empty library adds files as they arrive (%zu tracks)", g_lib.Count());

    // A malformed cue entry or an over-long path can reach a scan batch without being a legal
    // library path. It is skipped instead of indexing past the end of the track store.
    reset();
    std::wstring badPath = L"C:\\ScanMerge\\Bad";
    badPath += L'\x01';
    badPath += L"Name.flac";
    post(true, true, true, true, {{badPath, 1, 2}});
    Check(g_lib.Count() == 0, L"SCANMERGE a path the library can't represent is skipped (%zu tracks)", g_lib.Count());

    // An unreachable root marks nothing missing.
    reset();
    TrackId t7 = add(L"C:\\ScanMerge\\Album\\Kept.flac", 1, 2, 0);
    post(false, true, true, false, {});
    Check(!(g_lib[t7].flags & Track::kMissing), L"SCANMERGE an unreachable root marks nothing missing");

    batch.Next(L"SCANMERGE late incomplete chunks and ReplayGain retries");
    reset();
    TrackId locked = add(L"C:\\ScanMerge\\Locked\\Song.flac", 11, 22, 7);
    post(false, true, false, true, {{L"C:\\ScanMerge\\Other\\Song.flac", 11, 22}});
    post(false, false, true, false, {});
    Check(!(g_lib[locked].flags & Track::kMissing) && g_lib.Path(locked) == L"C:\\ScanMerge\\Locked\\Song.flac" &&
              g_lib.Count() == 2 && g_lib[locked].playCount == 7,
          L"SCANMERGE a late incomplete chunk cannot infer a deletion or move from an unreadable folder");

    reset();
    TrackId retry = add(L"C:\\ScanMerge\\Retry.wav", 1, 2, 0);
    g_lib[retry].flags |= Track::kRgScanFailed;
    post(false, true, true, true, {{L"C:\\ScanMerge\\Retry.wav", 1, 2}});
    bool remembered = (g_lib[retry].flags & Track::kRgScanFailed) != 0;
    post(false, true, true, true, {{L"C:\\ScanMerge\\Retry.wav", 3, 4}});
    Check(remembered && !(g_lib[retry].flags & Track::kRgScanFailed),
          L"SCANMERGE failed ReplayGain attempts are retried only when the file changes");

    // The tag reads queued above must not leak into a later run.
    {
        std::lock_guard<std::mutex> lock(g.tagMx);
        g.tagQueue.clear();
        g.tagBatch.clear();
        g.tagBatchInFlight = false;
    }
    g_lib = Library();
    g.playlists = {{L"Library", {}, PlaylistKind::Library}};
    g.active = 0;
}
