// Standalone cordinal-launcher.exe entry point. Shares the compact Win32 picker dialog
// with cordinal.exe (src/launcher/launcher_dialog.cpp) and exposes --selftest.
#include "launcher_dialog.h"
#include <shellapi.h>
#include <string>
#include <vector>

int APIENTRY wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::vector<std::wstring> forwardArgs;
    bool forcePicker = (GetAsyncKeyState(VK_CONTROL) < 0) || (GetAsyncKeyState(VK_SHIFT) < 0);
    for (int i = 1; i < argc; ++i) {
        std::wstring a(argv[i]);
        if (a == L"--selftest") {
            LocalFree(argv);
            return launcher::RunSelfTest();
        }
        if (a == L"--choose" || a == L"--launcher") {
            forcePicker = true;
            continue;
        }
        forwardArgs.push_back(std::move(a));
    }
    LocalFree(argv);

    if (!forcePicker) {
        launcher::Edition def = launcher::LoadDefaultEdition();
        if (def == launcher::Edition::Lite || def == launcher::Edition::Full) {
            launcher::LocalEdition loc = launcher::InspectEdition(launcher::LauncherDir(), def);
            if (loc.installed) {
                std::vector<std::wstring> args = forwardArgs;
                if (def == launcher::Edition::Full) args.insert(args.begin(), L"--no-launcher");
                if (launcher::LaunchEditionProcess(loc.path, args)) return 0;
            }
        }
    }

    launcher::RunLauncherDialog(inst, forwardArgs, /*inProcessFull=*/false, 101);
    return 0;
}
