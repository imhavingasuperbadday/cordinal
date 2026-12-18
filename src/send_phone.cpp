// Send to phone (send_phone.h): ephemeral LAN-only Quick Drop QR + /drop server and a native,
// multi-NIC, certificate-pinned, parallel-streaming LocalSend v2.1 sender.
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "send_phone.h"
#include "cue.h"
#include "library.h"
#include "web_internal.h"
#include "web_tls.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>

namespace sendphone {
namespace {

#ifdef _WIN32
using Socket = SOCKET;
constexpr Socket kBadSocket = INVALID_SOCKET;
void CloseSocket(Socket s) { if (s != kBadSocket) closesocket(s); }
void ShutdownSocket(Socket s) { if (s != kBadSocket) shutdown(s, SD_BOTH); }
bool WouldBlock() {
    int e = WSAGetLastError();
    return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS;
}
void EnsureSockets() {
    static const bool ok = [] { WSADATA d{}; return WSAStartup(MAKEWORD(2, 2), &d) == 0; }();
    (void)ok;
}
#else
using Socket = int;
constexpr Socket kBadSocket = -1;
void CloseSocket(Socket s) { if (s >= 0) close(s); }
void ShutdownSocket(Socket s) { if (s >= 0) shutdown(s, SHUT_RDWR); }
bool WouldBlock() { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINPROGRESS || errno == EINTR; }
void EnsureSockets() {}
#endif

constexpr uint16_t kLocalSendPort = 53317;
constexpr const char* kLocalSendMulticast = "224.0.0.167";
constexpr size_t kStreamChunk = 256 * 1024;
constexpr size_t kMaxHttpResponse = 64 * 1024;
constexpr size_t kMaxParallelUploads = 3;

void SetNonBlocking(Socket s) {
#ifdef _WIN32
    u_long nb = 1;
    ioctlsocket(s, FIONBIO, &nb);
#else
    fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_NONBLOCK);
#endif
}

bool WaitSocket(Socket s, bool write, unsigned ms) {
    fd_set fds;
    FD_ZERO(&fds);
    FD_SET(s, &fds);
    timeval tv{(long)(ms / 1000), (long)(ms % 1000) * 1000};
    return select((int)(s + 1), write ? nullptr : &fds, write ? &fds : nullptr, nullptr, &tv) > 0;
}

std::string HexLower(std::string_view raw) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(raw.size() * 2);
    for (unsigned char c : raw) {
        out += kHex[c >> 4];
        out += kHex[c & 15];
    }
    return out;
}

std::string Base64Encode(std::string_view raw) {
    static constexpr char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((raw.size() + 2) / 3) * 4);
    size_t i = 0;
    while (i + 3 <= raw.size()) {
        uint32_t n = ((uint32_t)(uint8_t)raw[i] << 16) | ((uint32_t)(uint8_t)raw[i + 1] << 8) | (uint8_t)raw[i + 2];
        out += kB64[(n >> 18) & 63]; out += kB64[(n >> 12) & 63];
        out += kB64[(n >> 6) & 63]; out += kB64[n & 63];
        i += 3;
    }
    if (i < raw.size()) {
        uint32_t n = (uint32_t)(uint8_t)raw[i] << 16;
        if (i + 1 < raw.size()) n |= (uint32_t)(uint8_t)raw[i + 1] << 8;
        out += kB64[(n >> 18) & 63];
        out += kB64[(n >> 12) & 63];
        out += (i + 1 < raw.size()) ? kB64[(n >> 6) & 63] : '=';
        out += '=';
    }
    return out;
}

std::string UrlEncode(std::string_view text) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(text.size());
    for (unsigned char c : text) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~') {
            out += (char)c;
        } else {
            out += '%';
            out += kHex[c >> 4];
            out += kHex[c & 15];
        }
    }
    return out;
}

std::string HtmlEscape(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (char c : text) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            case '\'': out += "&#39;"; break;
            default: out += c; break;
        }
    }
    return out;
}

std::string SanitizeUiText(std::string_view text, size_t maxLen = 80) {
    std::string out;
    for (unsigned char c : text) {
        if (c < 32 || c == 127) continue;
        out += (char)c;
        if (out.size() >= maxLen) break;
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    while (!out.empty() && out.front() == ' ') out.erase(0, 1);
    return out;
}

std::string RandomSixDigitPin() {
    std::string hex = web::RandomHex(4);
    uint32_t v = 0;
    if (hex.size() == 8) std::from_chars(hex.data(), hex.data() + 8, v, 16);
    char buf[16];
    snprintf(buf, sizeof(buf), "%06u", v % 1000000u);
    return buf;
}

std::string HostComputerName() {
#ifdef _WIN32
    wchar_t name[MAX_COMPUTERNAME_LENGTH + 1] = L"";
    DWORD sz = (DWORD)std::size(name);
    if (GetComputerNameW(name, &sz) && *name) return SanitizeUiText(ToUtf8(name), 48);
#else
    char name[128] = "";
    if (!gethostname(name, sizeof(name) - 1) && *name) return SanitizeUiText(name, 48);
#endif
    return {};
}

std::string PeerIpFromSockaddr(const sockaddr* sa) {
    char buf[INET6_ADDRSTRLEN]{};
    if (sa->sa_family == AF_INET) {
        inet_ntop(AF_INET, &((const sockaddr_in*)sa)->sin_addr, buf, sizeof(buf));
        return buf;
    }
    if (sa->sa_family == AF_INET6) {
        const auto& a6 = ((const sockaddr_in6*)sa)->sin6_addr;
        // Unmap IPv4-mapped IPv6 addresses (::ffff:a.b.c.d) to plain IPv4 strings.
        static constexpr uint8_t kMap[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
        if (!memcmp(&a6, kMap, 12)) {
            in_addr a4{};
            memcpy(&a4, ((const uint8_t*)&a6) + 12, 4);
            inet_ntop(AF_INET, &a4, buf, sizeof(buf));
            return buf;
        }
        inet_ntop(AF_INET6, &a6, buf, sizeof(buf));
        return buf;
    }
    return {};
}

std::string PreferredLanIp() {
    auto ips = web::LocalIPv4();
    // Prefer 192.168.x.x / 10.x.x.x / 172.16-31.x.x over link-local (169.254) or CGNAT (100.64).
    for (const auto& ip : ips) {
        if (ip.starts_with("192.168.") || ip.starts_with("10.")) return ip;
    }
    for (const auto& ip : ips) {
        if (ip.starts_with("172.")) return ip;
    }
    return ips.empty() ? std::string("127.0.0.1") : ips.front();
}

// ---------------------------------------------------------------------------
// Minimal, bounded JSON reader for LocalSend payloads (discovery, info, prepare-upload)

struct JsonReader {
    std::string_view s;
    size_t pos = 0;

    void SkipWs() {
        while (pos < s.size() && (s[pos] == ' ' || s[pos] == '\t' || s[pos] == '\r' || s[pos] == '\n')) ++pos;
    }
    bool Consume(char ch) {
        SkipWs();
        if (pos < s.size() && s[pos] == ch) { ++pos; return true; }
        return false;
    }
    bool ReadString(std::string& out) {
        SkipWs();
        if (pos >= s.size() || s[pos] != '"') return false;
        ++pos;
        out.clear();
        while (pos < s.size()) {
            char c = s[pos++];
            if (c == '"') return true;
            if (c == '\\') {
                if (pos >= s.size()) return false;
                char e = s[pos++];
                switch (e) {
                    case '"': out += '"'; break;
                    case '\\': out += '\\'; break;
                    case '/': out += '/'; break;
                    case 'b': out += '\b'; break;
                    case 'f': out += '\f'; break;
                    case 'n': out += '\n'; break;
                    case 'r': out += '\r'; break;
                    case 't': out += '\t'; break;
                    case 'u': {
                        if (pos + 4 > s.size()) return false;
                        unsigned cp = 0;
                        auto res = std::from_chars(s.data() + pos, s.data() + pos + 4, cp, 16);
                        if (res.ec != std::errc{} || res.ptr != s.data() + pos + 4) return false;
                        pos += 4;
                        if (cp < 0x80) out += (char)cp;
                        else if (cp < 0x800) {
                            out += (char)(0xC0 | (cp >> 6));
                            out += (char)(0x80 | (cp & 0x3F));
                        } else {
                            out += (char)(0xE0 | (cp >> 12));
                            out += (char)(0x80 | ((cp >> 6) & 0x3F));
                            out += (char)(0x80 | (cp & 0x3F));
                        }
                        break;
                    }
                    default: return false;
                }
            } else if ((unsigned char)c < 0x20) {
                return false;
            } else {
                out += c;
            }
            if (out.size() > 8192) return false;
        }
        return false;
    }
    bool ReadUint(uint64_t& out) {
        SkipWs();
        size_t start = pos;
        while (pos < s.size() && s[pos] >= '0' && s[pos] <= '9') ++pos;
        if (pos == start) return false;
        auto res = std::from_chars(s.data() + start, s.data() + pos, out);
        return res.ec == std::errc{} && res.ptr == s.data() + pos;
    }
    bool SkipValue(int depth = 0) {
        if (depth > 16) return false;
        SkipWs();
        if (pos >= s.size()) return false;
        char c = s[pos];
        if (c == '"') { std::string tmp; return ReadString(tmp); }
        if (c == '{') {
            ++pos;
            if (Consume('}')) return true;
            for (;;) {
                std::string key;
                if (!ReadString(key) || !Consume(':') || !SkipValue(depth + 1)) return false;
                if (Consume('}')) return true;
                if (!Consume(',')) return false;
            }
        }
        if (c == '[') {
            ++pos;
            if (Consume(']')) return true;
            for (;;) {
                if (!SkipValue(depth + 1)) return false;
                if (Consume(']')) return true;
                if (!Consume(',')) return false;
            }
        }
        if (s.substr(pos).starts_with("true")) { pos += 4; return true; }
        if (s.substr(pos).starts_with("false")) { pos += 5; return true; }
        if (s.substr(pos).starts_with("null")) { pos += 4; return true; }
        if (c == '-' || (c >= '0' && c <= '9')) {
            if (c == '-') ++pos;
            size_t digits = pos;
            while (pos < s.size() && ((s[pos] >= '0' && s[pos] <= '9') || s[pos] == '.' ||
                   s[pos] == 'e' || s[pos] == 'E' || s[pos] == '+' || s[pos] == '-')) ++pos;
            return pos > digits;
        }
        return false;
    }
};

// Opens a source track strictly read-only with full sharing so playback and tags are never blocked.
struct ReadOnlyFile {
    HANDLE h = INVALID_HANDLE_VALUE;
    uint64_t size = 0;
    uint64_t fileTime = 0;
    ~ReadOnlyFile() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
    bool Open(const std::wstring& path) {
        if (IsSubtrack(path)) return false;
        h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                        nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        LARGE_INTEGER sz{};
        if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 0) return false;
        size = (uint64_t)sz.QuadPart;
        FILETIME ft{};
        if (GetFileTime(h, nullptr, nullptr, &ft))
            fileTime = ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
        return true;
    }
    bool Seek(uint64_t offset) {
        LARGE_INTEGER pos{}; pos.QuadPart = (LONGLONG)offset;
        return SetFilePointerEx(h, pos, nullptr, FILE_BEGIN) != 0;
    }
    bool ReadChunk(void* buf, size_t maxBytes, size_t& got) {
        DWORD rd = 0;
        if (!ReadFile(h, buf, (DWORD)std::min<size_t>(maxBytes, 1u << 24), &rd, nullptr)) return false;
        got = rd;
        return true;
    }
};

std::string FileExtensionUtf8(const std::wstring& path) {
    std::wstring f = AudioFileOf(path);
    size_t dot = f.find_last_of(L'.'), slash = f.find_last_of(L"\\/");
    if (dot == f.npos || (slash != f.npos && dot < slash) || f.size() - dot > 12) return {};
    return ToUtf8(f.substr(dot));
}

}  // namespace

