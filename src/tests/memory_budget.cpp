// The memory budget: the real player, started on a private desktop with a throwaway profile, must
// stay inside kBudgets in each everyday state, and its native image inside kProgramBudget. A
// regression fails at the change that caused it, with the owner that grew. See docs/memory.md.
#include "command_line.h"
#include "memory_report.h"
#include "selftest_common.h"

#include <thread>

#include <tlhelp32.h>

namespace {

constexpr double kMiB = 1048576.0;

// Budgets for the native player, in MiB of private working set (Task Manager's "Memory"). Each sits
// about 10% above what the scenario measured when it was set (November 9, 2026), so ordinary noise
// passes and a real regression does not. Budgets only move down: raising one needs the
// maintainer's agreement and a reason in docs/memory.md. After a saving, lower the budget to keep
// it; the log says when a scenario is far enough below its budget for that.
struct Budget {
    const wchar_t* scenario;
    const wchar_t* what;
    double memory;
};
constexpr Budget kBudgets[] = {
    // Start-up states, tightened December 7, 2026 after lazy-loading dbghelp.dll, trimming the
    // engine ring to 1.0 s (384 KB), idle-exiting ThumbLoader/PeakService/ArtWorker threads,
    // slowing idle headset polling, and releasing hidden art/waveform/disc surfaces (docs/memory.md):
    // 3.87, 4.42 and 7.34 MB, against 4.01, 4.52 and 7.47 MB before.
    {L"empty", L"first start: no library, album view", 4.35},
    {L"tracks", L"2,000-track library, track list", 4.9},
    // The album view idle and playing: 7.34 and 9.25 MB on December 7, 2026.
    {L"albums", L"2,000-track library, album view with covers", 8.1},
    {L"playing", L"2,000-track library, album view, playing", 10.25},
    // Lightweight mode (app_lightweight.cpp): 3.71 MB on December 7, 2026 (hidden cover art released).
    {L"lightweight", L"2,000-track library, playing in Lightweight mode", 4.15},
    // The mini player (app_mini.cpp) opened over the playing album view, and from Lightweight mode:
    // 7.05 and 4.14 MB on December 7, 2026.
    {L"mini", L"2,000-track library, playing in the mini player", 7.85},
    {L"mini-lightweight", L"2,000-track library, playing in the mini player in Lightweight mode", 4.75},
};

// A packed build expands the whole native image into private memory, so every byte of program
// adds a byte to every packed scenario above: a packed player's figure is the native one plus
// about this much. The native image was 5.21 MiB when the budget was set.
// Raised from 5.5 on November 16, 2026: the FLAC encoder, album tagging and duplicate finder landed
// since, and the image measured 5.51 MB.
// Raised from 5.75 on November 20, 2026: Save music from the web added the SoundCloud, YouTube
// and Spotify resolvers and the download queue, and the image measured 5.76 MB.
// Raised from 6.00 to 6.05 on November 21, 2026: discovery in Keep playing like this added the
// MusicBrainz chooser and its preview queue, and the image measured 6.02 MB. Its code is cold
// (opt-in, and only a few kilobytes are touched when it runs), so the packed player gains less
// than the image check assumes.
// Raised from 6.05 to 6.10 on November 22, 2026, with the maintainer's agreement: the TimeStretch
// stereo phase vocoder (cb092d4, that morning) grew the image from 6.02 to 6.05 MB, past the
// budget the day before had set. The same day's unwind re-proof restored tables eight files
// needed again, offset by seven new no-unwind files, so the rest of that pass nets zero here
// (docs/memory.md, "Idle work taken out of scans, startup and the caches"). Lowered to 5.95 on
// November 23, 2026: library sync added 62 KB of code, and the Opus and MP3 decoders' 246 KB of
// lookup tables moved from .bss to the heap at first use, leaving the image at 5.90 MB
// (docs/memory.md, "Sync between PCs, and decoder tables off the image"). Lowered to 5.91 on November
// 24, 2026: check-unwind.py now reads the real instructions, which cleared five more files to build
// without unwinding, and the image measured 5.86 MB (docs/size.md, "Essentials menus"). Lowered to 5.905
// on November 26, 2026: seven more no-unwind files paid for the uninstalled-game question and left the
// image a page smaller, at 5.902 MB (docs/size.md, "Uninstalled Steam games"). Lowered to 5.35 on
// November 26, 2026: removing std::filesystem/iostream/list/vector_algorithms, trimming iPod tables
// and duplicate zlib/CRC/Base64/UrlEncode, moving cold .bss tables to lazy heap, switching std::sort
// to SortObjects, and taking non-bottleneck codecs off /O2 /Ob3 brought the image to 5.305 MiB.
// Raised from 5.35 to 5.55 on November 28, 2026, with the maintainer's agreement: 13 new native
// encoders (WebM/Opus, AIFF, Ogg Opus, ALAC, TTA, WavPack, APE, Ogg Vorbis, HE-AAC v1/v2, AC-3,
// E-AC-3, WMA, Musepack) plus Always play after and status-bar battery brought the image to 5.50 MiB.
// All encoder code sits in cold chunks in cdpack and stays compressed until Convert runs (docs/memory.md).
// Raised from 5.55 to 5.65 on November 30, 2026, with the maintainer's agreement: Core/UX
// improvements (offline tag splitter, user-pasted mix chapters, inline single-cell editing,
// sidebar contextual panel, scrubbable moodbar, and empty-column controls) plus Rockbox sync
// brought the native image to ~5.55 MiB (docs/memory.md).
// Raised from 5.65 to 5.70 on December 1, 2026: real-time synced lyrics engine (Enhanced LRC
// word-by-word sweep, instrumental breaks, live timing offset, Focus/Expand view, ID3v2 SYLT, and
// LrcLib search fallback) added ~23 KB native (~13 KB packed, all in cold chunks; docs/memory.md).
// Raised from 5.70 to 5.80 on December 1, 2026: intent-aware online discovery search (curated
// playlist consensus, charts, artist top tracks) and the dedicated Online browse tab (album-cover
// Grid/List, fullscreen expand, background cover decode with strict unload; docs/memory.md).
// Raised from 5.80 to 5.90 on December 3, 2026: Send to phone (Quick Drop QR + Apple Shortcut/NFC
// /drop server and native multi-NIC, certificate-pinned LocalSend v2.1 sender with SChannel TLS
// client and streaming SHA-256; all state is lazily created and all code sits in cold cdpack chunks,
// docs/memory.md).
// Raised from 5.90 to 6.15 on December 7, 2026, with the maintainer's agreement: Shelf (3D Bookshelf,
// Crate, optical Disc Tray, Tag Doctor superpowers, and lightweight 32-bit BGRA 3D software renderer;
// all 3D surfaces and thumbnail caches are allocated only while Shelf is active and freed on leave,
// keeping all runtime working-set scenarios within their existing budgets; docs/memory.md).
// Raised from 6.15 to 6.25 on December 20, 2026, with the maintainer's agreement: Spotify theme visual
// overhaul, fast 8-worker cover loader with atomic disk thumbnail cache, upgraded recommendations,
// Spotify playlist tools, separate Spotify queue, and opt-in Library playlists strip (native image
// measured 6.20 MiB; all Spotify surfaces/workers are freed when leaving Spotify mode; docs/memory.md).
// Raised from 6.25 to 6.35 on December 20, 2026, with the maintainer's agreement: unified top-level
// Listening history (Overview discovery-year stream, per-year On this day, personal history facts,
// merged Recent plays timeline), Lean back blurred-cover Now Playing mode, Spotify streaming history
// JSON / history.csv undoable play-log import, and .cue / EAC & XLD .log sidecar MusicBrainz Disc-ID
// tagging (native image measured 6.26 MiB; all new code lives in cold cdpack chunks and Lean back frees
// its 48x48 blur buffer on close, so every runtime working-set scenario stays within budget; docs/memory.md).
constexpr double kProgramBudget = 6.35;

// Where the budgets are heading: what the packed release player should show in Task Manager while
// playing. docs/memory.md has the plan; the log reports the distance on every run.
constexpr double kTarget = 10.0;

constexpr unsigned kTracks = 2000, kAlbumSize = 10;

std::wstring ExePath() {
    std::wstring path(32768, L'\0');
    path.resize(GetModuleFileNameW(nullptr, path.data(), (DWORD)path.size()));
    return path;
}

// A 600 px cover, as large as a typical embedded or folder image after the resizes most taggers do.
std::string CoverBitmap() {
    BITMAPFILEHEADER file{};
    BITMAPINFOHEADER info{};
    constexpr int side = 600;
    file.bfType = 0x4D42;
    file.bfOffBits = sizeof(file) + sizeof(info);
    file.bfSize = file.bfOffBits + side * side * 4;
    info.biSize = sizeof(info);
    info.biWidth = info.biHeight = side;
    info.biPlanes = 1;
    info.biBitCount = 32;
    std::string image(reinterpret_cast<const char*>(&file), sizeof(file));
    image.append(reinterpret_cast<const char*>(&info), sizeof(info));
    for (int i = 0; i < side * side; ++i) image += {char(i), char(i >> 4), char(i >> 8), '\xff'};
    return image;
}

bool WriteUtf16Ini(const std::wstring& path, const std::wstring& text) {
    std::string bytes("\xFF\xFE", 2);
    bytes.append(reinterpret_cast<const char*>(text.data()), text.size() * sizeof(wchar_t));
    return WriteTestBytes(path, bytes);
}

struct Player {
    PROCESS_INFORMATION process{};
    HWND window = nullptr;
};

HWND MainWindowOf(DWORD pid) {
    struct Search { DWORD pid; HWND found; } search{pid, nullptr};
    EnumWindows([](HWND window, LPARAM data) {
        auto* s = reinterpret_cast<Search*>(data);
        DWORD owner = 0;
        wchar_t name[64];
        GetWindowThreadProcessId(window, &owner);
        if (owner == s->pid && GetClassNameW(window, name, 64) && !wcscmp(name, app::kClassName)) {
            s->found = window;
            return FALSE;
        }
        return TRUE;
    }, (LPARAM)&search);
    return search.found;
}

// A player that has just given its memory back (Lightweight mode) pages its code in again to answer, which
// on a busy machine can outlast one wait; a second ask tells slow from silent.
std::wstring RequestReport(HWND window, const std::wstring& path) {
    DeleteFileW(path.c_str());
    COPYDATASTRUCT data{kCopyDataMemoryReport, (DWORD)(path.size() * sizeof(wchar_t)), (void*)path.data()};
    DWORD_PTR result = 0;
    bool answered = false;
    for (int attempt = 0; attempt < 2 && !answered; ++attempt)
        answered = SendMessageTimeoutW(window, WM_COPYDATA, 0, (LPARAM)&data, SMTO_ABORTIFHUNG, 10000, &result) && result;
    if (!answered) return {};
    std::string text = ReadTestBytes(path);
    DeleteFileW(path.c_str());
    return FromUtf8(text);
}

double Field(const std::wstring& report, const wchar_t* name) {
    const size_t at = report.find(name);
    return at == std::wstring::npos ? -1 : _wtof(report.c_str() + at + wcslen(name));
}

// Builds a profile in another process: the library globals of this one belong to the other suites.
bool PrepareProfile(const std::wstring& profile, const std::wstring& flac) {
    const std::wstring command = QuoteArg(ExePath()) + L" --memory-profile " + QuoteArg(profile) + L" " + QuoteArg(flac);
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    std::wstring line = command;
    if (!CreateProcessW(nullptr, line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process))
        return false;
    if (WaitForSingleObject(process.hProcess, 120000) != WAIT_OBJECT_0) TerminateProcess(process.hProcess, 1);
    DWORD code = 1;
    GetExitCodeProcess(process.hProcess, &code);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return code == 0;
}

// Starts the player with its own profile and caches on the given desktop; waits for its window.
bool Launch(Player& player, const std::wstring& exe, const std::wstring& profile, const std::wstring& args,
            const std::wstring& desktop) {
    std::wstring environment;
    if (wchar_t* block = GetEnvironmentStringsW()) {
        for (const wchar_t* at = block; *at; at += wcslen(at) + 1)
            if (_wcsnicmp(at, L"CORDINAL_DATA=", 14) && _wcsnicmp(at, L"__COMPAT_LAYER=", 15)) environment.append(at).push_back(L'\0');
        FreeEnvironmentStringsW(block);
    }
    environment.append(L"CORDINAL_DATA=" + profile).push_back(L'\0');
    environment.append(L"CORDINAL_NO_LAUNCHER=1").push_back(L'\0');
    environment.append(L"__COMPAT_LAYER=RunAsInvoker").push_back(L'\0');
    environment.push_back(L'\0');
    std::wstring line = QuoteArg(exe) + (args.empty() ? L"" : L" " + args);
    std::wstring desk = desktop;
    STARTUPINFOW startup{sizeof(startup)};
    startup.lpDesktop = desk.data();
    if (!CreateProcessW(exe.c_str(), line.data(), nullptr, nullptr, FALSE, CREATE_UNICODE_ENVIRONMENT,
                        environment.data(), nullptr, &startup, &player.process)) return false;
    for (ULONGLONG until = GetTickCount64() + 20000; !player.window && GetTickCount64() < until; Sleep(50))
        player.window = MainWindowOf(player.process.dwProcessId);
    return player.window != nullptr;
}

void Close(Player& player) {
    if (player.window) PostMessageW(player.window, WM_CLOSE, 0, 0);
    if (player.process.hProcess && WaitForSingleObject(player.process.hProcess, 15000) != WAIT_OBJECT_0)
        TerminateProcess(player.process.hProcess, 1);
    if (player.process.hProcess) CloseHandle(player.process.hProcess);
    if (player.process.hThread) CloseHandle(player.process.hThread);
    player = {};
}

struct Measured {
    std::wstring report;
    double memory = -1;
    std::vector<std::wstring> modules;  // every DLL the player had mapped, lower case
};

// System DLLs only some features need. tools/build.ps1 delay-loads them, so a session that never
// uses those features never maps them; each one mapped costs private pages and heap.
constexpr const wchar_t* kOnDemandDlls[] = {L"winhttp.dll", L"ws2_32.dll", L"iphlpapi.dll", L"bcrypt.dll",
                                            L"hid.dll", L"setupapi.dll", L"xmllite.dll", L"comdlg32.dll",
                                            L"d2d1.dll", L"dbghelp.dll"};

std::vector<std::wstring> ModulesOf(DWORD pid) {
    std::vector<std::wstring> names;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, pid);
    if (snapshot == INVALID_HANDLE_VALUE) return names;
    MODULEENTRY32W entry{sizeof(entry)};
    for (BOOL more = Module32FirstW(snapshot, &entry); more; more = Module32NextW(snapshot, &entry)) {
        std::wstring name = entry.szModule;
        for (wchar_t& c : name) c = towlower(c);
        names.push_back(std::move(name));
    }
    CloseHandle(snapshot);
    return names;
}

