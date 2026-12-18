#pragma once

// Resolve the optional companion relative to the player, regardless of the working directory.
// Also support players in the checkout's build and build/unpacked directories.
inline std::wstring GroveScript() {
    std::wstring path(32768, L'\0');
    DWORD n = GetModuleFileNameW(nullptr, path.data(), (DWORD)path.size());
    if (!n || n >= path.size()) return {};
    path.resize(n);
    for (int level = 0; level < 3; ++level) {
        const auto end = path.find_last_of(L"/\\");
        if (end == std::wstring::npos) break;
        path.resize(end);
        std::wstring script = path + L"/tools/grove/grove.py";
        if (GetFileAttributesW(script.c_str()) != INVALID_FILE_ATTRIBUTES) return script;
        const std::wstring dir = path.substr(path.find_last_of(L"/\\") + 1);
        if (dir != L"fast" && dir != L"unpacked" && dir != L"build" && dir != L"build-linux") break;
    }
    return {};
}