// ---------------------------------------------------------------------------
// Public security, fingerprint & batch helpers

bool IsPrivateLanIp(std::string_view ip) {
    if (ip.empty() || ip.size() >= INET6_ADDRSTRLEN) return false;
    std::string text(ip);
    in_addr v4{};
    if (inet_pton(AF_INET, text.c_str(), &v4) == 1) {
        const auto* b = (const uint8_t*)&v4;
        if (b[0] == 127) return true;                                  // 127.0.0.0/8 loopback
        if (b[0] == 10) return true;                                   // 10.0.0.0/8 RFC1918
        if (b[0] == 172 && (b[1] & 0xF0) == 16) return true;           // 172.16.0.0/12 RFC1918
        if (b[0] == 192 && b[1] == 168) return true;                   // 192.168.0.0/16 RFC1918
        if (b[0] == 169 && b[1] == 254) return true;                   // 169.254.0.0/16 link-local
        if (b[0] == 100 && (b[1] & 0xC0) == 64) return true;           // 100.64.0.0/10 Tailscale/CGNAT
        return false;
    }
    in6_addr v6{};
    if (inet_pton(AF_INET6, text.c_str(), &v6) == 1) {
        const auto* b = (const uint8_t*)&v6;
        static constexpr uint8_t kLoop[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
        static constexpr uint8_t kMapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
        if (!memcmp(b, kLoop, 16)) return true;
        if (!memcmp(b, kMapped, 12)) {
            char v4Text[INET_ADDRSTRLEN]{};
            in_addr m4{};
            memcpy(&m4, b + 12, 4);
            if (inet_ntop(AF_INET, &m4, v4Text, sizeof(v4Text))) return IsPrivateLanIp(v4Text);
            return false;
        }
        if (b[0] == 0xfe && (b[1] & 0xC0) == 0x80) return true;        // fe80::/10 link-local
        if ((b[0] & 0xFE) == 0xfc) return true;                        // fc00::/7 ULA
        return false;
    }
    return false;
}

bool ConstantTimeEqual(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    unsigned char diff = 0;
    for (size_t i = 0; i < a.size(); ++i) diff |= (unsigned char)(a[i] ^ b[i]);
    return diff == 0;
}

std::string CertFingerprintHex(std::string_view der) {
    if (der.empty()) return {};
    std::string digest = web::Sha256(der);
    return digest.size() == 32 ? HexLower(digest) : std::string{};
}

std::string CertPemFingerprintHex(std::string_view der) {
    if (der.empty()) return {};
    std::string b64 = Base64Encode(der);
    std::string pem = "-----BEGIN CERTIFICATE-----\n";
    for (size_t i = 0; i < b64.size(); i += 64) {
        pem.append(b64, i, std::min<size_t>(64, b64.size() - i));
        pem += '\n';
    }
    pem += "-----END CERTIFICATE-----\n";
    std::string digest = web::Sha256(pem);
    return digest.size() == 32 ? HexLower(digest) : std::string{};
}

bool MatchesPeerFingerprint(std::string_view announcedFingerprint, std::string_view certDer) {
    if (certDer.empty()) return false;
    std::string norm;
    norm.reserve(64);
    for (char c : announcedFingerprint) {
        if (c == ':' || c == '-' || c == ' ') continue;
        if (c >= 'A' && c <= 'F') c = (char)(c - 'A' + 'a');
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
        norm += c;
    }
    if (norm.size() != 64) return false;
    std::string derHex = CertFingerprintHex(certDer);
    if (derHex.size() == 64 && ConstantTimeEqual(norm, derHex)) return true;
    // Compatibility fallback: some older LocalSend builds hashed the PEM text instead of DER bytes.
    std::string pemHex = CertPemFingerprintHex(certDer);
    return pemHex.size() == 64 && ConstantTimeEqual(norm, pemHex);
}

std::string ShortFingerprint(std::string_view fingerprint) {
    std::string out;
    for (char c : fingerprint) {
        if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')) {
            out += (char)(c >= 'a' && c <= 'f' ? c - 'a' + 'A' : c);
            if (out.size() == 4) out += '-';
            if (out.size() == 9) break;
        }
    }
    if (!out.empty() && out.back() == '-') out.pop_back();
    return out;
}

bool IsIosFriendlyExtension(std::wstring_view path) {
    std::wstring f = AudioFileOf(std::wstring(path));
    size_t dot = f.find_last_of(L'.');
    if (dot == f.npos) return false;
    std::string ext = web::Lower(ToUtf8(f.substr(dot)));
    return ext == ".mp3" || ext == ".m4a" || ext == ".aac" || ext == ".flac" ||
           ext == ".wav" || ext == ".aif" || ext == ".aiff" || ext == ".caf" || ext == ".alac";
}

bool HashFileSha256(const std::wstring& path, uint64_t expectedSize, std::string& hexOut,
                    const std::atomic<bool>& cancel) {
    hexOut.clear();
    ReadOnlyFile f;
    if (!f.Open(path) || f.size != expectedSize) return false;
    web::Sha256Hasher hasher;
    std::vector<char> buf(kStreamChunk);
    uint64_t total = 0;
    while (total < f.size) {
        if (cancel) return false;
        size_t got = 0;
        if (!f.ReadChunk(buf.data(), buf.size(), got) || got == 0) return false;
        if (!hasher.Update(buf.data(), got)) return false;
        total += got;
    }
    if (total != expectedSize) return false;
    std::string digest = hasher.Finish();
    if (digest.size() != 32) return false;
    hexOut = HexLower(digest);
    return true;
}

void PrepareBatch(const std::vector<Item>& raw, std::vector<Item>& out,
                  size_t& skippedSubtracks, size_t& skippedMissing) {
    out.clear();
    skippedSubtracks = 0;
    skippedMissing = 0;
    std::vector<std::string> usedNames;
    auto takeName = [&](const std::string& lower) {
        for (const auto& u : usedNames) if (u == lower) return false;
        usedNames.push_back(lower);
        return true;
    };
    for (const Item& src : raw) {
        if (IsSubtrack(src.path)) { ++skippedSubtracks; continue; }
        ReadOnlyFile f;
        if (!f.Open(src.path)) { ++skippedMissing; continue; }
        Item item = src;
        item.size = f.size;
        item.fileTime = f.fileTime;
        item.iosFriendly = IsIosFriendlyExtension(src.path);
        std::string ext = FileExtensionUtf8(src.path);
        std::string base = item.fileName;
        if (base.empty()) {
            base = item.title.empty() ? ToUtf8(FileNameOf(src.path))
                                      : (!item.artist.empty() ? item.artist + " - " + item.title : item.title);
            if (!ext.empty() && !web::Lower(base).ends_with(web::Lower(ext))) base += ext;
        }
        std::string safe = web::SafeFileName(base);
        // Split extension back off so dedup suffix lands before the extension.
        std::string stem = safe, suffix;
        size_t dot = safe.find_last_of('.');
        if (dot != safe.npos && dot > 0 && safe.size() - dot <= 12) {
            stem = safe.substr(0, dot);
            suffix = safe.substr(dot);
        }
        std::string candidate = stem + suffix;
        for (unsigned n = 2; !takeName(web::Lower(candidate)); ++n)
            candidate = stem + " (" + std::to_string(n) + ")" + suffix;
        item.fileName = std::move(candidate);
        if (item.mime.empty()) item.mime = web::Mime(src.path, "");
        if (item.mime.empty()) item.mime = "application/octet-stream";
        item.id = "f" + std::to_string(out.size());
        out.push_back(std::move(item));
    }
}

// ---------------------------------------------------------------------------
// Quick Drop QR + /drop server

struct QuickDropServer::Impl {
    mutable std::mutex mutex;
    std::vector<Item> items;
    std::vector<web::Track> webTracks;  // shadow list for web::ZipMedia reuse
    DropConfig config;
    std::string token;
    std::string pin;
    bool shortcutEnabled = false;
    bool pinLocked = false;
    unsigned wrongPins = 0;
    bool running = false;
    bool expired = false;
    uint16_t port = 0;
    std::string hostIp;
    uint64_t lastActivityMs = 0;
    uint64_t downloads = 0;
    uint64_t bytesSent = 0;
    unsigned activeTransfers = 0;
    std::string lastClientIp;
    std::string error;

    Socket listener = kBadSocket;
    std::atomic<bool> stop{false};
    std::thread acceptThread;

    struct Conn {
        Socket socket = kBadSocket;
        std::string peerIp;
        std::atomic<bool> cancel{false};
        std::atomic<bool> finished{false};
        std::thread worker;
    };
    std::vector<std::unique_ptr<Conn>> active;

    void Notify() const {
        std::function<void()> cb;
        { std::lock_guard lock(mutex); cb = config.notify; }
        if (cb) cb();
    }

    static bool SendAll(Socket s, const std::atomic<bool>& cancel, const char* data, size_t size,
                        uint64_t timeoutMs = 15000) {
        uint64_t deadline = web::ClockMs() + timeoutMs;
        while (size && !cancel) {
            if (!WaitSocket(s, true, 200)) {
                if (web::ClockMs() >= deadline) return false;
                continue;
            }
            int n = send(s, data, (int)std::min<size_t>(size, 65536),
#ifdef _WIN32
                         0
#else
                         MSG_NOSIGNAL
#endif
            );
            if (n < 0 && WouldBlock()) continue;
            if (n <= 0) return false;
            data += n; size -= (size_t)n;
            deadline = web::ClockMs() + timeoutMs;
        }
        return size == 0;
    }

    static void SendResponse(Socket s, const std::atomic<bool>& cancel, int code, const char* reason,
                             const char* contentType, std::string_view body,
                             std::string_view extraHeaders = {}, bool headOnly = false) {
        std::string hdr = "HTTP/1.1 " + std::to_string(code) + " " + reason + "\r\n"
            "Content-Type: " + std::string(contentType) + "\r\n"
            "Content-Length: " + std::to_string(body.size()) + "\r\n"
            "X-Content-Type-Options: nosniff\r\n"
            "X-Frame-Options: DENY\r\n"
            "Referrer-Policy: no-referrer\r\n"
            "Cache-Control: no-store\r\n"
            "Connection: close\r\n";
        if (!extraHeaders.empty()) hdr.append(extraHeaders);
        hdr += "\r\n";
        if (!SendAll(s, cancel, hdr.data(), hdr.size())) return;
        if (!headOnly && !body.empty()) SendAll(s, cancel, body.data(), body.size());
    }

    bool CheckPin(const std::string& candidate) {
        std::lock_guard lock(mutex);
        if (!shortcutEnabled || pinLocked || pin.empty()) return false;
        if (ConstantTimeEqual(candidate, pin)) {
            wrongPins = 0;
            lastActivityMs = web::ClockMs();
            return true;
        }
        if (++wrongPins >= 5) {
            pinLocked = true;
        }
        return false;
    }