// What a scenario's player does after its own measurement, measuring again after each step: a
// command posted to the main window, then a settle. Following on from another scenario's player
// saves a start and a settle of its own.
struct FollowOn {
    UINT command;
    DWORD wait;
    Measured* into;
};

// One scenario: a fresh copy of the prepared profile, the player started, settled, then asked;
// then each follow-on in turn. The mini scenario opens the mini player before its measurement.
Measured Measure(const std::wstring& exe, const std::wstring& base, const std::wstring& scratch, const wchar_t* scenario,
                 const std::wstring& desktop, const std::vector<FollowOn>& then = {}) {
    Measured result;
    const std::wstring profile = scratch + L"\\" + scenario;
    std::error_code error;
    std::filesystem::remove_all(profile, error);
    CreateDirectoryW(profile.c_str(), nullptr);
    const bool empty = !wcscmp(scenario, L"empty");
    if (!empty && !CopyFileW((base + L"\\library.cdb").c_str(), (profile + L"\\library.cdb").c_str(), FALSE)) return result;
    // Muted, with no first-run reviews; the track list or the album view as the scenario asks.
    // Lightweight mode shows only the notification-area icon, so the mini player is opened on its own.
    std::wstring ini = L"[Player]\r\nVolume=0\r\n[Library]\r\nView=";
    ini += !wcscmp(scenario, L"tracks") ? L"0" : L"2";
    ini += L"\r\n[Suggestions]\r\nSavingModeChosen=1\r\n[Lightweight]\r\nShows=0\r\n";
    if (!WriteUtf16Ini(profile + L"\\settings.ini", ini)) return result;
    Player player;
    const bool playing = !wcscmp(scenario, L"playing") || !wcscmp(scenario, L"mini");
    const std::wstring args = playing ? QuoteArg(base + L"\\media\\album-0\\track-0.flac") : L"";
    if (!Launch(player, exe, profile, args, desktop)) {
        Close(player);
        return result;
    }
    // Startup work (first paint, covers for the visible albums, the device on first play) settles
    // within a few seconds; the second report is the steady state the budget is about.
    Sleep(6000);
    const std::wstring file = scratch + L"\\" + scenario + L"-report.txt";
    auto measure = [&](Measured& into, DWORD settle) {
        RequestReport(player.window, file);
        Sleep(settle);
        into.report = RequestReport(player.window, file);
        into.memory = Field(into.report, L"memory ") * kMiB;
        into.modules = ModulesOf(player.process.dwProcessId);
    };
    if (!wcscmp(scenario, L"mini")) {
        PostMessageW(player.window, WM_COMMAND, app::IDM_MINI_PLAYER, 0);
        Sleep(2000);
    }
    measure(result, 2000);
    for (const FollowOn& step : then) {
        PostMessageW(player.window, WM_COMMAND, step.command, 0);
        Sleep(step.wait);
        measure(*step.into, 1500);
    }
    Close(player);
    return result;
}

