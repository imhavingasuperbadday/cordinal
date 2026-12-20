// Process startup, single-instance forwarding and the message loop.
// Owns wWinMain and defines the one process-wide `g` App instance; the window
// procedure itself is in app_window.cpp. Startup orders theme and common-control
// setup before any window so nothing ever paints with default colors.
#include "app.h"
#include "app_keys.h"
#include "app_packs.h"
#include "app_shelf.h"
#include "app_web.h"
#include "app_editions.h"
#include "app_helpers.h"
#include "command_line.h"
#include "packed_image.h"

namespace app {

// The single App instance every module reaches shared state through.
App g;

// Single-instance: a second launch forwards its paths to the running window over
// WM_COPYDATA instead of opening a second one, then brings that window forward.
bool ForwardToRunningInstance(const std::vector<std::wstring>& args, bool addOnly) {
    HWND other = FindWindowW(kClassName, nullptr);
    if (!other) return false;
    if (!args.empty()) {
        // Send absolute paths: they are resolved against this process's working
        // directory, which may differ from the receiver's. Newline-separated
        // UTF-16; an empty join (all paths rejected) is still a valid wake-up.
        std::wstring joined;
        for (const auto& a : args) {
            // Size the buffer first: a deep library path is longer than MAX_PATH * 4, and falling
            // back to the raw argument would resolve it against the receiver's folder instead.
            DWORD needed = GetFullPathNameW(a.c_str(), 0, nullptr, nullptr);
            std::wstring full;
            if (needed) {
                full.resize(needed);
                DWORD got = GetFullPathNameW(a.c_str(), needed, full.data(), nullptr);
                if (got && got < needed) full.resize(got);
                else full.clear();
            }
            joined += (full.empty() ? a : full) + L"\n";
        }
        COPYDATASTRUCT cds{addOnly ? kCopyDataAddPaths : kCopyDataPaths, (DWORD)(joined.size() * sizeof(wchar_t)),
                           joined.data()};
        DWORD_PTR result = 0;
        SendMessageTimeoutW(other, WM_COPYDATA, 0, (LPARAM)&cds, SMTO_ABORTIFHUNG, 5000, &result);
    }
    if (IsIconic(other)) ShowWindow(other, SW_RESTORE);
    SetForegroundWindow(other);
    return true;
}

}  // namespace app

using namespace app;