    std::string BuildDropHtml(const std::string& tok) {
        std::vector<Item> snap;
        { std::lock_guard lock(mutex); snap = items; }
        uint64_t totalBytes = 0;
        for (const auto& it : snap) totalBytes += it.size;
        char totalBuf[48];
        if (totalBytes >= 1000000000ull) snprintf(totalBuf, sizeof(totalBuf), "%.2f GB", totalBytes / 1e9);
        else if (totalBytes >= 1000000ull) snprintf(totalBuf, sizeof(totalBuf), "%.1f MB", totalBytes / 1e6);
        else snprintf(totalBuf, sizeof(totalBuf), "%.0f KB", std::max(1.0, totalBytes / 1e3));

        std::string html;
        html.reserve(4096 + snap.size() * 256);
        html += "<!doctype html><html lang=\"en\"><head><meta charset=\"utf-8\">"
                "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
                "<title>cordinal Quick Drop</title><style>"
                ":root{color-scheme:light dark;--bg:#f5f5f7;--card:#fff;--fg:#111;--sub:#666;--bd:#e2e2e7;--ac:#0a7cff}"
                "@media(prefers-color-scheme:dark){:root{--bg:#111215;--card:#1c1d22;--fg:#f2f3f5;--sub:#9aa0aa;--bd:#2d2f36;--ac:#4da3ff}}"
                "*{box-sizing:border-box}body{margin:0;padding:18px;font:15px/1.45 -apple-system,BlinkMacSystemFont,sans-serif;"
                "background:var(--bg);color:var(--fg)}main{max-width:560px;margin:0 auto}"
                "h1{font-size:20px;margin:0 0 4px}.sub{color:var(--sub);font-size:13px;margin:0 0 16px}"
                ".actions{display:flex;flex-wrap:wrap;gap:10px;margin:0 0 16px}"
                ".btn{display:inline-flex;align-items:center;justify-content:center;padding:11px 16px;border-radius:10px;"
                "text-decoration:none;font-weight:600;border:1px solid var(--bd);background:var(--card);color:var(--fg);cursor:pointer}"
                ".btn.pri{background:var(--ac);border-color:var(--ac);color:#fff}"
                ".list{background:var(--card);border:1px solid var(--bd);border-radius:12px;overflow:hidden}"
                ".row{display:flex;align-items:center;gap:10px;padding:11px 14px;border-top:1px solid var(--bd)}"
                ".row:first-child{border-top:0}.meta{flex:1;min-width:0}"
                ".name{font-weight:500;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}"
                ".info{font-size:12px;color:var(--sub)}"
                ".dl{padding:7px 12px;border-radius:8px;font-size:13px;font-weight:600;text-decoration:none;"
                "background:var(--bg);color:var(--ac);border:1px solid var(--bd);flex:none}"
                "#msg{font-size:13px;color:var(--sub);margin:8px 0 0}"
                "</style></head><body><main><h1>cordinal Quick Drop</h1><p class=\"sub\">";
        html += std::to_string(snap.size()) + (snap.size() == 1 ? " song" : " songs") + " &middot; " + totalBuf +
                " &middot; local Wi-Fi only</p><div class=\"actions\">";
        if (snap.size() == 1) {
            html += "<a class=\"btn pri\" href=\"/drop/" + tok + "/file/0\" download>Download song</a>";
        } else {
            html += "<a class=\"btn pri\" href=\"/drop/" + tok + "/all.zip\" download>Download all (.zip)</a>";
        }
        html += "<button class=\"btn\" id=\"shareBtn\" hidden>Share to Files / Apps</button></div>"
                "<p id=\"msg\"></p><div class=\"list\">";
        for (size_t i = 0; i < snap.size(); ++i) {
            const auto& it = snap[i];
            char sz[32];
            if (it.size >= 1000000ull) snprintf(sz, sizeof(sz), "%.1f MB", it.size / 1e6);
            else snprintf(sz, sizeof(sz), "%.0f KB", std::max(1.0, it.size / 1e3));
            std::string label = it.title.empty() ? it.fileName : it.title;
            std::string sub = (!it.artist.empty() ? HtmlEscape(it.artist) + " &middot; " : std::string()) + sz;
            if (!it.iosFriendly) sub += " &middot; needs VLC / foobar2000 on iOS";
            html += "<div class=\"row\"><div class=\"meta\"><div class=\"name\">" + HtmlEscape(label) +
                    "</div><div class=\"info\">" + sub + "</div></div>"
                    "<a class=\"dl\" href=\"/drop/" + tok + "/file/" + std::to_string(i) + "\" download>Save</a></div>";
        }
        html += "</div></main><script>";
        html += "(function(){var b=document.getElementById('shareBtn'),m=document.getElementById('msg');"
                "if(!navigator.share||!navigator.canShare)return;"
                "if(!navigator.canShare({files:[new File(['a'],'a.txt',{type:'text/plain'})]}))return;"
                "b.hidden=false;b.onclick=function(){b.disabled=true;m.textContent='Preparing files...';"
                "var fail=function(e){if(!e||e.name!=='AbortError')m.textContent='Share unavailable - use Save buttons below.';b.disabled=false;};"
                "fetch('/drop/json?token=" + tok + "').then(function(r){return r.ok?r.json():Promise.reject();}).then(function(d){"
                "return Promise.all(d.files.map(function(f){return fetch(f.url).then(function(fr){return fr.ok?fr.blob():Promise.reject();})"
                ".then(function(bl){return new File([bl],f.fileName,{type:f.mime||'application/octet-stream'});});}));"
                "}).then(function(fs){return navigator.share({files:fs,title:'cordinal songs'});})"
                ".then(function(){m.textContent='Shared.';b.disabled=false;},fail);};})();";
        html += "</script></body></html>";
        return html;
    }

    std::string BuildPinPage(bool locked) {
        std::string html = "<!doctype html><html lang=\"en\"><head><meta charset=\"utf-8\">"
            "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
            "<title>cordinal Quick Drop</title><style>"
            ":root{color-scheme:light dark;--bg:#f5f5f7;--card:#fff;--fg:#111;--sub:#666;--bd:#e2e2e7;--ac:#0a7cff}"
            "@media(prefers-color-scheme:dark){:root{--bg:#111215;--card:#1c1d22;--fg:#f2f3f5;--sub:#9aa0aa;--bd:#2d2f36;--ac:#4da3ff}}"
            "body{margin:0;padding:24px;font:16px/1.4 -apple-system,sans-serif;background:var(--bg);color:var(--fg)}"
            "main{max-width:360px;margin:40px auto;background:var(--card);border:1px solid var(--bd);border-radius:14px;padding:20px}"
            "h1{font-size:19px;margin:0 0 8px}p{color:var(--sub);font-size:14px;margin:0 0 16px}"
            "input{width:100%;font-size:22px;letter-spacing:4px;text-align:center;padding:10px;border-radius:10px;"
            "border:1px solid var(--bd);background:var(--bg);color:var(--fg);margin-bottom:12px}"
            "button{width:100%;padding:12px;border:0;border-radius:10px;background:var(--ac);color:#fff;font-size:16px;font-weight:600}"
            "</style></head><body><main><h1>cordinal Quick Drop</h1>";
        if (locked) {
            html += "<p>PIN locked after too many wrong tries. Refresh the PIN in cordinal on your PC.</p>";
        } else {
            html += "<p>Enter the 6-digit PIN shown in cordinal.</p>"
                    "<form method=\"GET\" action=\"/drop\"><input name=\"code\" inputmode=\"numeric\" "
                    "pattern=\"[0-9]{6}\" maxlength=\"6\" autocomplete=\"one-time-code\" required>"
                    "<button type=\"submit\">Open drop</button></form>";
        }
        html += "</main></body></html>";
        return html;
    }

    std::string BuildManifestJson(const std::string& baseUrl, const std::string& tok) {
        std::vector<Item> snap;
        { std::lock_guard lock(mutex); snap = items; }
        uint64_t total = 0;
        for (const auto& it : snap) total += it.size;
        std::string out = "{\"app\":\"cordinal\",\"count\":" + std::to_string(snap.size()) +
            ",\"totalBytes\":" + std::to_string(total) +
            ",\"zipUrl\":" + web::Json(baseUrl + "/drop/" + tok + "/all.zip") + ",\"files\":[";
        for (size_t i = 0; i < snap.size(); ++i) {
            if (i) out += ',';
            const auto& it = snap[i];
            out += "{\"index\":" + std::to_string(i) +
                   ",\"fileName\":" + web::Json(it.fileName) +
                   ",\"title\":" + web::Json(it.title) +
                   ",\"artist\":" + web::Json(it.artist) +
                   ",\"size\":" + std::to_string(it.size) +
                   ",\"mime\":" + web::Json(it.mime) +
                   ",\"iosFriendly\":" + std::string(it.iosFriendly ? "true" : "false") +
                   ",\"url\":" + web::Json(baseUrl + "/drop/" + tok + "/file/" + std::to_string(i)) + "}";
        }
        out += "]}";
        return out;
    }

    void StreamFile(Conn& c, const web::Request& req, size_t index, bool headOnly) {
        Item item;
        {
            std::lock_guard lock(mutex);
            if (index >= items.size()) {
                SendResponse(c.socket, c.cancel, 404, "Not Found", "text/plain; charset=utf-8", "Track not found.", {}, headOnly);
                return;
            }
            item = items[index];
            lastActivityMs = web::ClockMs();
            ++activeTransfers;
            lastClientIp = c.peerIp;
        }
        struct ActiveGuard {
            Impl* self;
            ~ActiveGuard() {
                { std::lock_guard lock(self->mutex); if (self->activeTransfers) --self->activeTransfers; }
                self->Notify();
            }
        } guard{this};
        Notify();

        ReadOnlyFile file;
        if (!file.Open(item.path) || file.size != item.size ||
            (item.fileTime && file.fileTime && file.fileTime != item.fileTime)) {
            SendResponse(c.socket, c.cancel, 409, "Conflict", "text/plain; charset=utf-8",
                         "The song file changed or is unavailable.", {}, headOnly);
            return;
        }
        web::ByteRange range{};
        auto rangeIt = req.headers.find("range");
        if (!web::ParseRange(rangeIt == req.headers.end() ? "" : rangeIt->second, file.size, range)) {
            SendResponse(c.socket, c.cancel, 416, "Range Not Satisfiable", "text/plain; charset=utf-8",
                         "Invalid byte range.", "Content-Range: bytes */" + std::to_string(file.size) + "\r\n", headOnly);
            return;
        }
        std::string plain = item.fileName;
        for (char& ch : plain) if ((unsigned char)ch < 32 || ch >= 127 || ch == '"' || ch == '\\') ch = '_';
        std::string hdr = std::string(range.partial ? "HTTP/1.1 206 Partial Content\r\n" : "HTTP/1.1 200 OK\r\n") +
            "Content-Type: " + item.mime + "\r\n"
            "Content-Length: " + std::to_string(range.size) + "\r\n"
            "Accept-Ranges: bytes\r\n"
            "Content-Disposition: attachment; filename=\"" + plain + "\"; filename*=UTF-8''" +
            UrlEncode(item.fileName) + "\r\n"
            "X-Content-Type-Options: nosniff\r\n"
            "Referrer-Policy: no-referrer\r\n"
            "Cache-Control: no-store\r\n"
            "Connection: close\r\n";
        if (range.partial) {
            hdr += "Content-Range: bytes " + std::to_string(range.first) + "-" +
                   std::to_string(range.first + range.size - 1) + "/" + std::to_string(file.size) + "\r\n";
        }
        hdr += "\r\n";
        if (!SendAll(c.socket, c.cancel, hdr.data(), hdr.size())) return;
        if (headOnly) return;

        if (!file.Seek(range.first)) return;
        std::vector<char> buf(65536);
        uint64_t left = range.size;
        uint64_t sentHere = 0;
        while (left && !c.cancel && !stop) {
            size_t got = 0;
            if (!file.ReadChunk(buf.data(), (size_t)std::min<uint64_t>(left, buf.size()), got) || got == 0) return;
            if (!SendAll(c.socket, c.cancel, buf.data(), got, 60000)) return;
            left -= got;
            sentHere += got;
        }
        if (left == 0) {
            std::lock_guard lock(mutex);
            ++downloads;
            bytesSent += sentHere;
            lastActivityMs = web::ClockMs();
        }
    }

