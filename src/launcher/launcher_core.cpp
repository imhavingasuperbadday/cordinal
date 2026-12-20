// Core implementation for cordinal-launcher: GitHub Releases JSON parsing, WinHTTP streaming
// download with CNG SHA-256 verification and atomic file replacement, and PE version inspection.
#include "launcher_core.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winhttp.h>
#include <bcrypt.h>
#include <shlobj.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstring>

namespace launcher {

std::wstring FromUtf8(std::string_view utf8) {
    if (utf8.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), (int)utf8.size(), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), (int)utf8.size(), out.data(), n);
    return out;
}

std::string ToUtf8(std::wstring_view wide) {
    if (wide.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, wide.data(), (int)wide.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), (int)wide.size(), out.data(), n, nullptr, nullptr);
    return out;
}

std::wstring FormatBytes(uint64_t bytes) {
    wchar_t buf[64]{};
    if (bytes >= 1024ull * 1024ull)
        swprintf_s(buf, L"%.2f MB", (double)bytes / 1048576.0);
    else if (bytes >= 1024ull)
        swprintf_s(buf, L"%.0f KB", (double)bytes / 1024.0);
    else
        swprintf_s(buf, L"%llu B", (unsigned long long)bytes);
    return buf;
}

std::string NormalizeVersion(std::string_view tag) {
    while (!tag.empty() && (tag.front() == 'v' || tag.front() == 'V' || tag.front() == ' ')) tag.remove_prefix(1);
    while (!tag.empty() && tag.back() == ' ') tag.remove_suffix(1);
    return std::string(tag);
}

static std::vector<int> SplitVersionParts(std::string_view v) {
    std::string norm = NormalizeVersion(v);
    std::vector<int> parts;
    size_t i = 0;
    while (i < norm.size()) {
        int val = 0;
        bool any = false;
        while (i < norm.size() && norm[i] >= '0' && norm[i] <= '9') {
            val = val * 10 + (norm[i] - '0');
            any = true;
            ++i;
        }
        if (any) parts.push_back(val);
        if (i < norm.size() && norm[i] == '.') ++i;
        else break;
    }
    return parts;
}

int CompareVersions(std::string_view a, std::string_view b) {
    auto pa = SplitVersionParts(a), pb = SplitVersionParts(b);
    size_t n = std::max(pa.size(), pb.size());
    for (size_t i = 0; i < n; ++i) {
        int va = i < pa.size() ? pa[i] : 0;
        int vb = i < pb.size() ? pb[i] : 0;
        if (va != vb) return va < vb ? -1 : 1;
    }
    return 0;
}

bool ValidatePe64Header(std::string_view prefix) {
    if (prefix.size() < 64) return false;
    if (prefix[0] != 'M' || prefix[1] != 'Z') return false;
    uint32_t pe = 0;
    memcpy(&pe, prefix.data() + 0x3C, 4);
    if (pe > prefix.size() - 26) return false;
    if (memcmp(prefix.data() + pe, "PE\0\0", 4) != 0) return false;
    uint16_t machine = 0, magic = 0;
    memcpy(&machine, prefix.data() + pe + 4, 2);
    memcpy(&magic, prefix.data() + pe + 24, 2);
    return machine == 0x8664 && magic == 0x020B;
}

// --- Minimal, safe JSON reader for GitHub Releases API ----------------------------------------------
namespace {

struct JsonCursor {
    std::string_view s;
    size_t p = 0;

