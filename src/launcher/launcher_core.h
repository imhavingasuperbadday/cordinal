// Core logic for cordinal-launcher: official GitHub release discovery, streaming HTTPS download
// with atomic replacement, PE version inspection, and launcher preference persistence.
#pragma once
#include <atomic>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace launcher {

inline constexpr const wchar_t* kRepoOwner = L"imhavingasuperbadday";
inline constexpr const wchar_t* kRepoName = L"cordinal";
inline constexpr const wchar_t* kReleasesApiHost = L"api.github.com";
inline constexpr const wchar_t* kReleasesApiPath = L"/repos/imhavingasuperbadday/cordinal/releases/latest";
inline constexpr const wchar_t* kReleasesPageUrl = L"https://github.com/imhavingasuperbadday/cordinal/releases/latest";
inline constexpr const wchar_t* kRepoPageUrl = L"https://github.com/imhavingasuperbadday/cordinal";
inline constexpr const wchar_t* kFullExeName = L"cordinal.exe";
inline constexpr const wchar_t* kLiteExeName = L"cordinal-lite.exe";
inline constexpr const wchar_t* kLauncherUserAgent = L"cordinal-launcher/0.1.21 (https://github.com/imhavingasuperbadday/cordinal)";

enum class Edition { Ask = 0, Lite = 1, Full = 2 };

struct ReleaseAsset {
    std::string name;
    std::string downloadUrl;
    std::string sha256;  // optional hex digest (64 chars) if provided by GitHub API
    uint64_t size = 0;
};

struct ReleaseInfo {
    bool ok = false;
    std::string tag;          // e.g. "v0.1.22"
    std::string version;      // normalized without leading 'v', e.g. "0.1.22"
    std::string htmlUrl;      // release page URL
    std::string publishedAt;  // ISO-8601 date prefix e.g. "2026-12-05"
    ReleaseAsset fullAsset;
    ReleaseAsset liteAsset;
    std::wstring error;
};

struct LocalEdition {
    bool installed = false;
    std::wstring path;
    std::string version;
    uint64_t size = 0;
};

struct DownloadProgress {
    uint64_t downloaded = 0;
    uint64_t total = 0;
    double bytesPerSec = 0.0;
};

// Pure helpers (unit-tested by --selftest).
std::string NormalizeVersion(std::string_view tag);
int CompareVersions(std::string_view a, std::string_view b);
ReleaseInfo ParseReleaseJson(std::string_view json);
bool ValidatePe64Header(std::string_view prefix);
std::wstring FormatBytes(uint64_t bytes);
std::wstring FromUtf8(std::string_view utf8);
std::string ToUtf8(std::wstring_view wide);

// Local inspection & launcher preferences.
std::wstring LauncherDir();
std::wstring FindEditionPath(const std::wstring& dir, Edition ed);
LocalEdition InspectEdition(const std::wstring& dir, Edition ed);
Edition LoadDefaultEdition();
void SaveDefaultEdition(Edition ed);

// Network operations (blocking; call on a worker thread).
using ProgressFn = void (*)(void* ctx, const DownloadProgress& progress);
ReleaseInfo FetchLatestRelease(const std::atomic<bool>& cancel);
bool DownloadAndInstallAsset(const ReleaseAsset& asset, const std::wstring& targetPath,
                             const std::atomic<bool>& cancel, ProgressFn onProgress, void* progressCtx,
                             std::wstring& error);

// Runs built-in unit tests; returns 0 on pass, nonzero on failure.
int RunSelfTest();

}  // namespace launcher