    void StreamZip(Conn& c, bool headOnly) {
        std::vector<web::Track> tracksCopy;
        {
            std::lock_guard lock(mutex);
            tracksCopy = webTracks;
            lastActivityMs = web::ClockMs();
            ++activeTransfers;
            lastClientIp = c.peerIp;
        }
        struct ActiveGuard {
            Impl* self;
            ~ActiveGuard() {
                { std::lock_guard lock(self->mutex); if (self->activeTransfers) --self->activeTransfers; }
                self->Notify();
            }
        } guard{this};
        Notify();

        std::vector<const web::Track*> ptrs;
        ptrs.reserve(tracksCopy.size());
        for (const auto& t : tracksCopy) ptrs.push_back(&t);
        web::Media zip = web::ZipMedia(ptrs, "cordinal-drop", true);
        if (!zip.error.empty()) {
            SendResponse(c.socket, c.cancel, 409, "Conflict", "text/plain; charset=utf-8", zip.error, {}, headOnly);
            return;
        }
        std::string hdr = "HTTP/1.1 200 OK\r\n"
            "Content-Type: application/zip\r\n"
            "Content-Length: " + std::to_string(zip.size) + "\r\n"
            "Content-Disposition: attachment; filename=\"cordinal-drop.zip\"\r\n"
            "X-Content-Type-Options: nosniff\r\n"
            "Referrer-Policy: no-referrer\r\n"
            "Cache-Control: no-store\r\n"
            "Connection: close\r\n\r\n";
        if (!SendAll(c.socket, c.cancel, hdr.data(), hdr.size())) return;
        if (headOnly) return;

        uint64_t sentHere = 0;
        bool ok = zip.send(0, (size_t)zip.size, [&](const char* data, size_t n) {
            if (c.cancel || stop) return false;
            if (!SendAll(c.socket, c.cancel, data, n, 60000)) return false;
            sentHere += n;
            return true;
        });
        if (ok) {
            std::lock_guard lock(mutex);
            ++downloads;
            bytesSent += sentHere;
            lastActivityMs = web::ClockMs();
        }
    }

    void HandleConn(Conn& c) {
        std::string raw;
        uint64_t deadline = web::ClockMs() + 10000;
        web::Request req;
        size_t need = 0;
        while (!c.cancel && !stop && web::ClockMs() < deadline) {
            if (!WaitSocket(c.socket, false, 200)) continue;
            char buf[4096];
            int n = recv(c.socket, buf, sizeof(buf), 0);
            if (n < 0 && WouldBlock()) continue;
            if (n <= 0) return;
            if (raw.size() + (size_t)n > 8192) {
                SendResponse(c.socket, c.cancel, 431, "Request Header Fields Too Large", "text/plain", "Request too large.");
                return;
            }
            raw.append(buf, (size_t)n);
            if (raw.find("\r\n\r\n") != raw.npos) break;
        }
        if (raw.find("\r\n\r\n") == raw.npos || !web::ParseRequest(raw, req, need)) {
            SendResponse(c.socket, c.cancel, 400, "Bad Request", "text/plain", "Invalid HTTP request.");
            return;
        }
        bool headOnly = (req.method == "HEAD");
        if (req.method != "GET" && !headOnly) {
            SendResponse(c.socket, c.cancel, 405, "Method Not Allowed", "text/plain", "Only GET and HEAD are allowed.");
            return;
        }

        std::string tok, baseHost;
        bool scEnabled = false, locked = false;
        {
            std::lock_guard lock(mutex);
            tok = token;
            scEnabled = shortcutEnabled;
            locked = pinLocked;
            auto hostIt = req.headers.find("host");
            baseHost = (hostIt != req.headers.end() && !hostIt->second.empty())
                ? hostIt->second : (hostIp + ":" + std::to_string(port));
        }
        // Only keep safe host chars in reflected URLs.
        std::string safeHost;
        for (char ch : baseHost)
            if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
                ch == '.' || ch == ':' || ch == '[' || ch == ']' || ch == '-') safeHost += ch;
        std::string baseUrl = "http://" + (safeHost.empty() ? (hostIp + ":" + std::to_string(port)) : safeHost);

        // Route 1: /drop/json?token=<token> or /drop/json?code=<pin>
        if (req.path == "/drop/json") {
            bool authed = false;
            auto tIt = req.query.find("token");
            if (tIt != req.query.end() && ConstantTimeEqual(tIt->second, tok)) authed = true;
            else {
                auto cIt = req.query.find("code");
                if (cIt != req.query.end()) authed = CheckPin(cIt->second);
            }
            if (!authed) {
                SendResponse(c.socket, c.cancel, 403, "Forbidden", "application/json", "{\"error\":\"Unauthorized\"}", {}, headOnly);
                Notify();
                return;
            }
            std::string body = BuildManifestJson(baseUrl, tok);
            SendResponse(c.socket, c.cancel, 200, "OK", "application/json; charset=utf-8", body, {}, headOnly);
            return;
        }

        // Route 2: /drop or /drop?code=<pin> (NFC sticker / manual PIN entry)
        if (req.path == "/drop" || req.path == "/") {
            if (!scEnabled) {
                SendResponse(c.socket, c.cancel, 403, "Forbidden", "text/plain; charset=utf-8",
                             "Scan the QR code in cordinal to open this drop.", {}, headOnly);
                return;
            }
            auto cIt = req.query.find("code");
            if (cIt != req.query.end()) {
                if (CheckPin(cIt->second)) {
                    SendResponse(c.socket, c.cancel, 302, "Found", "text/plain", "",
                                 "Location: /drop/" + tok + "\r\n", headOnly);
                    return;
                }
                Notify();
                bool nowLocked = false;
                { std::lock_guard lock(mutex); nowLocked = pinLocked; }
                SendResponse(c.socket, c.cancel, 403, "Forbidden", "text/html; charset=utf-8",
                             BuildPinPage(nowLocked),
                             "Content-Security-Policy: default-src 'none'; style-src 'unsafe-inline'\r\n", headOnly);
                return;
            }
            SendResponse(c.socket, c.cancel, 200, "OK", "text/html; charset=utf-8", BuildPinPage(locked),
                         "Content-Security-Policy: default-src 'none'; style-src 'unsafe-inline'\r\n", headOnly);
            return;
        }

        // Route 3: /drop/<token>[/file/<idx> | /all.zip]
        if (req.path.starts_with("/drop/")) {
            std::string_view rest = std::string_view(req.path).substr(6);
            size_t slash = rest.find('/');
            std::string_view gotTok = slash == rest.npos ? rest : rest.substr(0, slash);
            if (!ConstantTimeEqual(gotTok, tok)) {
                SendResponse(c.socket, c.cancel, 403, "Forbidden", "text/plain; charset=utf-8",
                             "Invalid or expired drop link.", {}, headOnly);
                return;
            }
            std::string_view sub = slash == rest.npos ? std::string_view{} : rest.substr(slash);
            if (sub.empty() || sub == "/") {
                { std::lock_guard lock(mutex); lastActivityMs = web::ClockMs(); lastClientIp = c.peerIp; }
                Notify();
                std::string html = BuildDropHtml(tok);
                SendResponse(c.socket, c.cancel, 200, "OK", "text/html; charset=utf-8", html,
                             "Content-Security-Policy: default-src 'none'; style-src 'unsafe-inline'; "
                             "script-src 'unsafe-inline'; connect-src 'self'\r\n", headOnly);
                return;
            }
            if (sub == "/all.zip") {
                StreamZip(c, headOnly);
                return;
            }
            if (sub.starts_with("/file/")) {
                std::string_view idxStr = sub.substr(6);
                size_t idx = 0;
                auto parsed = std::from_chars(idxStr.data(), idxStr.data() + idxStr.size(), idx);
                if (parsed.ec == std::errc{} && parsed.ptr == idxStr.data() + idxStr.size()) {
                    StreamFile(c, req, idx, headOnly);
                    return;
                }
            }
        }

        SendResponse(c.socket, c.cancel, 404, "Not Found", "text/plain; charset=utf-8", "Not found.", {}, headOnly);
    }

    void ReapFinished() {
        std::vector<std::unique_ptr<Conn>> done;
        {
            std::lock_guard lock(mutex);
            for (auto it = active.begin(); it != active.end();) {
                if ((*it)->finished) { done.push_back(std::move(*it)); it = active.erase(it); }
                else ++it;
            }
        }
        for (auto& c : done) if (c->worker.joinable()) c->worker.join();
    }

    void AcceptLoop() {
        while (!stop) {
            ReapFinished();
            bool idleExpired = false;
            {
                std::lock_guard lock(mutex);
                if (config.idleTimeoutMs && activeTransfers == 0 &&
                    web::ClockMs() - lastActivityMs >= config.idleTimeoutMs) {
                    expired = true;
                    running = false;
                    stop = true;
                    idleExpired = true;
                }
            }
            if (idleExpired) {
                if (listener != kBadSocket) {
                    CloseSocket(listener);
                    listener = kBadSocket;
                }
                break;
            }
            if (!WaitSocket(listener, false, 200)) continue;
            sockaddr_storage peer{};
#ifdef _WIN32
            int len = sizeof(peer);
#else
            socklen_t len = sizeof(peer);
#endif
            Socket accepted = accept(listener, (sockaddr*)&peer, &len);
            if (accepted == kBadSocket) continue;
            std::string peerIp = PeerIpFromSockaddr((const sockaddr*)&peer);
            // Strictly enforce LAN-only connections.
            if (!IsPrivateLanIp(peerIp)) {
                CloseSocket(accepted);
                continue;
            }
            SetNonBlocking(accepted);
            auto c = std::make_unique<Conn>();
            c->socket = accepted;
            c->peerIp = std::move(peerIp);
            Conn* raw = c.get();
            std::lock_guard lock(mutex);
            size_t same = (size_t)std::count_if(active.begin(), active.end(),
                [&](const auto& o) { return o->peerIp == raw->peerIp; });
            if (active.size() >= 8 || same >= 4 || stop) {
                CloseSocket(accepted);
            } else {
                raw->worker = std::thread([this, raw] {
#ifdef _WIN32
                    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#else
                    setpriority(PRIO_PROCESS, 0, 10);
#endif
                    if (!raw->cancel) HandleConn(*raw);
                    Socket socket = kBadSocket;
                    {
                        std::lock_guard lock(mutex);
                        socket = raw->socket;
                        raw->socket = kBadSocket;
                        raw->finished = true;
                    }
                    if (socket != kBadSocket) {
                        ShutdownSocket(socket);
                        CloseSocket(socket);
                    }
                });
                active.push_back(std::move(c));
            }
        }
        ReapFinished();
        Notify();
    }
};