int APIENTRY wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int showCmd) {
    RestorePackedImageProtection();  // no-op in native builds; see packed_image.h
    // Gather argv (skipping argv[0]) as the raw command line, before anything else
    // can consume it.
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::vector<std::wstring> args;
    for (int i = 1; i < argc; ++i) args.push_back(RepairTrailingQuote(argv[i]));
    LocalFree(argv);
    // Explorer's Add verb appends without playing; strip the switch before anything reads paths.
    const bool addOnly = TakeAddSwitch(args);
    // Safe mode starts without packs, helpers, custom theme, saved settings, or auto-resume:
    // --safe, --safe-mode, or Shift held while cordinal starts.
    const bool safe = TakeSafeModeSwitch(args) || GetAsyncKeyState(VK_SHIFT) < 0;
    // Diagnostics run in this same exe (or forward to cordinal-test.exe) and must
    // win over single-instance forwarding so they work while the player is open.
    if (auto testExit = RunTestMode(args)) return *testExit;
    if (auto commandExit = ForwardTransportCommand(args)) return *commandExit;
    bool openWeb = args.size() == 1 && args[0] == L"--web";
    if (openWeb) args.clear();
#ifndef CORDINAL_LITE
    bool forceLauncher = false;
    bool noLauncher = GetEnvironmentVariableW(L"CORDINAL_NO_LAUNCHER", nullptr, 0) > 0;
    for (auto it = args.begin(); it != args.end(); ) {
        if (*it == L"--launcher") { forceLauncher = true; it = args.erase(it); }
        else if (*it == L"--no-launcher") { noLauncher = true; it = args.erase(it); }
        else ++it;
    }
#endif
    if (ForwardToRunningInstance(args, addOnly)) return 0;

    HeapSetInformation(nullptr, HeapEnableTerminationOnCorruption, nullptr, 0);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    g.inst = inst;
    g.safeMode = safe;
    InitDataPaths();
#ifndef CORDINAL_LITE
    // Pop up cordinal-launcher.exe on launch unless a default is saved, bypassed
    // (--no-launcher / CORDINAL_NO_LAUNCHER), or opened in safe/web mode. Holding Ctrl
    // (or passing --launcher) reopens the picker to switch or change the default.
    if (!noLauncher && !safe && !openWeb) {
        if (GetAsyncKeyState(VK_CONTROL) < 0) forceLauncher = true;
        wchar_t def[8]{}, self[MAX_PATH]{};
        GetPrivateProfileStringW(L"launcher", L"Default", L"", def, 8, (g.dataDir + L"\\launcher.ini").c_str());
        GetModuleFileNameW(nullptr, self, MAX_PATH);
        std::wstring dir = DirectoryOf(self), target, param;
        if (!forceLauncher && !_wcsicmp(def, L"lite")) {
            target = dir + L"\\cordinal-lite.exe";
            if (GetFileAttributesW(target.c_str()) == INVALID_FILE_ATTRIBUTES) target = dir + L"\\lite\\cordinal-lite.exe";
            if (GetFileAttributesW(target.c_str()) == INVALID_FILE_ATTRIBUTES) { target.clear(); forceLauncher = true; }
        }
        if (target.empty() && (forceLauncher || _wcsicmp(def, L"full") != 0)) {
            target = dir + L"\\cordinal-launcher.exe";
            if (GetFileAttributesW(target.c_str()) == INVALID_FILE_ATTRIBUTES) target.clear();
            else if (forceLauncher) param = L"--choose";
        }
        if (!target.empty()) {
            for (const auto& a : args) param += (param.empty() ? L"\"" : L" \"") + a + L"\"";
            if ((INT_PTR)ShellExecuteW(nullptr, L"open", target.c_str(), param.empty() ? nullptr : param.c_str(), nullptr, SW_SHOWNORMAL) > 32)
                return 0;
        }
    }
#endif
    // Rich edit / list view / tab / status controls are used throughout, so register
    // their classes once up front.
    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_WIN95_CLASSES | ICC_BAR_CLASSES | ICC_TAB_CLASSES | ICC_LISTVIEW_CLASSES |
                                              ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);
    InstallCrashReports();
    // Packs come first: their themes, fonts and functions are part of the first frame. Helpers come
    // before the menu bar, which lists them, and before the scanner, which counts their files as audio.
    LoadPacks(safe);
    LoadHelpers(safe);
    // Theme is read before the window exists; invalid values clamp to Light.
    g.themeMode = safe ? ThemeMode::Light : ReadSavedTheme();
    ApplyTheme();  // brushes and menu theme before any window exists

    // Main window class; the equalizer is a separate top-level class (app_window.cpp).
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(IDI_APP));
    wc.hIconSm = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                                   GetSystemMetrics(SM_CYSMICON), 0);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kClassName;
    RegisterClassExW(&wc);
    RegisterAppClass(kEqClass, EqProc);
    RegisterAppClass(kHeadphonesClass, HeadphonesProc);

    // Default size is 1120x720 at 96 DPI, scaled to the system DPI so the first
    // frame is already right on high-DPI monitors.
    UINT sysDpi = GetDpiForSystem();
    HMENU menu = BuildMenu();
    HWND hwnd = CreateWindowExW(0, kClassName, kAppName, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT,
                                CW_USEDEFAULT, MulDiv(1120, sysDpi, 96), MulDiv(720, sysDpi, 96), nullptr, menu,
                                inst, nullptr);
    if (!hwnd) return 1;
    // The bar above was built before WM_CREATE loaded the preferences; RebuildMenuBar builds the keys too.
    if (g.essentialMenus) RebuildMenuBar();
    else g.accel = BuildAccelerators();
    SyncMenuBar();
    if (g.safeMode) ShowWindow(hwnd, showCmd);
    else RestoreWindowPlacement(showCmd);
    UpdateWindow(hwnd);
    if (!args.empty()) {
        g.startupPaths = true;
        AddPaths(args, !addOnly);  // paths from our own command line
    }
    // The first frame is on screen; finish tray/media/headset startup from the message loop.
    PostMessageW(hwnd, WM_APP_STARTUP, 0, 0);
    if (openWeb) PostMessageW(hwnd, WM_APP_WEB, 1, 0);

    // Message loop. Modeless dialogs get the message first so their editing keys and
    // Tab handling keep working; only then are main-window keys and accelerators
    // translated. Order here is significant.
    MSG msg{};
    ULONGLONG lastFrameCheck = 0;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (PaletteDialogMessage(&msg)) continue;
        if (PlayerViewKey(&msg)) continue;
        if (KeyboardShortcutsDialogMessage(&msg)) continue;
        if (EditionDialogMessage(&msg)) continue;
        if (PreferencesDialogMessage(&msg)) continue;
        if (EqualizerDialogMessage(&msg)) continue;
        if (WebDialogMessage(&msg)) continue;
        if (TagEditorDialogMessage(&msg)) continue;
        if (AlbumMakerDialogMessage(&msg)) continue;
        if (ShelfDialogMessage(&msg)) continue;
        if (TagParseDialogMessage(&msg)) continue;
        if (AlbumTaggerDialogMessage(&msg)) continue;
        if (DuplicatesDialogMessage(&msg)) continue;
        if (LintDialogMessage(&msg)) continue;
        if (AutoEditorDialogMessage(&msg)) continue;
        if (FormatDialogMessage(&msg)) continue;
        if (StartupDefaultsDialogMessage(&msg)) continue;
        if (ListenBrainzDialogMessage(&msg)) continue;
        if (OrganizeDialogMessage(&msg)) continue;
        if (CopyDialogMessage(&msg)) continue;
        if (SendToPhoneDialogMessage(&msg)) continue;
        if (ConvertDialogMessage(&msg)) continue;
        if (RipDialogMessage(&msg)) continue;
        if (IpodDialogMessage(&msg)) continue;
        if (CoverSearchDialogMessage(&msg)) continue;
        if (ArtistInfoDialogMessage(&msg)) continue;
        if (WebFetchDialogMessage(&msg)) continue;
        if (ReleaseRadarDialogMessage(&msg)) continue;
        if (BackupDialogMessage(&msg)) continue;
        if (RecentAdditionsDialogMessage(&msg)) continue;
        if (RegionMouse(msg)) continue;  // the seek bar's section menu (app_region.cpp)
        if (TranslateMainKey(&msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
        // Windows normally delivers input and paint before synthesizing WM_TIMER.
        // Give due player frames a turn even during a continuous drag or repaint.
        if ((msg.message == WM_MOUSEMOVE || msg.message == WM_PAINT) && g.seek && g.hwnd) {
            ULONGLONG now = GetTickCount64();
            if (now - lastFrameCheck < 12) continue;
            lastFrameCheck = now;
            MSG timer{};
            for (int i = 0; i < 4 && g.hwnd &&
                 PeekMessageW(&timer, g.hwnd, WM_TIMER, WM_TIMER, PM_REMOVE); ++i) {
                if (timer.message == WM_QUIT) {
                    PostQuitMessage((int)timer.wParam);
                    break;
                }
                DispatchMessageW(&timer);
            }
            if (g.seek && IsWindowVisible(g.seek)) UpdateWindow(g.seek);
        }
    }
    // Release process-owned GDI objects after the loop exits (WM_QUIT).
    DestroyAcceleratorTable(g.accel);
    for (HFONT* font : {&g.font, &g.fontBold, &g.fontTitle, &g.fontSymbol, &g.fontArt,
                        &g.fontIcons, &g.fontIconsBig, &g.fontIconsHuge}) {
        if (*font) DeleteObject(*font);
        *font = nullptr;
    }
    if (g.fieldBrush) DeleteObject(g.fieldBrush);
    if (g.surfaceBrush) DeleteObject(g.surfaceBrush);
    if (wc.hIconSm) DestroyIcon(wc.hIconSm);
    CoUninitialize();
    IniFlush();  // a setting changed after the closing save, before its delayed write
    FinishProfileRestore();
    return (int)msg.wParam;
}