size_t NativeImageSize(const std::wstring& exe) {
    const std::string bytes = ReadTestBytes(exe);
    if (bytes.size() < sizeof(IMAGE_DOS_HEADER)) return 0;
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(bytes.data());
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew + sizeof(IMAGE_NT_HEADERS64) > bytes.size()) return 0;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(bytes.data() + dos->e_lfanew);
    return nt->Signature == IMAGE_NT_SIGNATURE ? nt->OptionalHeader.SizeOfImage : 0;
}

// Whether cdpack packed the file: its loader's section, CDPX, is in the section table. A detached
// image (cdpack format 4) is no larger than its file, so the size alone no longer tells.
bool PackedByCdpack(const std::wstring& exe) {
    const std::string bytes = ReadTestBytes(exe);
    if (bytes.size() < sizeof(IMAGE_DOS_HEADER)) return false;
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(bytes.data());
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew + sizeof(IMAGE_NT_HEADERS64) > bytes.size()) return false;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(bytes.data() + dos->e_lfanew);
    const size_t table = dos->e_lfanew + offsetof(IMAGE_NT_HEADERS64, OptionalHeader) + nt->FileHeader.SizeOfOptionalHeader;
    for (size_t i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        if (table + (i + 1) * sizeof(IMAGE_SECTION_HEADER) > bytes.size()) return false;
        const auto* section = reinterpret_cast<const IMAGE_SECTION_HEADER*>(bytes.data() + table) + i;
        if (!memcmp(section->Name, "CDPX", 5)) return true;
    }
    return false;
}