QuickDropServer::QuickDropServer() : p_(std::make_unique<Impl>()) {}
QuickDropServer::~QuickDropServer() { Stop(); }

bool QuickDropServer::Start(std::vector<Item> items, const DropConfig& config) {
    Stop();
    EnsureSockets();
    if (items.empty()) {
        std::lock_guard lock(p_->mutex);
        p_->error = "No standalone audio files to send.";
        return false;
    }

    auto tryBind = [](uint16_t bindPort, bool loopbackOnly) -> Socket {
        Socket s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (s == kBadSocket) return kBadSocket;
        int yes = 1;
        setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char*)&yes, sizeof(yes));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = loopbackOnly ? htonl(INADDR_LOOPBACK) : htonl(INADDR_ANY);
        addr.sin_port = htons(bindPort);
        if (bind(s, (const sockaddr*)&addr, sizeof(addr)) != 0 || listen(s, 8) != 0) {
            CloseSocket(s);
            return kBadSocket;
        }
        SetNonBlocking(s);
        return s;
    };

    bool loopbackOnly = (config.port == 0);
    Socket s = tryBind(config.port, loopbackOnly);
    if (s == kBadSocket && config.port != 0) s = tryBind(0, false);
    if (s == kBadSocket) {
        std::lock_guard lock(p_->mutex);
        p_->error = "Couldn't open a local port for Quick Drop.";
        return false;
    }
    sockaddr_in bound{};
#ifdef _WIN32
    int blen = sizeof(bound);
#else
    socklen_t blen = sizeof(bound);
#endif
    getsockname(s, (sockaddr*)&bound, &blen);
    uint16_t actualPort = ntohs(bound.sin_port);

    std::string tok = web::RandomHex(16);
    if (tok.size() != 32) {
        CloseSocket(s);
        std::lock_guard lock(p_->mutex);
        p_->error = "Couldn't generate a secure drop token.";
        return false;
    }

    std::vector<web::Track> tracks;
    tracks.reserve(items.size());
    for (const auto& it : items) {
        web::Track t;
        t.path = it.path;
        t.title = it.title;
        t.artist = it.artist;
        t.album = it.album;
        t.mime = it.mime;
        t.fileSize = it.size;
        t.fileTime = it.fileTime;
        t.original = true;
        tracks.push_back(std::move(t));
    }

    {
        std::lock_guard lock(p_->mutex);
        p_->items = std::move(items);
        p_->webTracks = std::move(tracks);
        p_->config = config;
        p_->token = std::move(tok);
        p_->shortcutEnabled = config.shortcutEnabled;
        p_->pin = (config.shortcutPin.size() == 6) ? config.shortcutPin : RandomSixDigitPin();
        p_->pinLocked = false;
        p_->wrongPins = 0;
        p_->port = actualPort;
        p_->hostIp = loopbackOnly ? std::string("127.0.0.1") : PreferredLanIp();
        p_->lastActivityMs = web::ClockMs();
        p_->downloads = 0;
        p_->bytesSent = 0;
        p_->activeTransfers = 0;
        p_->lastClientIp.clear();
        p_->error.clear();
        p_->expired = false;
        p_->running = true;
        p_->stop = false;
        p_->listener = s;
    }

    p_->acceptThread = std::thread([impl = p_.get()] { impl->AcceptLoop(); });
    return true;
}

void QuickDropServer::Stop() {
    if (!p_) return;
    {
        std::lock_guard lock(p_->mutex);
        p_->stop = true;
        p_->running = false;
        for (auto& c : p_->active) {
            c->cancel = true;
            if (c->socket != kBadSocket) ShutdownSocket(c->socket);
        }
    }
    if (p_->acceptThread.joinable()) p_->acceptThread.join();
    std::vector<std::unique_ptr<Impl::Conn>> leftovers;
    {
        std::lock_guard lock(p_->mutex);
        leftovers.swap(p_->active);
        if (p_->listener != kBadSocket) {
            CloseSocket(p_->listener);
            p_->listener = kBadSocket;
        }
    }
    for (auto& c : leftovers) if (c->worker.joinable()) c->worker.join();
}

void QuickDropServer::SetShortcutEnabled(bool enabled, const std::string& pin) {
    {
        std::lock_guard lock(p_->mutex);
        p_->shortcutEnabled = enabled;
        if (pin.size() == 6) p_->pin = pin;
        else if (p_->pin.empty()) p_->pin = RandomSixDigitPin();
        p_->pinLocked = false;
        p_->wrongPins = 0;
        p_->lastActivityMs = web::ClockMs();
    }
    p_->Notify();
}

void QuickDropServer::RegeneratePin() {
    {
        std::lock_guard lock(p_->mutex);
        p_->pin = RandomSixDigitPin();
        p_->pinLocked = false;
        p_->wrongPins = 0;
        p_->lastActivityMs = web::ClockMs();
    }
    p_->Notify();
}

DropStatus QuickDropServer::GetStatus() const {
    std::lock_guard lock(p_->mutex);
    DropStatus s;
    s.running = p_->running;
    s.expired = p_->expired;
    s.port = p_->port;
    s.shortcutEnabled = p_->shortcutEnabled;
    s.pin = p_->pin;
    s.pinLocked = p_->pinLocked;
    s.downloads = p_->downloads;
    s.bytesSent = p_->bytesSent;
    s.activeTransfers = p_->activeTransfers;
    s.lastClientIp = p_->lastClientIp;
    s.error = p_->error;
    if (p_->running && p_->port) {
        std::string base = "http://" + p_->hostIp + ":" + std::to_string(p_->port);
        s.qrUrl = base + "/drop/" + p_->token;
        if (p_->shortcutEnabled) {
            s.shortcutUrl = base + "/drop/json?code=" + p_->pin;
            s.nfcUrl = base + "/drop?code=" + p_->pin;
        }
    }
    return s;
}

// ---------------------------------------------------------------------------
// Native LocalSend v2.1 sender

bool ParseAnnouncementJson(std::string_view json, std::string_view senderIp, Peer& peer) {
    if (json.empty() || json.size() > 8192 || !IsPrivateLanIp(senderIp)) return false;
    JsonReader r{json};
    if (!r.Consume('{')) return false;
    Peer parsed;
    parsed.ip = std::string(senderIp);
    parsed.port = kLocalSendPort;
    parsed.protocol = "https";
    if (!r.Consume('}')) {
        for (;;) {
            std::string key;
            if (!r.ReadString(key) || !r.Consume(':')) return false;
            if (key == "alias") { if (!r.ReadString(parsed.alias)) return false; }
            else if (key == "version") { if (!r.ReadString(parsed.version)) return false; }
            else if (key == "deviceModel") { if (!r.ReadString(parsed.deviceModel)) return false; }
            else if (key == "deviceType") { if (!r.ReadString(parsed.deviceType)) return false; }
            else if (key == "fingerprint") { if (!r.ReadString(parsed.fingerprint)) return false; }
            else if (key == "protocol") { if (!r.ReadString(parsed.protocol)) return false; }
            else if (key == "port") {
                uint64_t p = 0;
                if (!r.ReadUint(p) || p == 0 || p > 65535) return false;
                parsed.port = (uint16_t)p;
            } else {
                if (!r.SkipValue()) return false;
            }
            if (r.Consume('}')) break;
            if (!r.Consume(',')) return false;
        }
    }
    parsed.alias = SanitizeUiText(parsed.alias, 64);
    parsed.deviceModel = SanitizeUiText(parsed.deviceModel, 48);
    parsed.deviceType = web::Lower(SanitizeUiText(parsed.deviceType, 24));
    parsed.version = SanitizeUiText(parsed.version, 16);
    parsed.protocol = web::Lower(SanitizeUiText(parsed.protocol, 8));
    parsed.fingerprint = SanitizeUiText(parsed.fingerprint, 128);
    if (parsed.alias.empty() || parsed.fingerprint.empty()) return false;
    if (parsed.protocol != "https" && parsed.protocol != "http") return false;
    peer = std::move(parsed);
    return true;
}