    void SkipWs() {
        while (p < s.size() && (s[p] == ' ' || s[p] == '\t' || s[p] == '\r' || s[p] == '\n')) ++p;
    }
    bool Consume(char c) {
        SkipWs();
        if (p < s.size() && s[p] == c) { ++p; return true; }
        return false;
    }
    bool ReadString(std::string& out) {
        SkipWs();
        if (p >= s.size() || s[p] != '"') return false;
        ++p;
        out.clear();
        while (p < s.size()) {
            char c = s[p++];
            if (c == '"') return true;
            if (c == '\\') {
                if (p >= s.size()) return false;
                char e = s[p++];
                switch (e) {
                    case '"': case '\\': case '/': out.push_back(e); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u':
                        if (p + 4 > s.size()) return false;
                        p += 4;
                        out.push_back('?');
                        break;
                    default: out.push_back(e); break;
                }
            } else {
                out.push_back(c);
            }
        }
        return false;
    }
    bool ReadUint(uint64_t& out) {
        SkipWs();
        if (p >= s.size() || s[p] < '0' || s[p] > '9') return false;
        uint64_t v = 0;
        while (p < s.size() && s[p] >= '0' && s[p] <= '9') {
            v = v * 10 + (uint64_t)(s[p++] - '0');
        }
        out = v;
        return true;
    }
    bool SkipValue(int depth = 0) {
        if (depth > 32) return false;
        SkipWs();
        if (p >= s.size()) return false;
        char c = s[p];
        if (c == '"') { std::string tmp; return ReadString(tmp); }
        if (c == '{') {
            ++p;
            if (Consume('}')) return true;
            for (;;) {
                std::string k;
                if (!ReadString(k) || !Consume(':') || !SkipValue(depth + 1)) return false;
                if (Consume('}')) return true;
                if (!Consume(',')) return false;
            }
        }
        if (c == '[') {
            ++p;
            if (Consume(']')) return true;
            for (;;) {
                if (!SkipValue(depth + 1)) return false;
                if (Consume(']')) return true;
                if (!Consume(',')) return false;
            }
        }
        while (p < s.size() && s[p] != ',' && s[p] != '}' && s[p] != ']' &&
               s[p] != ' ' && s[p] != '\r' && s[p] != '\n' && s[p] != '\t') ++p;
        return true;
    }
};

std::string LowerAscii(std::string_view in) {
    std::string out(in);
    for (char& c : out) if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    return out;
}

void ParseAssetObject(JsonCursor& cur, ReleaseAsset& out) {
    if (!cur.Consume('{')) return;
    if (cur.Consume('}')) return;
    for (;;) {
        std::string key;
        if (!cur.ReadString(key) || !cur.Consume(':')) return;
        if (key == "name") {
            cur.ReadString(out.name);
        } else if (key == "browser_download_url") {
            cur.ReadString(out.downloadUrl);
        } else if (key == "size") {
            cur.ReadUint(out.size);
        } else if (key == "digest") {
            std::string d;
            if (cur.ReadString(d)) {
                if (d.rfind("sha256:", 0) == 0) out.sha256 = LowerAscii(std::string_view(d).substr(7));
            } else {
                cur.SkipValue();
            }
        } else {
            if (!cur.SkipValue()) return;
        }
        if (cur.Consume('}')) return;
        if (!cur.Consume(',')) return;
    }
}

}  // namespace

ReleaseInfo ParseReleaseJson(std::string_view json) {
    ReleaseInfo info;
    JsonCursor cur{json, 0};
    if (!cur.Consume('{')) {
        info.error = L"Unexpected response from GitHub.";
        return info;
    }
    if (cur.Consume('}')) return info;
    for (;;) {
        std::string key;
        if (!cur.ReadString(key) || !cur.Consume(':')) break;
        if (key == "tag_name") {
            cur.ReadString(info.tag);
            info.version = NormalizeVersion(info.tag);
        } else if (key == "html_url") {
            cur.ReadString(info.htmlUrl);
        } else if (key == "published_at") {
            std::string dt;
            if (cur.ReadString(dt)) info.publishedAt = dt.size() >= 10 ? dt.substr(0, 10) : dt;
        } else if (key == "assets") {
            if (cur.Consume('[')) {
                if (!cur.Consume(']')) {
                    for (;;) {
                        ReleaseAsset asset;
                        ParseAssetObject(cur, asset);
                        std::string lname = LowerAscii(asset.name);
                        if (lname == "cordinal.exe") info.fullAsset = std::move(asset);
                        else if (lname == "cordinal-lite.exe") info.liteAsset = std::move(asset);
                        if (cur.Consume(']')) break;
                        if (!cur.Consume(',')) break;
                    }
                }
            }
        } else {
            if (!cur.SkipValue()) break;
        }
        if (cur.Consume('}')) break;
        if (!cur.Consume(',')) break;
    }
    info.ok = !info.tag.empty();
    if (!info.ok && info.error.empty()) info.error = L"No release tag found in GitHub response.";
    return info;
}

// --- Local inspection & preferences -----------------------------------------------------------------

