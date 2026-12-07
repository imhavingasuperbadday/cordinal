// Lightweight Win32 picker window shared by cordinal.exe (on launch) and cordinal-launcher.exe.
#pragma once
#include "launcher_core.h"
#include <windows.h>
#include <string>
#include <vector>

namespace launcher {

enum class LauncherOutcome {
    Cancelled = 0,
    RunFullInProcess = 1,  // Caller (cordinal.exe) should continue booting the full player.
    LaunchedExternal = 2,  // Launcher spawned cordinal.exe or cordinal-lite.exe; caller should exit.
};

// Launches targetExe with forwarded arguments; returns true on success.
bool LaunchEditionProcess(const std::wstring& targetExe, const std::vector<std::wstring>& args);

// Shows the compact edition picker (cordinal vs cordinal lite) with a "Set as default" checkbox
// and built-in official GitHub installer/updater.
// When inProcessFull is true (called from cordinal.exe), picking Full returns RunFullInProcess
// without spawning a second process.
LauncherOutcome RunLauncherDialog(HINSTANCE inst, const std::vector<std::wstring>& forwardArgs,
                                  bool inProcessFull, int iconResId);

}  // namespace launcher