namespace {

struct HttpResponse {
    int status = 0;
    std::string body;
    std::string peerCertDer;
    std::string error;
    bool certMismatch = false;
};

struct UploadBody {
    std::string_view mem;
    ReadOnlyFile* file = nullptr;
    uint64_t fileSize = 0;
    uint64_t* attemptSent = nullptr;
    std::atomic<uint64_t>* totalSent = nullptr;
    const std::atomic<bool>* failed = nullptr;
    void (*onChunk)(void*) = nullptr;
    void* chunkCtx = nullptr;
    char* buf = nullptr;
    size_t bufSize = 0;
};

// Connects to a LAN LocalSend peer over plain HTTP or TLS 1.2/1.3 with strict certificate pinning.
// Streams large files directly from disk in 256 KB chunks without buffering the file in memory.
HttpResponse LocalSendHttp(const std::string& ip, uint16_t port, bool useHttps,
                           std::string_view expectedFingerprint, bool requirePinMatch,
                           const std::string& method, const std::string& path,
                           const std::string& contentType, const UploadBody& body,
                           const std::atomic<bool>& cancel, uint64_t connectTimeoutMs, uint64_t responseTimeoutMs) {
    HttpResponse res;
    if (!IsPrivateLanIp(ip)) {
        res.error = "Blocked non-local destination address for safety.";
        return res;
    }
    EnsureSockets();

    sockaddr_storage ss{};
    int ssLen = 0;
    in_addr a4{};
    in6_addr a6{};
    if (inet_pton(AF_INET, ip.c_str(), &a4) == 1) {
        auto* sa = (sockaddr_in*)&ss;
        sa->sin_family = AF_INET;
        sa->sin_port = htons(port);
        sa->sin_addr = a4;
        ssLen = sizeof(sockaddr_in);
    } else if (inet_pton(AF_INET6, ip.c_str(), &a6) == 1) {
        auto* sa = (sockaddr_in6*)&ss;
        sa->sin6_family = AF_INET6;
        sa->sin6_port = htons(port);
        sa->sin6_addr = a6;
        ssLen = sizeof(sockaddr_in6);
    } else {
        res.error = "Invalid IP address.";
        return res;
    }

    Socket s = socket(ss.ss_family, SOCK_STREAM, IPPROTO_TCP);
    if (s == kBadSocket) { res.error = "Couldn't open a network socket."; return res; }
    struct SockGuard { Socket s; ~SockGuard() { ShutdownSocket(s); CloseSocket(s); } } guard{s};

    int one = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char*)&one, sizeof(one));
    int sndBuf = (int)kStreamChunk;
    setsockopt(s, SOL_SOCKET, SO_SNDBUF, (const char*)&sndBuf, sizeof(sndBuf));
    SetNonBlocking(s);

    int rc = connect(s, (const sockaddr*)&ss, ssLen);
    if (rc != 0 && !WouldBlock()) { res.error = "Couldn't reach the device."; return res; }
    uint64_t cDeadline = web::ClockMs() + connectTimeoutMs;
    while (rc != 0) {
        if (cancel) { res.error = "Cancelled."; return res; }
        if (web::ClockMs() >= cDeadline) { res.error = "Connection timed out."; return res; }
        if (!WaitSocket(s, true, 100)) continue;
        int soErr = 0;
#ifdef _WIN32
        int errLen = sizeof(soErr);
#else
        socklen_t errLen = sizeof(soErr);
#endif
        if (getsockopt(s, SOL_SOCKET, SO_ERROR, (char*)&soErr, &errLen) != 0 || soErr != 0) {
            res.error = "Couldn't connect to the device.";
            return res;
        }
        break;
    }

    auto sendRaw = [&](const char* data, size_t len, uint64_t ioTimeoutMs) -> bool {
        uint64_t dl = web::ClockMs() + ioTimeoutMs;
        while (len && !cancel) {
            if (!WaitSocket(s, true, 100)) {
                if (web::ClockMs() >= dl) return false;
                continue;
            }
            int n = send(s, data, (int)std::min<size_t>(len, 65536),
#ifdef _WIN32
                         0
#else
                         MSG_NOSIGNAL
#endif
            );
            if (n < 0 && WouldBlock()) continue;
            if (n <= 0) return false;
            data += n; len -= (size_t)n;
            dl = web::ClockMs() + ioTimeoutMs;
        }
        return len == 0 && !cancel;
    };

    std::unique_ptr<web::TlsClientSession> tls;
    std::string encIn;
    if (useHttps) {
        tls = std::make_unique<web::TlsClientSession>();
        std::string out;
        int hs = tls->Handshake(encIn, out);
        if (hs < 0) { res.error = "Couldn't start TLS handshake."; return res; }
        if (!out.empty() && !sendRaw(out.data(), out.size(), 10000)) {
            res.error = "Failed sending TLS handshake.";
            return res;
        }
        uint64_t hsDeadline = web::ClockMs() + 10000;
        while (hs == 0) {
            if (cancel) { res.error = "Cancelled."; return res; }
            if (web::ClockMs() >= hsDeadline) { res.error = "TLS handshake timed out."; return res; }
            if (!WaitSocket(s, false, 100)) continue;
            char buf[16384];
            int n = recv(s, buf, sizeof(buf), 0);
            if (n < 0 && WouldBlock()) continue;
            if (n <= 0) { res.error = "Device closed connection during TLS handshake."; return res; }
            if (encIn.size() + (size_t)n > 131072) { res.error = "Oversized TLS handshake."; return res; }
            encIn.append(buf, (size_t)n);
            out.clear();
            hs = tls->Handshake(encIn, out);
            if (!out.empty() && !sendRaw(out.data(), out.size(), 10000)) {
                res.error = "Failed during TLS handshake.";
                return res;
            }
            if (hs < 0) { res.error = "TLS handshake rejected by device."; return res; }
        }
        res.peerCertDer = tls->PeerCertificateDer();
        if (res.peerCertDer.empty()) {
            res.certMismatch = true;
            res.error = "Security check failed: device presented no TLS certificate.";
            return res;
        }
        if (requirePinMatch && !MatchesPeerFingerprint(expectedFingerprint, res.peerCertDer)) {
            res.certMismatch = true;
            res.error = "Security check failed: device certificate does not match its fingerprint.";
            return res;
        }
    }

    auto sendPlain = [&](const char* data, size_t len) -> bool {
        if (!tls) return sendRaw(data, len, 30000);
        std::string out;
        while (len && !cancel) {
            size_t n = std::min<size_t>(len, 65536);
            out.clear();
            if (!tls->Encrypt({data, n}, out) || !sendRaw(out.data(), out.size(), 30000)) return false;
            data += n; len -= n;
        }
        return len == 0 && !cancel;
    };

    uint64_t bodySize = body.file ? body.fileSize : body.mem.size();
    std::string hostHeader = (ip.find(':') != ip.npos ? "[" + ip + "]" : ip) + ":" + std::to_string(port);
    std::string reqHdr = method + " " + path + " HTTP/1.1\r\n"
        "Host: " + hostHeader + "\r\n"
        "User-Agent: cordinal\r\n"
        "Connection: close\r\n";
    if (!contentType.empty()) reqHdr += "Content-Type: " + contentType + "\r\n";
    if (bodySize > 0 || method == "POST") reqHdr += "Content-Length: " + std::to_string(bodySize) + "\r\n";
    reqHdr += "\r\n";

    if (!sendPlain(reqHdr.data(), reqHdr.size())) {
        res.error = cancel ? "Cancelled." : "Failed sending request headers.";
        return res;
    }
    if (!body.mem.empty()) {
        if (!sendPlain(body.mem.data(), body.mem.size())) {
            res.error = cancel ? "Cancelled." : "Transfer interrupted while uploading.";
            return res;
        }
    } else if (body.file && body.fileSize > 0) {
        uint64_t left = body.fileSize;
        while (left && !cancel && !(body.failed && *body.failed)) {
            size_t got = 0;
            if (!body.file->ReadChunk(body.buf, (size_t)std::min<uint64_t>(left, body.bufSize), got) || got == 0 ||
                !sendPlain(body.buf, got)) {
                res.error = cancel ? "Cancelled." : "Transfer interrupted while uploading.";
                return res;
            }
            left -= got;
            if (body.attemptSent) *body.attemptSent += got;
            if (body.totalSent) body.totalSent->fetch_add(got);
            if (body.onChunk) body.onChunk(body.chunkCtx);
        }
        if (left != 0) {
            res.error = cancel ? "Cancelled." : "Transfer interrupted while uploading.";
            return res;
        }
    }

    // Read HTTP response (bounded to kMaxHttpResponse).
    std::string plain;
    if (tls && !encIn.empty()) {
        std::string reply;
        int d = tls->Decrypt(encIn, plain, reply);
        if (!reply.empty()) sendRaw(reply.data(), reply.size(), 5000);
        if (d < 0) { res.error = "TLS decrypt failed."; return res; }
    }
    uint64_t rDeadline = web::ClockMs() + responseTimeoutMs;
    size_t hdrEnd = std::string::npos;
    int64_t expectedLen = -1;
    bool chunked = false;

    auto parseHeaders = [&]() -> bool {
        hdrEnd = plain.find("\r\n\r\n");
        if (hdrEnd == std::string::npos) return false;
        size_t sp1 = plain.find(' ');
        if (sp1 == std::string::npos || sp1 > hdrEnd) return true;
        size_t sp2 = plain.find(' ', sp1 + 1);
        size_t lineEnd = plain.find("\r\n");
        if (sp2 == std::string::npos || sp2 > lineEnd) sp2 = lineEnd;
        std::from_chars(plain.data() + sp1 + 1, plain.data() + sp2, res.status);
        std::string lowerHdr = web::Lower(plain.substr(0, hdrEnd));
        size_t cl = lowerHdr.find("\r\ncontent-length:");
        if (cl != std::string::npos) {
            size_t vs = cl + 17;
            while (vs < lowerHdr.size() && lowerHdr[vs] == ' ') ++vs;
            size_t ve = lowerHdr.find("\r\n", vs);
            if (ve == std::string::npos) ve = lowerHdr.size();
            uint64_t n = 0;
            if (std::from_chars(lowerHdr.data() + vs, lowerHdr.data() + ve, n).ec == std::errc{})
                expectedLen = (int64_t)std::min<uint64_t>(n, kMaxHttpResponse);
        }
        if (lowerHdr.find("\r\ntransfer-encoding:") != std::string::npos &&
            lowerHdr.find("chunked") != std::string::npos) chunked = true;
        return true;
    };

    auto decodeChunked = [](std::string_view src, std::string& out) -> bool {
        out.clear();
        size_t p = 0;
        while (p < src.size()) {
            size_t crlf = src.find("\r\n", p);
            if (crlf == src.npos) return false;
            size_t semi = src.find(';', p);
            size_t endHex = (semi != src.npos && semi < crlf) ? semi : crlf;
            size_t sz = 0;
            auto parsed = std::from_chars(src.data() + p, src.data() + endHex, sz, 16);
            if (parsed.ec != std::errc{} || parsed.ptr != src.data() + endHex) return false;
            p = crlf + 2;
            if (sz == 0) return p <= src.size();
            if (sz > kMaxHttpResponse || out.size() + sz > kMaxHttpResponse ||
                sz > src.size() - p || src.size() - p - sz < 2) return false;
            out.append(src.data() + p, sz);
            p += sz + 2;
        }
        return false;
    };

    for (;;) {
        if (hdrEnd == std::string::npos) parseHeaders();
        if (hdrEnd != std::string::npos) {
            size_t bodyHave = plain.size() - (hdrEnd + 4);
            if (expectedLen >= 0 && bodyHave >= (size_t)expectedLen) {
                res.body = plain.substr(hdrEnd + 4, (size_t)expectedLen);
                break;
            }
            if (chunked) {
                std::string decoded;
                if (decodeChunked(std::string_view(plain).substr(hdrEnd + 4), decoded)) {
                    res.body = std::move(decoded);
                    break;
                }
            }
        }
        if (cancel) { res.error = "Cancelled."; return res; }
        if (web::ClockMs() >= rDeadline) { res.error = "Timed out waiting for response from device."; return res; }
        if (!WaitSocket(s, false, 100)) continue;
        char buf[8192];
        int n = recv(s, buf, sizeof(buf), 0);
        if (n < 0 && WouldBlock()) continue;
        if (n == 0) {
            if (hdrEnd == std::string::npos) parseHeaders();
            if (hdrEnd != std::string::npos) {
                if (chunked) {
                    std::string decoded;
                    if (decodeChunked(std::string_view(plain).substr(hdrEnd + 4), decoded)) res.body = std::move(decoded);
                } else {
                    res.body = plain.substr(hdrEnd + 4);
                }
            }
            break;
        }
        if (n < 0) { res.error = "Connection interrupted."; return res; }
        if (tls) {
            if (encIn.size() + (size_t)n > 131072) { res.error = "Response too large."; return res; }
            encIn.append(buf, (size_t)n);
            std::string reply;
            int d = tls->Decrypt(encIn, plain, reply);
            if (!reply.empty()) sendRaw(reply.data(), reply.size(), 5000);
            if (d < 0) { res.error = "TLS decrypt failed."; return res; }
            if (d == 0) {
                if (hdrEnd == std::string::npos) parseHeaders();
                if (hdrEnd != std::string::npos) res.body = plain.substr(hdrEnd + 4);
                break;
            }
        } else {
            plain.append(buf, (size_t)n);
        }
        if (plain.size() > kMaxHttpResponse + 8192) { res.error = "Response too large."; return res; }
    }

    if (tls) {
        std::string bye;
        tls->Shutdown(bye);
        if (!bye.empty()) sendRaw(bye.data(), bye.size(), 1000);
    }
    if (res.status == 0 && res.error.empty()) res.error = "Device returned an empty response.";
    return res;
}

using TokenPairs = std::vector<std::pair<std::string, std::string>>;