std::wstring LauncherDir() {
    std::wstring exe(32768, L'\0');
    DWORD n = GetModuleFileNameW(nullptr, exe.data(), (DWORD)exe.size());
    if (!n || n >= exe.size()) return L".";
    exe.resize(n);
    size_t slash = exe.find_last_of(L"\\/");
    return slash == std::wstring::npos ? L"." : exe.substr(0, slash);
}

static bool FileExists(const std::wstring& path) {
    DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring FindEditionPath(const std::wstring& dir, Edition ed) {
    const wchar_t* name = (ed == Edition::Lite) ? kLiteExeName : kFullExeName;
    std::wstring direct = dir + L"\\" + name;
    if (FileExists(direct)) return direct;
    // Also check build\lite\cordinal-lite.exe when running out of a dev build\ folder.
    if (ed == Edition::Lite) {
        std::wstring nested = dir + L"\\lite\\" + name;
        if (FileExists(nested)) return nested;
    }
    return direct;
}

static std::string ReadExeVersion(const std::wstring& path) {
    DWORD dummy = 0;
    DWORD sz = GetFileVersionInfoSizeW(path.c_str(), &dummy);
    if (!sz) return {};
    std::vector<BYTE> buf(sz);
    if (!GetFileVersionInfoW(path.c_str(), 0, sz, buf.data())) return {};
    VS_FIXEDFILEINFO* fi = nullptr;
    UINT len = 0;
    if (!VerQueryValueW(buf.data(), L"\\", reinterpret_cast<void**>(&fi), &len) || !fi || len < sizeof(VS_FIXEDFILEINFO))
        return {};
    char out[64]{};
    unsigned major = HIWORD(fi->dwProductVersionMS);
    unsigned minor = LOWORD(fi->dwProductVersionMS);
    unsigned patch = HIWORD(fi->dwProductVersionLS);
    unsigned build = LOWORD(fi->dwProductVersionLS);
    if (build) snprintf(out, sizeof(out), "%u.%u.%u.%u", major, minor, patch, build);
    else snprintf(out, sizeof(out), "%u.%u.%u", major, minor, patch);
    return out;
}

LocalEdition InspectEdition(const std::wstring& dir, Edition ed) {
    LocalEdition out;
    out.path = FindEditionPath(dir, ed);
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(out.path.c_str(), GetFileExInfoStandard, &data) ||
        (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
        return out;
    }
    out.installed = true;
    out.size = ((uint64_t)data.nFileSizeHigh << 32) | data.nFileSizeLow;
    out.version = ReadExeVersion(out.path);
    return out;
}

static std::wstring ConfigPath() {
    wchar_t env[MAX_PATH]{};
    DWORD n = GetEnvironmentVariableW(L"CORDINAL_DATA", env, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        CreateDirectoryW(env, nullptr);
        return std::wstring(env) + L"\\launcher.ini";
    }
    PWSTR appData = nullptr;
    std::wstring dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &appData)) && appData) {
        dir = std::wstring(appData) + L"\\cordinal";
        CoTaskMemFree(appData);
        CreateDirectoryW(dir.c_str(), nullptr);
        return dir + L"\\launcher.ini";
    }
    return LauncherDir() + L"\\launcher.ini";
}

Edition LoadDefaultEdition() {
    std::wstring path = ConfigPath();
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return Edition::Ask;
    char buf[256]{};
    DWORD read = 0;
    ReadFile(h, buf, sizeof(buf) - 1, &read, nullptr);
    CloseHandle(h);
    std::string_view text(buf, read);
    if (text.find("Default=lite") != std::string_view::npos) return Edition::Lite;
    if (text.find("Default=full") != std::string_view::npos) return Edition::Full;
    return Edition::Ask;
}

void SaveDefaultEdition(Edition ed) {
    static std::atomic<unsigned> serial{0};
    std::wstring path = ConfigPath();
    std::wstring tmp = path + L".tmp." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(++serial);
    const char* val = (ed == Edition::Lite) ? "[launcher]\r\nDefault=lite\r\n"
                    : (ed == Edition::Full) ? "[launcher]\r\nDefault=full\r\n"
                                            : "[launcher]\r\nDefault=ask\r\n";
    const DWORD len = (DWORD)strlen(val);
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    bool ok = WriteFile(h, val, len, &written, nullptr) && written == len;
    if (ok) ok = FlushFileBuffers(h) != FALSE;
    CloseHandle(h);
    if (ok) ok = MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
    if (!ok) DeleteFileW(tmp.c_str());
}