// Runs every scenario against the player; the callback sees each result as it arrives. The player
// runs on a private desktop so nothing appears on screen, and only a thread on that desktop can
// find its window and send it a message: this thread may own windows already, so a new one does.
bool RunScenarios(const std::wstring& exe, const std::wstring& flac, const std::wstring& scratch,
                  const std::function<void(const Budget&, const Measured&)>& each) {
    SHCreateDirectoryExW(nullptr, scratch.c_str(), nullptr);
    const std::wstring base = scratch + L"\\library";
    if (!PrepareProfile(base, flac)) return false;
    const std::wstring name = L"CordinalMemoryBudget-" + std::to_wstring(GetCurrentProcessId());
    HDESK desktop = CreateDesktopW(name.c_str(), nullptr, nullptr, 0, GENERIC_ALL, nullptr);
    if (!desktop) return false;
    std::vector<Measured> results(std::size(kBudgets));
    bool entered = false;
    std::thread worker([&] {
        if (!(entered = SetThreadDesktop(desktop))) return;
        auto index = [](const wchar_t* scenario) {
            return (size_t)(std::find_if(std::begin(kBudgets), std::end(kBudgets), [&](const Budget& b) {
                return !wcscmp(b.scenario, scenario);
            }) - std::begin(kBudgets));
        };
        // The playing player goes on into Lightweight mode (on, then past its trim two seconds in), then
        // opens the mini player as the notification-area menu does.
        const size_t lightweight = index(L"lightweight"), miniLightweight = index(L"mini-lightweight");
        for (size_t i = 0; i < std::size(kBudgets); ++i) {
            if (i == lightweight || i == miniLightweight) continue;  // measured by the playing scenario's player
            std::vector<FollowOn> then;
            if (!wcscmp(kBudgets[i].scenario, L"playing"))
                then = {{app::IDM_LIGHTWEIGHT, 3000, &results[lightweight]},
                        {app::IDM_MINI_PLAYER, 3000, &results[miniLightweight]}};
            results[i] = Measure(exe, base, scratch, kBudgets[i].scenario, name, then);
        }
    });
    worker.join();
    CloseDesktop(desktop);
    for (size_t i = 0; entered && i < std::size(kBudgets); ++i) each(kBudgets[i], results[i]);
    return entered;
}

}  // namespace