bool ParsePrepareResponse(std::string_view json, std::string& sessionId, TokenPairs& fileTokens) {
    sessionId.clear();
    fileTokens.clear();
    JsonReader r{json};
    if (!r.Consume('{')) return false;
    if (r.Consume('}')) return false;
    for (;;) {
        std::string key;
        if (!r.ReadString(key) || !r.Consume(':')) return false;
        if (key == "sessionId") {
            if (!r.ReadString(sessionId)) return false;
        } else if (key == "files") {
            if (!r.Consume('{')) return false;
            if (!r.Consume('}')) {
                for (;;) {
                    std::string fid, tok;
                    if (!r.ReadString(fid) || !r.Consume(':') || !r.ReadString(tok)) return false;
                    fileTokens.emplace_back(std::move(fid), std::move(tok));
                    if (r.Consume('}')) break;
                    if (!r.Consume(',')) return false;
                }
            }
        } else {
            if (!r.SkipValue()) return false;
        }
        if (r.Consume('}')) break;
        if (!r.Consume(',')) return false;
    }
    return !sessionId.empty();
}

}  // namespace

struct LocalSendClient::Impl {
    mutable std::mutex mutex;
    std::string alias;
    std::string fingerprint;
    std::vector<Peer> peers;
    std::function<void()> notify;

    Socket udp = kBadSocket;
    std::atomic<bool> stop{false};
    std::atomic<bool> announceNow{false};
    std::thread discoverThread;

    // Lazily initialize hostname + CSPRNG fingerprint so constructing LocalSendClient never maps bcrypt.dll at startup.
    void EnsureIdentity() {
        std::lock_guard lock(mutex);
        if (!fingerprint.empty()) return;
        std::string host = HostComputerName();
        alias = host.empty() ? "cordinal" : ("cordinal (" + host + ")");
        fingerprint = web::RandomHex(32);
        if (fingerprint.empty()) fingerprint = "cordinal-session";
    }

    std::string AnnouncementPayload(bool announceFlag) {
        EnsureIdentity();
        return "{\"alias\":" + web::Json(alias) +
               ",\"version\":\"2.1\""
               ",\"deviceModel\":" + web::Json(
#ifdef _WIN32
                   "Windows"
#else
                   "Linux"
#endif
               ) +
               ",\"deviceType\":\"desktop\""
               ",\"fingerprint\":" + web::Json(fingerprint) +
               ",\"port\":" + std::to_string(kLocalSendPort) +
               ",\"protocol\":\"https\""
               ",\"download\":false"
               ",\"announce\":" + (announceFlag ? "true" : "false") +
               ",\"announcement\":" + (announceFlag ? "true" : "false") + "}";
    }

    void SendMulticastOnAllInterfaces(Socket s, const std::string& payload) {
        sockaddr_in dst{};
        dst.sin_family = AF_INET;
        dst.sin_port = htons(kLocalSendPort);
        inet_pton(AF_INET, kLocalSendMulticast, &dst.sin_addr);

        auto ips = web::LocalIPv4();
        bool sentAny = false;
        for (const auto& ip : ips) {
            in_addr iface{};
            if (inet_pton(AF_INET, ip.c_str(), &iface) != 1) continue;
            setsockopt(s, IPPROTO_IP, IP_MULTICAST_IF, (const char*)&iface, sizeof(iface));
            if (sendto(s, payload.data(), (int)payload.size(), 0, (const sockaddr*)&dst, sizeof(dst)) > 0)
                sentAny = true;
        }
        if (!sentAny) {
            sendto(s, payload.data(), (int)payload.size(), 0, (const sockaddr*)&dst, sizeof(dst));
        }
    }

    void UpsertPeer(Peer p) {
        if (ConstantTimeEqual(p.fingerprint, fingerprint)) return;
        p.lastSeenMs = web::ClockMs();
        bool changed = false;
        {
            std::lock_guard lock(mutex);
            std::erase_if(peers, [&](const Peer& existing) {
                return !existing.manual && p.lastSeenMs - existing.lastSeenMs > 60000;
            });
            for (auto& existing : peers) {
                if (existing.fingerprint == p.fingerprint || (existing.ip == p.ip && existing.port == p.port)) {
                    // Preserve pinnedVerified only if the fingerprint stayed identical.
                    bool sameFp = (existing.fingerprint == p.fingerprint);
                    p.pinnedVerified = p.pinnedVerified || (sameFp && existing.pinnedVerified);
                    p.manual = p.manual || existing.manual;
                    if (existing.alias != p.alias || existing.ip != p.ip || existing.port != p.port ||
                        existing.protocol != p.protocol || !sameFp || existing.pinnedVerified != p.pinnedVerified)
                        changed = true;
                    existing = std::move(p);
                    goto done;
                }
            }
            if (!p.manual && peers.size() >= 64) {
                auto oldest = std::min_element(peers.begin(), peers.end(), [](const Peer& a, const Peer& b) {
                    return !a.manual && (b.manual || a.lastSeenMs < b.lastSeenMs);
                });
                if (oldest == peers.end() || oldest->manual) return;
                peers.erase(oldest);
            }
            peers.push_back(std::move(p));
            changed = true;
        }
    done:
        if (changed) {
            std::function<void()> cb;
            { std::lock_guard lock(mutex); cb = notify; }
            if (cb) cb();
        }
    }

    void DiscoveryLoop() {
        uint64_t nextAnnounce = 0;
        while (!stop) {
            uint64_t now = web::ClockMs();
            if (announceNow.exchange(false) || now >= nextAnnounce) {
                SendMulticastOnAllInterfaces(udp, AnnouncementPayload(true));
                nextAnnounce = now + 4000;
            }
            if (!WaitSocket(udp, false, 150)) continue;
            char buf[8192];
            sockaddr_storage from{};
#ifdef _WIN32
            int fromLen = sizeof(from);
#else
            socklen_t fromLen = sizeof(from);
#endif
            int n = recvfrom(udp, buf, sizeof(buf), 0, (sockaddr*)&from, &fromLen);
            if (n <= 0) continue;
            std::string senderIp = PeerIpFromSockaddr((const sockaddr*)&from);
            Peer peer;
            if (!ParseAnnouncementJson({buf, (size_t)n}, senderIp, peer)) continue;
            if (ConstantTimeEqual(peer.fingerprint, fingerprint)) continue;
            UpsertPeer(std::move(peer));
        }
    }
};

LocalSendClient::LocalSendClient() : p_(std::make_unique<Impl>()) {}
LocalSendClient::~LocalSendClient() { StopDiscovery(); }

bool LocalSendClient::StartDiscovery(std::function<void()> notify) {
    StopDiscovery();
    p_->EnsureIdentity();
    EnsureSockets();
    Socket s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == kBadSocket) return false;
    int yes = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char*)&yes, sizeof(yes));
#ifdef SO_REUSEPORT
    setsockopt(s, SOL_SOCKET, SO_REUSEPORT, (const char*)&yes, sizeof(yes));
#endif
    sockaddr_in bindAddr{};
    bindAddr.sin_family = AF_INET;
    bindAddr.sin_addr.s_addr = htonl(INADDR_ANY);
    bindAddr.sin_port = htons(kLocalSendPort);
    if (bind(s, (const sockaddr*)&bindAddr, sizeof(bindAddr)) != 0) {
        // Port 53317 may already be held by another LocalSend app on this PC; fall back to ephemeral
        // UDP port so we can still send multicast announcements and receive unicast/probe replies.
        bindAddr.sin_port = 0;
        if (bind(s, (const sockaddr*)&bindAddr, sizeof(bindAddr)) != 0) {
            CloseSocket(s);
            return false;
        }
    }
    // Join 224.0.0.167 on every active local IPv4 interface (fixes Windows multi-NIC/WSL/VPN issues).
    auto ips = web::LocalIPv4();
    bool joinedAny = false;
    for (const auto& ip : ips) {
        ip_mreq mreq{};
        inet_pton(AF_INET, kLocalSendMulticast, &mreq.imr_multiaddr);
        if (inet_pton(AF_INET, ip.c_str(), &mreq.imr_interface) != 1) continue;
        if (setsockopt(s, IPPROTO_IP, IP_ADD_MEMBERSHIP, (const char*)&mreq, sizeof(mreq)) == 0) joinedAny = true;
    }
    if (!joinedAny) {
        ip_mreq mreq{};
        inet_pton(AF_INET, kLocalSendMulticast, &mreq.imr_multiaddr);
        mreq.imr_interface.s_addr = htonl(INADDR_ANY);
        setsockopt(s, IPPROTO_IP, IP_ADD_MEMBERSHIP, (const char*)&mreq, sizeof(mreq));
    }
    unsigned char ttl = 2;
    setsockopt(s, IPPROTO_IP, IP_MULTICAST_TTL, (const char*)&ttl, sizeof(ttl));
    SetNonBlocking(s);

    {
        std::lock_guard lock(p_->mutex);
        p_->notify = std::move(notify);
        p_->udp = s;
        p_->stop = false;
        p_->announceNow = true;
    }
    p_->discoverThread = std::thread([impl = p_.get()] { impl->DiscoveryLoop(); });
    return true;
}

void LocalSendClient::RefreshDiscovery() {
    p_->announceNow = true;
}

void LocalSendClient::StopDiscovery() {
    if (!p_) return;
    p_->stop = true;
    if (p_->discoverThread.joinable()) p_->discoverThread.join();
    std::lock_guard lock(p_->mutex);
    CloseSocket(p_->udp);
    p_->udp = kBadSocket;
}

std::vector<Peer> LocalSendClient::GetPeers() const {
    std::lock_guard lock(p_->mutex);
    uint64_t now = web::ClockMs();
    std::erase_if(p_->peers, [&](const Peer& peer) { return !peer.manual && now - peer.lastSeenMs > 60000; });
    std::vector<Peer> out;
    for (const auto& peer : p_->peers) out.push_back(peer);
    return out;
}

bool LocalSendClient::ProbePeer(const std::string& ip, uint16_t port, bool useHttps, Peer& outPeer,
                                std::string& error, const std::atomic<bool>* cancel) {
    error.clear();
    if (!IsPrivateLanIp(ip)) {
        error = "Only local network (LAN) IP addresses are allowed.";
        return false;
    }
    if (port == 0) port = kLocalSendPort;
    std::atomic<bool> never{false};
    const auto& c = cancel ? *cancel : never;
    std::string body = p_->AnnouncementPayload(false);
    // POST /api/localsend/v2/register returns the peer's own InfoDto JSON on LocalSend v2.x;
    // fall back to GET /api/localsend/v2/info if needed.
    UploadBody regBody; regBody.mem = body;
    HttpResponse res = LocalSendHttp(ip, port, useHttps, {}, false, "POST", "/api/localsend/v2/register",
                                     "application/json", regBody, c, 4000, 5000);
    if (res.status != 200) {
        res = LocalSendHttp(ip, port, useHttps, {}, false, "GET", "/api/localsend/v2/info",
                            "", UploadBody{}, c, 4000, 5000);
    }
    if (res.status != 200) {
        error = res.error.empty() ? ("Device returned HTTP " + std::to_string(res.status) + ".") : res.error;
        return false;
    }
    Peer peer;
    if (!ParseAnnouncementJson(res.body, ip, peer)) {
        error = "Device replied, but it does not look like a LocalSend v2 receiver.";
        return false;
    }
    peer.port = port;
    peer.protocol = useHttps ? "https" : "http";
    if (useHttps) {
        if (!MatchesPeerFingerprint(peer.fingerprint, res.peerCertDer)) {
            error = "Security check failed: device certificate did not match its reported fingerprint.";
            return false;
        }
        peer.pinnedVerified = true;
    }
    peer.manual = true;
    outPeer = peer;
    p_->UpsertPeer(peer);
    return true;
}