// --- WinHTTP helpers --------------------------------------------------------------------------------
namespace {

struct WinHttpHandle {
    HINTERNET h = nullptr;
    WinHttpHandle() = default;
    explicit WinHttpHandle(HINTERNET handle) : h(handle) {}
    ~WinHttpHandle() { if (h) WinHttpCloseHandle(h); }
    WinHttpHandle(const WinHttpHandle&) = delete;
    WinHttpHandle& operator=(const WinHttpHandle&) = delete;
    operator HINTERNET() const { return h; }
};

std::wstring WinErrorMessage(const wchar_t* prefix, DWORD code) {
    wchar_t buf[256]{};
    swprintf_s(buf, L"%ls (error %lu)", prefix, (unsigned long)code);
    return buf;
}

}  // namespace

ReleaseInfo FetchLatestRelease(const std::atomic<bool>& cancel) {
    ReleaseInfo info;
    if (cancel.load()) { info.error = L"Cancelled."; return info; }
    WinHttpHandle session(WinHttpOpen(kLauncherUserAgent, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                      WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session) { info.error = WinErrorMessage(L"Could not initialize WinHTTP", GetLastError()); return info; }
    WinHttpSetTimeouts(session, 10000, 10000, 10000, 15000);
    WinHttpHandle connect(WinHttpConnect(session, kReleasesApiHost, INTERNET_DEFAULT_HTTPS_PORT, 0));
    if (!connect) { info.error = WinErrorMessage(L"Could not connect to GitHub", GetLastError()); return info; }
    WinHttpHandle req(WinHttpOpenRequest(connect, L"GET", kReleasesApiPath, nullptr, WINHTTP_NO_REFERER,
                                         WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
    if (!req) { info.error = WinErrorMessage(L"Could not create GitHub request", GetLastError()); return info; }
    const wchar_t* headers = L"Accept: application/vnd.github+json\r\nX-GitHub-Api-Version: 2022-11-28\r\n";
    if (!WinHttpSendRequest(req, headers, (DWORD)-1, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(req, nullptr)) {
        info.error = L"Could not reach GitHub. Check your internet connection.";
        return info;
    }
    DWORD status = 0, statusSize = sizeof(status);
    WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX);
    if (status != 200) {
        wchar_t msg[128]{};
        swprintf_s(msg, L"GitHub returned HTTP %lu.", (unsigned long)status);
        info.error = msg;
        return info;
    }
    std::string body;
    body.reserve(16384);
    char buf[8192];
    for (;;) {
        if (cancel.load()) { info.error = L"Cancelled."; return info; }
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(req, &avail) || avail == 0) break;
        DWORD toRead = std::min<DWORD>(avail, (DWORD)sizeof(buf));
        DWORD got = 0;
        if (!WinHttpReadData(req, buf, toRead, &got) || got == 0) break;
        body.append(buf, got);
        if (body.size() > 2 * 1024 * 1024) break;
    }
    return ParseReleaseJson(body);
}

bool DownloadAndInstallAsset(const ReleaseAsset& asset, const std::wstring& targetPath,
                             const std::atomic<bool>& cancel, ProgressFn onProgress, void* progressCtx,
                             std::wstring& error) {
    if (asset.downloadUrl.empty()) {
        error = L"This edition is not attached to the latest GitHub release yet.";
        return false;
    }
    std::wstring url = FromUtf8(asset.downloadUrl);
    URL_COMPONENTSW uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256]{};
    wchar_t path[2048]{};
    uc.lpszHostName = host;
    uc.dwHostNameLength = (DWORD)std::size(host);
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = (DWORD)std::size(path);
    if (!WinHttpCrackUrl(url.c_str(), (DWORD)url.size(), 0, &uc) || uc.nScheme != INTERNET_SCHEME_HTTPS) {
        error = L"Invalid HTTPS download URL from GitHub.";
        return false;
    }
    WinHttpHandle session(WinHttpOpen(kLauncherUserAgent, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                      WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session) { error = WinErrorMessage(L"Could not initialize WinHTTP", GetLastError()); return false; }
    WinHttpSetTimeouts(session, 15000, 15000, 15000, 30000);
    DWORD redirect = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    WinHttpSetOption(session, WINHTTP_OPTION_REDIRECT_POLICY, &redirect, sizeof(redirect));
    WinHttpHandle connect(WinHttpConnect(session, host, uc.nPort, 0));
    if (!connect) { error = WinErrorMessage(L"Could not connect to download host", GetLastError()); return false; }
    WinHttpHandle req(WinHttpOpenRequest(connect, L"GET", path, nullptr, WINHTTP_NO_REFERER,
                                         WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
    if (!req) { error = WinErrorMessage(L"Could not start download request", GetLastError()); return false; }
    if (!WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(req, nullptr)) {
        error = L"Download failed: could not reach GitHub.";
        return false;
    }
    DWORD status = 0, statusSize = sizeof(status);
    WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX);
    if (status != 200) {
        wchar_t msg[128]{};
        swprintf_s(msg, L"GitHub download returned HTTP %lu.", (unsigned long)status);
        error = msg;
        return false;
    }
    uint64_t total = asset.size;
    wchar_t lenBuf[32]{};
    DWORD lenBufBytes = sizeof(lenBuf);
    if (WinHttpQueryHeaders(req, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX,
                            lenBuf, &lenBufBytes, WINHTTP_NO_HEADER_INDEX)) {
        uint64_t parsed = _wcstoui64(lenBuf, nullptr, 10);
        if (parsed > 0) total = parsed;
    }

    // Ensure parent directory exists.
    size_t slash = targetPath.find_last_of(L"\\/");
    if (slash != std::wstring::npos) CreateDirectoryW(targetPath.substr(0, slash).c_str(), nullptr);

    std::wstring tmpPath = targetPath + L".download." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
    HANDLE file = CreateFileW(tmpPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        error = WinErrorMessage(L"Could not write to install folder", GetLastError());
        return false;
    }

    // Optional SHA-256 verification via Windows CNG when GitHub supplies a digest.
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    const bool checkHash = asset.sha256.size() == 64;
    bool ok = true;
    if (checkHash) {
        if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0 ||
            BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) != 0) {
            error = L"Could not initialize SHA-256 verification.";
            ok = false;
        }
    }

    std::string headerPrefix;
    headerPrefix.reserve(1024);
    uint64_t downloaded = 0;
    ULONGLONG startMs = GetTickCount64();
    ULONGLONG lastReportMs = 0;
    std::vector<char> buf(65536);

    for (; ok;) {
        if (cancel.load()) {
            error = L"Download cancelled.";
            ok = false;
            break;
        }
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(req, &avail)) {
            error = WinErrorMessage(L"Connection interrupted", GetLastError());
            ok = false;
            break;
        }
        if (avail == 0) break;
        DWORD toRead = std::min<DWORD>(avail, (DWORD)buf.size());
        DWORD got = 0;
        if (!WinHttpReadData(req, buf.data(), toRead, &got)) {
            error = WinErrorMessage(L"Failed reading download stream", GetLastError());
            ok = false;
            break;
        }
        if (got == 0) break;
        if (headerPrefix.size() < 1024) {
            size_t take = std::min<size_t>(got, 1024 - headerPrefix.size());
            headerPrefix.append(buf.data(), take);
        }
        if (hash && BCryptHashData(hash, reinterpret_cast<PUCHAR>(buf.data()), got, 0) != 0) {
            error = L"SHA-256 verification failed during download.";
            ok = false;
            break;
        }
        DWORD written = 0;
        if (!WriteFile(file, buf.data(), got, &written, nullptr) || written != got) {
            error = WinErrorMessage(L"Disk write failed", GetLastError());
            ok = false;
            break;
        }
        downloaded += got;
        ULONGLONG now = GetTickCount64();
        if (onProgress && (now - lastReportMs >= 50 || (total && downloaded >= total))) {
            lastReportMs = now;
            double secs = std::max(0.001, (double)(now - startMs) / 1000.0);
            onProgress(progressCtx, {downloaded, total, (double)downloaded / secs});
        }
    }

    if (ok) {
        if (!FlushFileBuffers(file)) {
            error = WinErrorMessage(L"Could not flush downloaded file", GetLastError());
            ok = false;
        }
    }
    CloseHandle(file);

    std::string computedHex;
    if (hash) {
        BYTE digest[32]{};
        if (BCryptFinishHash(hash, digest, sizeof(digest), 0) == 0) {
            static const char kHex[] = "0123456789abcdef";
            computedHex.reserve(64);
            for (BYTE b : digest) {
                computedHex.push_back(kHex[b >> 4]);
                computedHex.push_back(kHex[b & 0xF]);
            }
        }
        BCryptDestroyHash(hash);
    }
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);

    if (ok && total > 0 && downloaded != total) {
        error = L"Download ended early before all bytes were received.";
        ok = false;
    }
    if (ok && !ValidatePe64Header(headerPrefix)) {
        error = L"Downloaded file is not a valid 64-bit Windows executable.";
        ok = false;
    }
    if (ok && checkHash && (computedHex.empty() || computedHex != asset.sha256)) {
        error = L"SHA-256 verification failed. The download was discarded.";
        ok = false;
    }
    if (ok) {
        if (!MoveFileExW(tmpPath.c_str(), targetPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            error = WinErrorMessage(L"Could not replace executable (is cordinal currently running?)", GetLastError());
            ok = false;
        }
    }
    if (!ok) DeleteFileW(tmpPath.c_str());
    return ok;
}