// --memory-profile <dir> <flac>: the scenarios' library, built in its own process. Albums of ten
// distinct tracks backed by local copies of one fixture, with a folder cover per album; every track is
// already measured, so the steady state is not an automatic ReplayGain scan.
int RunMemoryProfile(const std::vector<std::wstring>& args) {
    if (args.size() < 3) return 2;
    const std::wstring profile = args[1], media = profile + L"\\media";
    std::error_code error;
    std::filesystem::remove_all(profile, error);
    SHCreateDirectoryExW(nullptr, media.c_str(), nullptr);
    TagData tags;
    if (!ReadTags(args[2], tags)) return 3;
    // One cover file, linked into every album folder: the views decode each folder's copy on its own.
    const std::wstring cover = media + L"\\cover.bmp";
    if (!WriteTestBytes(cover, CoverBitmap())) return 4;
    std::wstring trackSource;
    for (unsigned i = 0; i < kTracks; ++i) {
        const unsigned album = i / kAlbumSize;
        const std::wstring folder = media + L"\\album-" + std::to_wstring(album);
        if (i % kAlbumSize == 0) {
            CreateDirectoryW(folder.c_str(), nullptr);
            const std::wstring link = folder + L"\\cover.png";
            if (!CreateHardLinkW(link.c_str(), cover.c_str(), nullptr) && !CopyFileW(cover.c_str(), link.c_str(), TRUE))
                return 4;
        }
        const std::wstring path = folder + L"\\track-" + std::to_wstring(i % kAlbumSize) + L".flac";
        // Keep links inside this run. When NTFS runs out of links for one file, seed the next batch.
        if (trackSource.empty() || !CreateHardLinkW(path.c_str(), trackSource.c_str(), nullptr)) {
            if (!CopyFileW(args[2].c_str(), path.c_str(), TRUE)) return 5;
            trackSource = path;
        }
        const TrackId id = g_lib.Add(path);
        tags.title = "Song " + std::to_string(i);
        tags.album = "Album " + std::to_string(album);
        tags.artist = "Artist " + std::to_string(album % 37);
        tags.genre = album % 3 ? "Rock" : "Jazz";
        g_lib.ApplyTags(id, tags);
        g_lib[id].flags |= Track::kInLibrary | Track::kRgScanned;
        g_lib[id].rgTrackGain = -600;
    }
    std::vector<Playlist> playlists{{L"Library", {}, PlaylistKind::Library}};
    return SaveLibrary(profile + L"\\library.cdb", playlists) ? 0 : 6;
}