SendResult LocalSendClient::SendToPeer(const Peer& peer, const std::vector<Item>& items, const std::string& pin,
                                       const std::atomic<bool>& cancel,
                                       const std::function<void(const SendProgress&)>& onProgress) const {
    SendResult result;
    p_->EnsureIdentity();
    uint64_t startMs = web::ClockMs();
    if (items.empty()) { result.error = "No files to send."; return result; }
    if (!IsPrivateLanIp(peer.ip)) {
        result.error = "Blocked: target IP is not on your local network.";
        return result;
    }
    bool useHttps = (peer.protocol == "https");
    if (!useHttps && peer.protocol != "http") {
        result.error = "Unsupported protocol.";
        return result;
    }
    if (useHttps && peer.fingerprint.empty()) {
        result.error = "Security check failed: HTTPS device has no fingerprint to verify.";
        return result;
    }

    uint64_t totalBytes = 0;
    for (const auto& it : items) totalBytes += it.size;

    // 1. Streaming SHA-256 pre-hash so the iPhone verifies every byte cryptographically on arrival.
    std::vector<std::string> hashes(items.size());
    for (size_t i = 0; i < items.size(); ++i) {
        if (cancel) { result.cancelled = true; result.error = "Cancelled."; return result; }
        if (onProgress) {
            SendProgress prog;
            prog.phase = SendProgress::Phase::Hashing;
            prog.filesDone = i;
            prog.filesTotal = items.size();
            prog.totalBytes = totalBytes;
            prog.currentFile = items[i].fileName;
            onProgress(prog);
        }
        if (!HashFileSha256(items[i].path, items[i].size, hashes[i], cancel)) {
            result.cancelled = cancel.load();
            result.error = cancel ? "Cancelled." : ("Couldn't read \"" + items[i].fileName + "\" (file changed or missing).");
            return result;
        }
    }

    // 2. Build and send POST /api/localsend/v2/prepare-upload (with strict TLS cert pinning).
    if (onProgress) {
        SendProgress prog;
        prog.phase = SendProgress::Phase::WaitingAccept;
        prog.filesTotal = items.size();
        prog.totalBytes = totalBytes;
        onProgress(prog);
    }

    std::string reqBody = "{\"info\":{\"alias\":" + web::Json(p_->alias) +
        ",\"version\":\"2.1\",\"deviceModel\":" + web::Json(
#ifdef _WIN32
            "Windows"
#else
            "Linux"
#endif
        ) +
        ",\"deviceType\":\"desktop\",\"fingerprint\":" + web::Json(p_->fingerprint) +
        ",\"port\":" + std::to_string(kLocalSendPort) +
        ",\"protocol\":\"https\",\"download\":false},\"files\":{";
    for (size_t i = 0; i < items.size(); ++i) {
        if (i) reqBody += ',';
        const auto& it = items[i];
        reqBody += web::Json(it.id) + ":{\"id\":" + web::Json(it.id) +
                   ",\"fileName\":" + web::Json(it.fileName) +
                   ",\"size\":" + std::to_string(it.size) +
                   ",\"fileType\":" + web::Json(it.mime) +
                   ",\"sha256\":" + web::Json(hashes[i]) + "}";
    }
    reqBody += "}}";

    std::string preparePath = "/api/localsend/v2/prepare-upload";
    if (!pin.empty()) preparePath += "?pin=" + UrlEncode(pin);

    UploadBody prepBody; prepBody.mem = reqBody;
    HttpResponse prep = LocalSendHttp(peer.ip, peer.port, useHttps, peer.fingerprint, useHttps,
                                      "POST", preparePath, "application/json", prepBody,
                                      cancel, 8000, 90000);
    if (cancel) { result.cancelled = true; result.error = "Cancelled."; return result; }
    if (prep.certMismatch) { result.error = prep.error; return result; }
    if (prep.status == 401) {
        result.needsPin = true;
        result.error = pin.empty() ? (peer.alias + " requires a PIN.") : "Wrong PIN. Try again.";
        return result;
    }
    if (prep.status == 403) { result.error = "Transfer declined on " + peer.alias + "."; return result; }
    if (prep.status == 409) { result.error = peer.alias + " is busy with another transfer."; return result; }
    if (prep.status == 429) { result.error = "Too many requests. Wait a moment and try again."; return result; }
    if (prep.status == 204) {
        result.ok = true;
        result.filesSkipped = items.size();
        result.elapsedMs = web::ClockMs() - startMs;
        return result;
    }
    if (prep.status != 200) {
        result.error = prep.error.empty() ? ("Device returned HTTP " + std::to_string(prep.status) + ".") : prep.error;
        return result;
    }
    if (!prep.peerCertDer.empty()) result.peerFingerprint = CertFingerprintHex(prep.peerCertDer);

    std::string sessionId;
    TokenPairs fileTokens;
    if (!ParsePrepareResponse(prep.body, sessionId, fileTokens)) {
        result.error = "Device returned an unreadable session response.";
        return result;
    }

    struct UploadJob {
        const Item* item = nullptr;
        std::string token;
    };
    std::vector<UploadJob> jobs;
    uint64_t acceptedBytes = 0;
    for (const auto& it : items) {
        std::string tok;
        for (const auto& kv : fileTokens) if (kv.first == it.id) { tok = kv.second; break; }
        if (!tok.empty()) {
            jobs.push_back({&it, std::move(tok)});
            acceptedBytes += it.size;
        } else {
            ++result.filesSkipped;
        }
    }
    if (jobs.empty()) {
        result.ok = true;
        result.elapsedMs = web::ClockMs() - startMs;
        return result;
    }

    // 3. Parallel pipelined streaming uploads (up to 3 concurrent streams, 256 KB buffers).
    std::atomic<size_t> nextJob{0};
    std::atomic<size_t> doneCount{0};
    std::atomic<uint64_t> sentBytes{0};
    std::atomic<bool> failed{false};
    std::mutex errMutex;
    std::string firstError;
    uint64_t uploadStartMs = web::ClockMs();
    std::atomic<uint64_t> lastProgMs{0};

    auto reportProgress = [&](const std::string& currentName, bool force) {
        if (!onProgress) return;
        uint64_t now = web::ClockMs();
        uint64_t prev = lastProgMs.load();
        if (!force && now - prev < 60) return;
        lastProgMs.store(now);
        SendProgress prog;
        prog.phase = SendProgress::Phase::Uploading;
        prog.filesDone = doneCount.load();
        prog.filesTotal = jobs.size();
        prog.bytesSent = sentBytes.load();
        prog.totalBytes = acceptedBytes;
        uint64_t dt = std::max<uint64_t>(1, now - uploadStartMs);
        prog.bytesPerSec = (prog.bytesSent * 1000) / dt;
        prog.currentFile = currentName;
        onProgress(prog);
    };

    auto uploadWorker = [&]() {
#ifdef _WIN32
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#else
        setpriority(PRIO_PROCESS, 0, 10);
#endif
        std::vector<char> buf(kStreamChunk);
        for (;;) {
            if (cancel || failed) return;
            size_t idx = nextJob.fetch_add(1);
            if (idx >= jobs.size()) return;
            const UploadJob& job = jobs[idx];
            std::string uploadPath = "/api/localsend/v2/upload?sessionId=" + UrlEncode(sessionId) +
                "&fileId=" + UrlEncode(job.item->id) + "&token=" + UrlEncode(job.token);

            bool ok = false;
            std::string lastErr;
            // Up to 2 attempts on transient LAN hiccups (never retry on cert mismatch or 4xx).
            for (int attempt = 0; attempt < 2 && !ok && !cancel && !failed; ++attempt) {
                uint64_t attemptSent = 0;
                ReadOnlyFile file;
                if (!file.Open(job.item->path) || file.size != job.item->size) {
                    lastErr = "Couldn't read \"" + job.item->fileName + "\" (file changed).";
                    break;
                }
                struct ChunkNote { std::remove_reference_t<decltype(reportProgress)>* fn; const std::string* name; } note{&reportProgress, &job.item->fileName};
                UploadBody upBody;
                upBody.file = &file;
                upBody.fileSize = job.item->size;
                upBody.attemptSent = &attemptSent;
                upBody.totalSent = &sentBytes;
                upBody.failed = &failed;
                upBody.buf = buf.data();
                upBody.bufSize = buf.size();
                upBody.chunkCtx = &note;
                upBody.onChunk = [](void* ctx) { auto* n = (ChunkNote*)ctx; (*n->fn)(*n->name, false); };
                HttpResponse up = LocalSendHttp(
                    peer.ip, peer.port, useHttps, peer.fingerprint, useHttps,
                    "POST", uploadPath, "application/octet-stream", upBody,
                    cancel, 8000, 60000);
                if (up.status == 200 || up.status == 204) {
                    ok = true;
                } else {
                    if (attemptSent) sentBytes.fetch_sub(attemptSent);
                    lastErr = up.error.empty() ? ("Upload failed for \"" + job.item->fileName + "\" (HTTP " +
                                                  std::to_string(up.status) + ").") : up.error;
                    if (up.certMismatch || (up.status >= 400 && up.status < 500)) break;
                }
            }
            if (ok) {
                doneCount.fetch_add(1);
                reportProgress(job.item->fileName, true);
            } else {
                failed = true;
                std::lock_guard lock(errMutex);
                if (firstError.empty()) firstError = lastErr;
                return;
            }
        }
    };

    size_t workerCount = std::min<size_t>(kMaxParallelUploads, jobs.size());
    std::vector<std::thread> pool;
    pool.reserve(workerCount);
    for (size_t i = 0; i < workerCount; ++i) pool.emplace_back(uploadWorker);
    for (auto& t : pool) t.join();

    // 4. Clean remote /cancel if aborted or failed mid-session so the iPhone discards partial temp files.
    if (cancel || failed) {
        if (onProgress) {
            SendProgress prog;
            prog.phase = SendProgress::Phase::Cancelling;
            prog.filesDone = doneCount.load();
            prog.filesTotal = jobs.size();
            prog.bytesSent = sentBytes.load();
            prog.totalBytes = acceptedBytes;
            onProgress(prog);
        }
        std::atomic<bool> noCancel{false};
        std::string cancelPath = "/api/localsend/v2/cancel?sessionId=" + UrlEncode(sessionId);
        LocalSendHttp(peer.ip, peer.port, useHttps, peer.fingerprint, useHttps,
                      "POST", cancelPath, "", UploadBody{}, noCancel, 2000, 2000);
        result.cancelled = cancel.load();
        result.filesSent = doneCount.load();
        result.bytesSent = sentBytes.load();
        result.elapsedMs = web::ClockMs() - startMs;
        result.error = cancel ? "Transfer cancelled." : (firstError.empty() ? "Transfer failed." : firstError);
        return result;
    }

    result.ok = true;
    result.filesSent = doneCount.load();
    result.bytesSent = sentBytes.load();
    result.elapsedMs = web::ClockMs() - startMs;
    if (onProgress) {
        SendProgress prog;
        prog.phase = SendProgress::Phase::Done;
        prog.filesDone = result.filesSent;
        prog.filesTotal = jobs.size();
        prog.bytesSent = result.bytesSent;
        prog.totalBytes = acceptedBytes;
        uint64_t dt = std::max<uint64_t>(1, web::ClockMs() - uploadStartMs);
        prog.bytesPerSec = (result.bytesSent * 1000) / dt;
        onProgress(prog);
    }
    return result;
}

}  // namespace sendphone