// --- Built-in self-test (--selftest) ----------------------------------------------------------------
#ifdef CORDINAL_LAUNCHER_STANDALONE
int RunSelfTest() {
    int failed = 0;
    auto check = [&](bool cond, const char* msg) {
        if (!cond) {
            fprintf(stderr, "FAIL: %s\n", msg);
            ++failed;
        }
    };
    check(NormalizeVersion("v0.1.22") == "0.1.22", "NormalizeVersion strips leading v");
    check(CompareVersions("0.1.21", "0.1.22") < 0, "CompareVersions 0.1.21 < 0.1.22");
    check(CompareVersions("v0.1.22", "0.1.22") == 0, "CompareVersions ignores leading v");
    check(CompareVersions("0.2.0", "0.1.99") > 0, "CompareVersions minor bump");

    const char* sampleJson = R"({
        "tag_name": "v0.1.22",
        "html_url": "https://github.com/imhavingasuperbadday/cordinal/releases/tag/v0.1.22",
        "published_at": "2026-12-05T19:00:00Z",
        "assets": [
            {"name": "cordinal.exe", "size": 2279424, "digest": "sha256:0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef", "browser_download_url": "https://github.com/imhavingasuperbadday/cordinal/releases/download/v0.1.22/cordinal.exe"},
            {"name": "cordinal-lite.exe", "size": 999424, "browser_download_url": "https://github.com/imhavingasuperbadday/cordinal/releases/download/v0.1.22/cordinal-lite.exe"}
        ]
    })";
    ReleaseInfo rel = ParseReleaseJson(sampleJson);
    check(rel.ok && rel.version == "0.1.22" && rel.publishedAt == "2026-12-05", "ParseReleaseJson tag and date");
    check(rel.fullAsset.name == "cordinal.exe" && rel.fullAsset.size == 2279424 && rel.fullAsset.sha256.size() == 64,
          "ParseReleaseJson full asset + digest");
    check(rel.liteAsset.name == "cordinal-lite.exe" && rel.liteAsset.size == 999424,
          "ParseReleaseJson lite asset");

    std::string fakePe(128, '\0');
    fakePe[0] = 'M'; fakePe[1] = 'Z';
    uint32_t peOff = 64;
    memcpy(fakePe.data() + 0x3C, &peOff, 4);
    memcpy(fakePe.data() + 64, "PE\0\0", 4);
    uint16_t mach = 0x8664, magic = 0x020B;
    memcpy(fakePe.data() + 68, &mach, 2);
    memcpy(fakePe.data() + 88, &magic, 2);
    check(ValidatePe64Header(fakePe), "ValidatePe64Header accepts valid x64 PE");
    fakePe[0] = 'X';
    check(!ValidatePe64Header(fakePe), "ValidatePe64Header rejects bad magic");

    if (!failed) printf("PASS: cordinal-launcher self-test (all checks passed)\n");
    return failed ? 1 : 0;
}
#endif

}  // namespace launcher