// --memory-report [player.exe] [fixtures]: with no arguments, the running player's report. With a
// player, the budget scenarios against it (a packed build, an older build) without failing on them.
int RunMemoryReport(const std::vector<std::wstring>& args) {
    if (args.size() < 2) {
        HWND window = FindWindowW(app::kClassName, nullptr);
        if (!window) {
            fwprintf(stderr, L"cordinal is not running.\n");
            return 1;
        }
        wchar_t temp[MAX_PATH];
        GetTempPathW(MAX_PATH, temp);
        const std::wstring report = RequestReport(window, std::wstring(temp) + L"cordinal-memory-" +
                                                              std::to_wstring(GetCurrentProcessId()) + L".txt");
        fwprintf(stdout, L"%ls", report.empty() ? L"The player did not answer.\n" : report.c_str());
        return report.empty();
    }
    wchar_t full[32768];
    GetFullPathNameW(args[1].c_str(), 32768, full, nullptr);
    const std::wstring exe = full;
    GetFullPathNameW((args.size() > 2 ? args[2] : L"build\\fixtures").c_str(), 32768, full, nullptr);
    const std::wstring flac = std::wstring(full) + L"\\media\\sine.flac";
    const std::wstring scratch = DirectoryOf(ExePath()) + L"\\memory-report-" + std::to_wstring(GetCurrentProcessId());
    fwprintf(stdout, L"%ls\nnative image %.2f MB\n\n", exe.c_str(), NativeImageSize(exe) / kMiB);
    const bool ran = RunScenarios(exe, flac, scratch, [](const Budget& budget, const Measured& measured) {
        fwprintf(stdout, L"[%ls] %ls\n%ls\n", budget.scenario, budget.what,
                 measured.report.empty() ? L"no report\n" : measured.report.c_str());
        fflush(stdout);
    });
    std::error_code error;
    std::filesystem::remove_all(scratch, error);
    return ran ? 0 : 1;
}

