// Send to phone: Quick Drop QR (+ /drop endpoint for Apple Shortcuts & NFC stickers) and a native,
// certificate-pinned LocalSend v2.1 sender. All network work runs off the UI thread on owned value
// snapshots; source music files are only ever opened read-only.
#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace sendphone {

// One selected track staged to send. Captured on the UI thread so workers never touch Library.
struct Item {
    std::wstring path;
    std::string id;         // opaque index ("f0", "f1", ...), never a filesystem path
    std::string fileName;   // sanitized and deduplicated for the phone
    std::string title;
    std::string artist;
    std::string album;
    std::string mime;
    uint64_t size = 0;
    uint64_t fileTime = 0;
    bool iosFriendly = true;
};

// Prepares a safe, deduplicated, read-only transfer batch from raw track snapshots.
// Skips subtracks (CUE / multi-song rips with no standalone file) and missing files.
void PrepareBatch(const std::vector<Item>& raw, std::vector<Item>& out,
                  size_t& skippedSubtracks, size_t& skippedMissing);

// Security & integrity helpers (also covered directly by selftest_send.cpp).
bool IsPrivateLanIp(std::string_view ip);
bool ConstantTimeEqual(std::string_view a, std::string_view b);
std::string CertFingerprintHex(std::string_view der);
std::string CertPemFingerprintHex(std::string_view der);
bool MatchesPeerFingerprint(std::string_view announcedFingerprint, std::string_view certDer);
std::string ShortFingerprint(std::string_view fingerprint);
bool IsIosFriendlyExtension(std::wstring_view path);
bool HashFileSha256(const std::wstring& path, uint64_t expectedSize, std::string& hexOut,
                    const std::atomic<bool>& cancel);

// ---------------------------------------------------------------------------
// Quick Drop QR + /drop server (ephemeral, LAN-only, capability-token + PIN gated)

struct DropConfig {
    uint16_t port = 8788;       // 0 = loopback-only ephemeral port (for tests)
    bool shortcutEnabled = false;
    std::string shortcutPin;    // optional 6-digit PIN; empty generates a fresh random 6-digit PIN
    uint64_t idleTimeoutMs = 15ull * 60 * 1000;  // auto-expire after 15 minutes idle
    std::function<void()> notify;
};

struct DropStatus {
    bool running = false;
    bool expired = false;
    uint16_t port = 0;
    std::string qrUrl;          // http://<lan>:<port>/drop/<token>
    std::string shortcutUrl;    // http://<lan>:<port>/drop/json?code=<pin> (when shortcutEnabled)
    std::string nfcUrl;         // http://<lan>:<port>/drop?code=<pin> (when shortcutEnabled)
    std::string pin;
    bool shortcutEnabled = false;
    bool pinLocked = false;
    uint64_t downloads = 0;
    uint64_t bytesSent = 0;
    unsigned activeTransfers = 0;
    std::string lastClientIp;
    std::string error;
};

class QuickDropServer {
public:
    QuickDropServer();
    ~QuickDropServer();
    QuickDropServer(const QuickDropServer&) = delete;
    QuickDropServer& operator=(const QuickDropServer&) = delete;

    bool Start(std::vector<Item> items, const DropConfig& config);
    void Stop();
    void SetShortcutEnabled(bool enabled, const std::string& pin = {});
    void RegeneratePin();
    DropStatus GetStatus() const;

private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

// ---------------------------------------------------------------------------
// Native LocalSend v2.1 sender (multi-NIC discovery, pinned-cert TLS, parallel uploads)

struct Peer {
    std::string alias;
    std::string version;
    std::string deviceModel;
    std::string deviceType;     // "mobile", "desktop", "web", "headless", "server"
    std::string fingerprint;
    std::string ip;
    std::string protocol;       // "https" or "http"
    uint16_t port = 53317;
    uint64_t lastSeenMs = 0;
    bool pinnedVerified = false;
    bool manual = false;
};

// Parses a LocalSend v2.x UDP/HTTP device announcement JSON object into `peer`.
// Rejects malformed packets, non-LAN IPs, invalid ports, and unsupported protocols.
bool ParseAnnouncementJson(std::string_view json, std::string_view senderIp, Peer& peer);

struct SendProgress {
    enum class Phase { Hashing, WaitingAccept, Uploading, Cancelling, Done };
    Phase phase = Phase::Hashing;
    size_t filesDone = 0;
    size_t filesTotal = 0;
    uint64_t bytesSent = 0;
    uint64_t totalBytes = 0;
    uint64_t bytesPerSec = 0;
    std::string currentFile;
};

struct SendResult {
    bool ok = false;
    bool cancelled = false;
    bool needsPin = false;
    size_t filesSent = 0;
    size_t filesSkipped = 0;
    uint64_t bytesSent = 0;
    uint64_t elapsedMs = 0;
    std::string error;
    std::string peerFingerprint;
};

class LocalSendClient {
public:
    LocalSendClient();
    ~LocalSendClient();
    LocalSendClient(const LocalSendClient&) = delete;
    LocalSendClient& operator=(const LocalSendClient&) = delete;

    // Starts UDP multicast discovery on 224.0.0.167:53317 across all active LAN IPv4 interfaces.
    bool StartDiscovery(std::function<void()> notify);
    void RefreshDiscovery();
    void StopDiscovery();
    std::vector<Peer> GetPeers() const;

    // Directly probes a LAN IP (useful when Wi-Fi routers block UDP multicast).
    // Strictly enforces IsPrivateLanIp and verifies TLS cert fingerprint for HTTPS peers.
    bool ProbePeer(const std::string& ip, uint16_t port, bool useHttps, Peer& outPeer,
                   std::string& error, const std::atomic<bool>* cancel = nullptr);
    void AddManualPeer(const Peer& peer);

    // Sends `items` to `peer` using LocalSend v2.1: streaming SHA-256 pre-hash, certificate-pinned
    // prepare-upload, up to 3 parallel streaming uploads, and clean remote /cancel on abort.
    SendResult SendToPeer(const Peer& peer, const std::vector<Item>& items, const std::string& pin,
                          const std::atomic<bool>& cancel,
                          const std::function<void(const SendProgress&)>& onProgress) const;

    const std::string& LocalAlias() const;
    const std::string& LocalFingerprint() const;

private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

}  // namespace sendphone