void TestMemoryBudget(const std::wstring& root, const std::wstring& scratch) {
#ifdef CORDINAL_LITE
    const std::wstring exe = DirectoryOf(ExePath()) + L"\\cordinal-lite.exe";
#else
    const std::wstring exe = DirectoryOf(ExePath()) + L"\\cordinal.exe";
#endif
    if (!Ready(GetFileAttributesW(exe.c_str()) != INVALID_FILE_ATTRIBUTES, L"the player is built beside the test companion"))
        return;
    const size_t image = NativeImageSize(exe);
    if (!Ready(image > 0, L"the player beside the companion is a readable executable")) return;
    // Detached builds can release startup pages before the playing sample. Keep the native
    // pre-trim budgets separate so a larger allocation still shows up there.
    if (PackedByCdpack(exe)) {
        const bool ran = RunScenarios(exe, root + L"\\media\\sine.flac", scratch + L"\\memory-budget",
                                      [](const Budget& budget, const Measured& measured) {
            fwprintf(g_log, L"memory-budget %ls (packed):\n%ls", budget.scenario, measured.report.c_str());
            if (!Ready(measured.memory > 0, L"the packed player answered a memory report")) return;
            if (wcscmp(budget.scenario, L"playing")) return;
            const double program = Field(measured.report, L"  program ");
            Check(measured.memory / kMiB <= kTarget && program > 0 && program <= 2.0,
                  L"packed playback after startup: %.2f MB total, %.2f MB program (limits %.1f and 2.0 MB)",
                  measured.memory / kMiB, program, kTarget);
        });
        Ready(ran, L"packed memory-budget profile and private desktop");
        return;
    }
    if (image >= 2 * ReadTestBytes(exe).size()) {
        testlog::Skip(L"memory-budget: UPX builds have no detached image");
        return;
    }
    const double imageMb = image / kMiB;
    // build.bat fast (build\fast\) links without /LTCG or ICF, so its image runs a megabyte or more over a
    // budget set for the shipping link. Its RAM scenarios still count; the image is checked by a normal build.
    const std::wstring dir = DirectoryOf(ExePath());
    const bool fastBuild = dir.size() >= 5 && !_wcsicmp(dir.c_str() + dir.size() - 5, L"\\fast");
    if (fastBuild)
        testlog::Skip(L"memory-budget: a fast build's image is not the shipping link's; test.bat -Suite memory-budget checks it");
    else
        Check(imageMb <= kProgramBudget, L"native image %.2f MB is within its %.2f MB budget: a packed build holds all of "
              L"it in private memory, so trim code or raise kProgramBudget with a reason in docs/memory.md", imageMb,
              kProgramBudget);
    const bool ran = RunScenarios(exe, root + L"\\media\\sine.flac", scratch + L"\\memory-budget",
                                  [imageMb](const Budget& budget, const Measured& measured) {
        fwprintf(g_log, L"memory-budget %ls (%ls):\n%ls", budget.scenario, budget.what, measured.report.c_str());
        const double mb = measured.memory / kMiB;
        if (!Ready(measured.memory > 0, L"the player answered a memory report")) return;
        Check(mb <= budget.memory, L"%ls: %.2f MB of private working set is within its %.2f MB budget; the report "
              L"above names the owner that grew", budget.scenario, mb, budget.memory);
        // Nothing in these two states looks anything up online, serves the web player or talks to a device.
        const bool quiet = !wcscmp(budget.scenario, L"empty") || !wcscmp(budget.scenario, L"tracks");
        if (quiet && Ready(!measured.modules.empty(), L"the player's module list")) {
            for (const wchar_t* dll : kOnDemandDlls)
                Check(std::find(measured.modules.begin(), measured.modules.end(), dll) == measured.modules.end(),
                      L"%ls: %ls is not mapped until a feature uses it (/DELAYLOAD in tools/build.ps1)",
                      budget.scenario, dll);
        }
        // The system media controls' WinRT activation costs about 0.4 MB; they start with the first
        // track that has something to report, not at startup (app_platform.cpp, EnsureMediaControls).
        const bool unplayed = !wcscmp(budget.scenario, L"empty") || !wcscmp(budget.scenario, L"tracks") ||
                              !wcscmp(budget.scenario, L"albums");
        if (unplayed)
            Check(measured.report.find(L"media controls: not started") != std::wstring::npos,
                  L"%ls: the system media controls have not started before the first track", budget.scenario);
        if (!wcscmp(budget.scenario, L"playing"))
            Check(measured.report.find(L"media controls: started") != std::wstring::npos,
                  L"playing: the first track started the system media controls");
        if (mb < budget.memory * 0.85)
            fwprintf(g_log, L"memory-budget %ls: %.2f MB is well under %.2f MB; lower the budget to keep the saving\n",
                     budget.scenario, mb, budget.memory);
        if (!wcscmp(budget.scenario, L"playing"))
            fwprintf(g_log, L"memory-budget target: a packed player would show about %.1f MB while playing (native "
                     L"%.2f + image %.2f); the target is %.1f MB\n", mb + imageMb, mb, imageMb, kTarget);
    });
    Ready(ran, L"memory-budget profile and private desktop");
}
