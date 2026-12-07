// Send to phone (send_phone.h): LAN IP guard, announcement parsing, batch prep, Quick Drop HTTP
// server (capability tokens, byte ranges, streaming ZIP, Shortcut/NFC PIN lockout), and native
// LocalSend v2.1 over loopback HTTPS with certificate fingerprint pinning, MITM blocking, parallel
// uploads, SHA-256 verification, PIN challenge, decline/busy handling, and ProbePeer.
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include "selftest_common.h"
#include "send_phone.h"
#include "web_internal.h"
#include "web_tls.h"

#include <atomic>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace {

bool WriteAll(const std::wstring& path, std::string_view bytes) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD wrote = 0;
    bool ok = WriteFile(h, bytes.data(), (DWORD)bytes.size(), &wrote, nullptr) && wrote == bytes.size();
    CloseHandle(h);
    return ok;
}

struct RawReply {
    int status = 0;
    std::string headers;
    std::string body;
};

RawReply LocalHttpGet(uint16_t port, const std::string& path, const std::string& extraHeaders = {}) {
    RawReply r;
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return r;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    if (connect(s, (const sockaddr*)&addr, sizeof(addr)) != 0) { closesocket(s); return r; }
    std::string req = "GET " + path + " HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string(port) + "\r\n" +
                      extraHeaders + "Connection: close\r\n\r\n";
    send(s, req.data(), (int)req.size(), 0);
    std::string raw;
    char buf[8192];
    int n = 0;
    while ((n = recv(s, buf, sizeof(buf), 0)) > 0) raw.append(buf, (size_t)n);
    closesocket(s);
    size_t cut = raw.find("\r\n\r\n");
    if (cut == raw.npos) return r;
    r.headers = raw.substr(0, cut);
    r.body = raw.substr(cut + 4);
    size_t sp = r.headers.find(' ');
    if (sp != r.headers.npos) r.status = atoi(r.headers.c_str() + sp + 1);
    return r;
}

// Loopback HTTPS mock LocalSend v2.1 receiver backed by real SChannel TlsSession.
struct MockLocalSendReceiver {
    SOCKET listener = INVALID_SOCKET;
    uint16_t port = 0;
    std::shared_ptr<web::TlsIdentity> identity;
    std::string certDer;
    std::string fingerprint;
    std::wstring keyName;

    std::atomic<bool> stop{false};
    std::thread serverThread;
    std::mutex mutex;
    std::string requiredPin;
    int forcePrepareStatus = 0;  // 0 = normal accept, else e.g. 403 or 409
    std::string spoofInfoFingerprint;
    int prepareCount = 0;
    int cancelCount = 0;
    std::string lastPrepareBody;
    std::unordered_map<std::string, std::string> uploaded;  // fileId -> raw bytes

    ~MockLocalSendReceiver() {
        Stop();
        if (!keyName.empty()) web::DeleteTlsKey(keyName);
    }

    bool Start(const std::wstring& uniqueTag) {
        keyName = L"cordinal send test " + uniqueTag;
        std::string err;
        if (!web::EnsureTlsKey(keyName, err)) return false;
        certDer = web::SelfSignedCertificate(keyName, {"127.0.0.1"}, 2);
        if (certDer.empty()) return false;
        identity = web::TlsIdentity::Create({certDer}, keyName, err);
        if (!identity) return false;
        fingerprint = sendphone::CertFingerprintHex(certDer);

        listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listener == INVALID_SOCKET) return false;
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        if (bind(listener, (const sockaddr*)&addr, sizeof(addr)) != 0 || listen(listener, 16) != 0) {
            closesocket(listener); listener = INVALID_SOCKET; return false;
        }
        int len = sizeof(addr);
        getsockname(listener, (sockaddr*)&addr, &len);
        port = ntohs(addr.sin_port);
        u_long nb = 1;
        ioctlsocket(listener, FIONBIO, &nb);

        serverThread = std::thread([this] { Loop(); });
        return true;
    }

    void Stop() {
        stop = true;
        if (serverThread.joinable()) serverThread.join();
        if (listener != INVALID_SOCKET) { closesocket(listener); listener = INVALID_SOCKET; }
    }

    void HandleClient(SOCKET s) {
        u_long blocking = 0;
        ioctlsocket(s, FIONBIO, &blocking);
        DWORD tv = 5000;
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&tv, sizeof(tv));
        setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char*)&tv, sizeof(tv));

        web::TlsSession tls(identity);
        std::string encIn, plain, encOut;
        auto sendAll = [&](const std::string& bytes) -> bool {
            size_t off = 0;
            while (off < bytes.size()) {
                int n = send(s, bytes.data() + off, (int)(bytes.size() - off), 0);
                if (n <= 0) return false;
                off += (size_t)n;
            }
            return true;
        };

        // TLS handshake
        char buf[16384];
        for (;;) {
            int n = recv(s, buf, sizeof(buf), 0);
            if (n <= 0) { closesocket(s); return; }
            encIn.append(buf, (size_t)n);
            encOut.clear();
            int hs = tls.Handshake(encIn, encOut);
            if (!encOut.empty() && !sendAll(encOut)) { closesocket(s); return; }
            if (hs < 0) { closesocket(s); return; }
            if (hs == 1) break;
        }
        if (!encIn.empty()) {
            encOut.clear();
            if (tls.Decrypt(encIn, plain, encOut) < 0) { closesocket(s); return; }
            if (!encOut.empty()) sendAll(encOut);
        }

        // Read HTTP headers + exact Content-Length body.
        size_t hdrEnd = std::string::npos;
        size_t contentLen = 0;
        for (;;) {
            if (hdrEnd == std::string::npos) {
                hdrEnd = plain.find("\r\n\r\n");
                if (hdrEnd != std::string::npos) {
                    std::string low = web::Lower(plain.substr(0, hdrEnd));
                    size_t cl = low.find("\r\ncontent-length:");
                    if (cl != std::string::npos) contentLen = (size_t)strtoull(low.c_str() + cl + 17, nullptr, 10);
                }
            }
            if (hdrEnd != std::string::npos && plain.size() >= hdrEnd + 4 + contentLen) break;
            int n = recv(s, buf, sizeof(buf), 0);
            if (n <= 0) { closesocket(s); return; }
            encIn.append(buf, (size_t)n);
            encOut.clear();
            int d = tls.Decrypt(encIn, plain, encOut);
            if (!encOut.empty()) sendAll(encOut);
            if (d <= 0) break;
        }
        if (hdrEnd == std::string::npos) { closesocket(s); return; }
        std::string head = plain.substr(0, hdrEnd);
        std::string body = plain.substr(hdrEnd + 4, std::min(contentLen, plain.size() - (hdrEnd + 4)));
        size_t sp1 = head.find(' '), sp2 = head.find(' ', sp1 + 1);
        std::string target = (sp1 != head.npos && sp2 != head.npos) ? head.substr(sp1 + 1, sp2 - sp1 - 1) : "/";
        size_t q = target.find('?');
        std::string path = q == target.npos ? target : target.substr(0, q);
        std::map<std::string, std::string> query;
        if (q != target.npos) web::ParseQuery(target.substr(q + 1), query);

        int code = 404;
        std::string replyBody;
        if (path == "/api/localsend/v2/info" || path == "/api/localsend/v2/register") {
            std::string fp;
            { std::lock_guard lock(mutex); fp = spoofInfoFingerprint.empty() ? fingerprint : spoofInfoFingerprint; }
            code = 200;
            replyBody = "{\"alias\":\"Test iPhone\",\"version\":\"2.1\",\"deviceModel\":\"iOS\","
                        "\"deviceType\":\"mobile\",\"fingerprint\":" + web::Json(fp) +
                        ",\"port\":" + std::to_string(port) + ",\"protocol\":\"https\"}";
        } else if (path == "/api/localsend/v2/prepare-upload") {
            std::lock_guard lock(mutex);
            ++prepareCount;
            lastPrepareBody = body;
            if (forcePrepareStatus) {
                code = forcePrepareStatus;
                replyBody = "{\"message\":\"forced\"}";
            } else if (!requiredPin.empty() && query["pin"] != requiredPin) {
                code = 401;
                replyBody = "{\"message\":\"pin required\"}";
            } else {
                // Accept every file id ("f0", "f1", ...) present in body.
                code = 200;
                replyBody = "{\"sessionId\":\"sess-42\",\"files\":{";
                bool first = true;
                for (int i = 0; i < 16; ++i) {
                    std::string fid = "f" + std::to_string(i);
                    if (body.find("\"" + fid + "\":") != body.npos) {
                        if (!first) replyBody += ',';
                        first = false;
                        replyBody += "\"" + fid + "\":\"tok-" + fid + "\"";
                    }
                }
                replyBody += "}}";
            }
        } else if (path == "/api/localsend/v2/upload") {
            std::string fid = query["fileId"];
            std::string tok = query["token"];
            if (query["sessionId"] == "sess-42" && tok == "tok-" + fid) {
                std::lock_guard lock(mutex);
                uploaded[fid] = body;
                code = 200;
            } else {
                code = 403;
            }
        } else if (path == "/api/localsend/v2/cancel") {
            std::lock_guard lock(mutex);
            ++cancelCount;
            code = 200;
        }

        std::string resp = "HTTP/1.1 " + std::to_string(code) + " OK\r\nContent-Type: application/json\r\n"
                           "Content-Length: " + std::to_string(replyBody.size()) + "\r\nConnection: close\r\n\r\n" + replyBody;
        encOut.clear();
        if (tls.Encrypt(resp, encOut)) sendAll(encOut);
        encOut.clear();
        tls.Shutdown(encOut);
        if (!encOut.empty()) sendAll(encOut);
        closesocket(s);
    }

    void Loop() {
        std::vector<std::thread> handlers;
        while (!stop) {
            fd_set fds; FD_ZERO(&fds); FD_SET(listener, &fds);
            timeval tv{0, 50000};
            if (select((int)(listener + 1), &fds, nullptr, nullptr, &tv) <= 0) continue;
            SOCKET c = accept(listener, nullptr, nullptr);
            if (c == INVALID_SOCKET) continue;
            handlers.emplace_back([this, c] { HandleClient(c); });
        }
        for (auto& t : handlers) if (t.joinable()) t.join();
    }
};

}  // namespace

void TestSendPhone(const std::wstring& scratch) {
    WSADATA wsa{};
    if (!Ready(WSAStartup(MAKEWORD(2, 2), &wsa) == 0, L"loopback sockets for Send to phone")) return;
    CreateDirectoryW(scratch.c_str(), nullptr);

    // 1. Strict LAN-only IP guard.
    Check(sendphone::IsPrivateLanIp("127.0.0.1"), L"LAN guard allows IPv4 loopback");
    Check(sendphone::IsPrivateLanIp("::1"), L"LAN guard allows IPv6 loopback");
    Check(sendphone::IsPrivateLanIp("192.168.1.42"), L"LAN guard allows 192.168/16");
    Check(sendphone::IsPrivateLanIp("10.20.30.40"), L"LAN guard allows 10/8");
    Check(sendphone::IsPrivateLanIp("172.16.0.1"), L"LAN guard allows 172.16/12 lower");
    Check(sendphone::IsPrivateLanIp("172.31.255.254"), L"LAN guard allows 172.16/12 upper");
    Check(sendphone::IsPrivateLanIp("169.254.12.34"), L"LAN guard allows link-local");
    Check(sendphone::IsPrivateLanIp("100.64.5.6"), L"LAN guard allows CGNAT/Tailscale");
    Check(sendphone::IsPrivateLanIp("fe80::1"), L"LAN guard allows IPv6 link-local");
    Check(sendphone::IsPrivateLanIp("fd12:3456::1"), L"LAN guard allows IPv6 ULA");
    Check(!sendphone::IsPrivateLanIp("8.8.8.8"), L"LAN guard blocks public IPv4 8.8.8.8");
    Check(!sendphone::IsPrivateLanIp("1.1.1.1"), L"LAN guard blocks public IPv4 1.1.1.1");
    Check(!sendphone::IsPrivateLanIp("172.32.0.1"), L"LAN guard blocks 172.32/16");
    Check(!sendphone::IsPrivateLanIp("192.169.1.1"), L"LAN guard blocks 192.169/16");
    Check(!sendphone::IsPrivateLanIp("2606:4700::1"), L"LAN guard blocks public IPv6");
    Check(!sendphone::IsPrivateLanIp("::ffff:8.8.8.8"), L"LAN guard blocks IPv4-mapped public IPv6");
    Check(!sendphone::IsPrivateLanIp(""), L"LAN guard blocks empty IP");
    Check(!sendphone::IsPrivateLanIp("example.com"), L"LAN guard blocks hostname");

    // 2. Announcement parser & input hardening.
    sendphone::Peer parsed;
    Check(sendphone::ParseAnnouncementJson(
              "{\"alias\":\"Casen's iPhone\",\"version\":\"2.1\",\"deviceModel\":\"iOS\","
              "\"deviceType\":\"mobile\",\"fingerprint\":\"abcdef0123456789\",\"port\":53317,\"protocol\":\"https\"}",
              "192.168.1.42", parsed),
          L"valid LocalSend announcement parses");
    Check(parsed.alias == "Casen's iPhone" && parsed.port == 53317 && parsed.protocol == "https",
          L"parsed LocalSend announcement preserves fields");
    Check(!sendphone::ParseAnnouncementJson(
              "{\"alias\":\"Attacker\",\"fingerprint\":\"abc\",\"port\":53317,\"protocol\":\"https\"}",
              "8.8.8.8", parsed),
          L"announcement from public IP is rejected");
    Check(!sendphone::ParseAnnouncementJson(
              "{\"alias\":\"Bad\",\"fingerprint\":\"abc\",\"port\":0,\"protocol\":\"https\"}",
              "192.168.1.42", parsed),
          L"announcement with port 0 is rejected");
    Check(!sendphone::ParseAnnouncementJson(
              "{\"alias\":\"Bad\",\"fingerprint\":\"abc\",\"port\":53317,\"protocol\":\"ftp\"}",
              "192.168.1.42", parsed),
          L"announcement with unsupported protocol is rejected");

    // 3. Batch preparation: dedup, subtrack skip, missing skip, iOS compatibility hint.
    std::wstring f1 = scratch + L"\\track_a.mp3";
    std::wstring f2 = scratch + L"\\track_b.mp3";
    std::wstring f3 = scratch + L"\\track_c.opus";
    std::wstring f4 = scratch + L"\\track_big.flac";
    std::string data1 = "ID3-fake-mp3-payload-one-1234567890";
    std::string data2 = "ID3-fake-mp3-payload-two-abcdefghij";
    std::string data3 = "OggS-fake-opus-payload-three";
    std::string data4(320 * 1024, 'F');
    for (size_t i = 0; i < data4.size(); ++i) data4[i] = (char)((i * 31 + 7) & 0xFF);
    Check(WriteAll(f1, data1) && WriteAll(f2, data2) && WriteAll(f3, data3) && WriteAll(f4, data4),
          L"created test audio fixtures");

    std::vector<sendphone::Item> raw;
    raw.push_back({f1, "", "", "Same Title", "Artist", "", "", 0, 0, true});
    raw.push_back({f2, "", "", "Same Title", "Artist", "", "", 0, 0, true});
    raw.push_back({f3, "", "", "Opus Track", "Artist", "", "", 0, 0, true});
    raw.push_back({f4, "", "", "Big Lossless", "Artist", "", "", 0, 0, true});
    raw.push_back({f1 + L"|1", "", "", "Cue Subtrack", "", "", "", 0, 0, true});
    raw.push_back({scratch + L"\\does_not_exist.flac", "", "", "Missing", "", "", "", 0, 0, true});

    std::vector<sendphone::Item> batch;
    size_t skipSub = 0, skipMiss = 0;
    sendphone::PrepareBatch(raw, batch, skipSub, skipMiss);
    Check(batch.size() == 4 && skipSub == 1 && skipMiss == 1, L"PrepareBatch skips subtrack & missing file");
    Check(batch[0].fileName != batch[1].fileName && batch[1].fileName.find("(2)") != std::string::npos,
          L"PrepareBatch deduplicates colliding filenames");
    Check(batch[0].iosFriendly && !batch[2].iosFriendly && batch[3].iosFriendly,
          L"PrepareBatch tags non-iOS-native extensions");

    // 4. Quick Drop QR + /drop server (loopback ephemeral port).
    {
        sendphone::QuickDropServer drop;
        sendphone::DropConfig cfg;
        cfg.port = 0;  // loopback ephemeral
        cfg.shortcutEnabled = false;
        Check(drop.Start(batch, cfg), L"QuickDropServer starts on loopback");
        auto st = drop.GetStatus();
        Check(st.running && st.port > 0 && st.qrUrl.find("/drop/") != std::string::npos,
              L"QuickDropServer exposes capability-token QR URL");
        std::string dropPath = st.qrUrl.substr(st.qrUrl.find("/drop/"));

        // Unauthorized paths rejected without disclosing track info.
        auto r0 = LocalHttpGet(st.port, "/drop");
        Check(r0.status == 403 && r0.body.find("Same Title") == std::string::npos,
              L"/drop returns 403 with no track leak when Shortcut mode is off");
        auto rBad = LocalHttpGet(st.port, "/drop/00000000000000000000000000000000");
        Check(rBad.status == 403, L"wrong capability token returns 403");

        // Valid drop page has security headers and lists staged songs.
        auto rPage = LocalHttpGet(st.port, dropPath);
        Check(rPage.status == 200 && rPage.body.find("Same Title") != std::string::npos &&
              rPage.headers.find("X-Content-Type-Options: nosniff") != std::string::npos &&
              rPage.headers.find("Content-Security-Policy:") != std::string::npos,
              L"valid drop page serves HTML with security headers");

        // Individual file download + byte-range resume + path traversal rejection.
        auto rFile = LocalHttpGet(st.port, dropPath + "/file/0");
        Check(rFile.status == 200 && rFile.body == data1 &&
              rFile.headers.find("Content-Disposition: attachment;") != std::string::npos,
              L"Quick Drop file/0 downloads exact bytes");
        auto rRange = LocalHttpGet(st.port, dropPath + "/file/0", "Range: bytes=4-13\r\n");
        Check(rRange.status == 206 && rRange.body == data1.substr(4, 10),
              L"Quick Drop supports 206 Partial Content resume");
        auto rOob = LocalHttpGet(st.port, dropPath + "/file/99");
        auto rTrav = LocalHttpGet(st.port, dropPath + "/file/..%2ftrack_a.mp3");
        Check(rOob.status == 404 && (rTrav.status == 400 || rTrav.status == 404),
              L"out-of-bounds returns 404 and traversal path is rejected");

        // Streaming stored ZIP contains PK header and exceeds raw payload sum.
        auto rZip = LocalHttpGet(st.port, dropPath + "/all.zip");
        Check(rZip.status == 200 && rZip.body.starts_with("PK\x03\x04") &&
              rZip.body.size() > data1.size() + data2.size() + data3.size() + data4.size(),
              L"Quick Drop all.zip streams a valid stored ZIP");
        Check(drop.GetStatus().downloads >= 2, L"Quick Drop tracks download count");

        // Shortcut / NFC PIN mode + 5-strike lockout.
        drop.SetShortcutEnabled(true, "135790");
        auto stSc = drop.GetStatus();
        Check(stSc.shortcutEnabled && stSc.pin == "135790" && !stSc.shortcutUrl.empty() && !stSc.nfcUrl.empty(),
              L"Shortcut/NFC mode publishes JSON and NFC URLs");
        auto rJson = LocalHttpGet(st.port, "/drop/json?code=135790");
        Check(rJson.status == 200 && rJson.body.find("\"count\":4") != std::string::npos &&
              rJson.body.find(dropPath + "/file/0") != std::string::npos,
              L"Shortcut JSON manifest returns tokenized file URLs");
        auto rNfc = LocalHttpGet(st.port, "/drop?code=135790");
        Check(rNfc.status == 302 && rNfc.headers.find("Location: " + dropPath) != std::string::npos,
              L"NFC URL redirects cleanly to drop page");
        for (int tries = 0; tries < 5; ++tries) {
            auto badPin = LocalHttpGet(st.port, "/drop/json?code=000000");
            Check(badPin.status == 403, L"wrong Shortcut PIN rejected");
        }
        Check(drop.GetStatus().pinLocked, L"5 wrong PINs lock Shortcut/NFC PIN");
        auto lockedEvenRight = LocalHttpGet(st.port, "/drop/json?code=135790");
        Check(lockedEvenRight.status == 403, L"locked PIN rejects even the right code until regenerated");
        drop.RegeneratePin();
        Check(!drop.GetStatus().pinLocked, L"RegeneratePin clears PIN lockout");
        drop.Stop();
    }

    // 5. Native LocalSend v2.1 end-to-end over loopback HTTPS with strict certificate pinning.
    MockLocalSendReceiver mock;
    if (!Ready(mock.Start(web::RandomHex(4).empty() ? L"0001" : FromUtf8(web::RandomHex(4))),
               L"loopback HTTPS mock LocalSend receiver")) return;

    sendphone::LocalSendClient client;
    std::atomic<bool> cancel{false};

    // 5a. ProbePeer over HTTPS verifies exact cert fingerprint match.
    sendphone::Peer probed;
    std::string probeErr;
    Check(client.ProbePeer("127.0.0.1", mock.port, true, probed, probeErr, &cancel),
          L"ProbePeer discovers HTTPS LocalSend peer on loopback");
    Check(probed.alias == "Test iPhone" && probed.pinnedVerified && probed.fingerprint == mock.fingerprint,
          L"ProbePeer pins and verifies TLS certificate fingerprint");

    // 5b. ProbePeer blocks spoofed fingerprint (MITM).
    {
        std::lock_guard lock(mock.mutex);
        mock.spoofInfoFingerprint = std::string(64, 'a');
    }
    sendphone::Peer spoofed;
    Check(!client.ProbePeer("127.0.0.1", mock.port, true, spoofed, probeErr, &cancel) &&
          probeErr.find("Security check failed") != std::string::npos,
          L"ProbePeer rejects mismatched certificate fingerprint");
    {
        std::lock_guard lock(mock.mutex);
        mock.spoofInfoFingerprint.clear();
    }

    // 5c. Full parallel 4-file HTTPS transfer with SHA-256 verification.
    std::atomic<bool> sawProgress{false};
    auto res = client.SendToPeer(probed, batch, "", cancel, [&](const sendphone::SendProgress& p) {
        if (p.phase == sendphone::SendProgress::Phase::Uploading) sawProgress = true;
    });
    Check(res.ok && res.filesSent == 4 && res.bytesSent == data1.size() + data2.size() + data3.size() + data4.size(),
          L"LocalSend HTTPS parallel transfer sends all 4 files with exact byte count");
    Check(sawProgress.load(), L"LocalSend reports live upload progress");
    {
        std::lock_guard lock(mock.mutex);
        Check(mock.uploaded["f0"] == data1 && mock.uploaded["f1"] == data2 &&
              mock.uploaded["f2"] == data3 && mock.uploaded["f3"] == data4,
              L"receiver got byte-identical contents for all 4 parallel uploads");
        Check(mock.lastPrepareBody.find("\"sha256\":\"") != std::string::npos,
              L"prepare-upload includes per-file SHA-256 hashes");
    }

    // 5d. MITM certificate mismatch on SendToPeer aborts BEFORE sending prepare-upload.
    int prepBefore = 0;
    { std::lock_guard lock(mock.mutex); prepBefore = mock.prepareCount; }
    sendphone::Peer mitmPeer = probed;
    mitmPeer.fingerprint[0] = (mitmPeer.fingerprint[0] == 'a') ? 'b' : 'a';
    auto mitmRes = client.SendToPeer(mitmPeer, batch, "", cancel, nullptr);
    int prepAfter = 0;
    { std::lock_guard lock(mock.mutex); prepAfter = mock.prepareCount; }
    Check(!mitmRes.ok && mitmRes.error.find("Security check failed") != std::string::npos && prepAfter == prepBefore,
          L"MITM certificate mismatch aborts before sending any HTTP request");

    // 5e. PIN challenge (401) and successful retry with correct PIN.
    { std::lock_guard lock(mock.mutex); mock.requiredPin = "246810"; mock.uploaded.clear(); }
    auto pinNeed = client.SendToPeer(probed, {batch[0]}, "", cancel, nullptr);
    Check(!pinNeed.ok && pinNeed.needsPin, L"401 triggers needsPin");
    auto pinOk = client.SendToPeer(probed, {batch[0]}, "246810", cancel, nullptr);
    Check(pinOk.ok && pinOk.filesSent == 1, L"retry with valid PIN succeeds");

    // 5f. Receiver decline (403) and busy (409).
    { std::lock_guard lock(mock.mutex); mock.requiredPin.clear(); mock.forcePrepareStatus = 403; }
    auto declined = client.SendToPeer(probed, {batch[0]}, "", cancel, nullptr);
    Check(!declined.ok && declined.error.find("declined") != std::string::npos, L"403 reports decline cleanly");
    { std::lock_guard lock(mock.mutex); mock.forcePrepareStatus = 409; }
    auto busy = client.SendToPeer(probed, {batch[0]}, "", cancel, nullptr);
    Check(!busy.ok && busy.error.find("busy") != std::string::npos, L"409 reports busy cleanly");

    // 5g. Public IP blocked immediately on SendToPeer and ProbePeer.
    sendphone::Peer pubPeer = probed;
    pubPeer.ip = "8.8.8.8";
    auto pubRes = client.SendToPeer(pubPeer, {batch[0]}, "", cancel, nullptr);
    Check(!pubRes.ok && pubRes.error.find("local network") != std::string::npos,
          L"SendToPeer refuses public IP destinations");
    Check(!client.ProbePeer("8.8.8.8", 53317, true, spoofed, probeErr, &cancel),
          L"ProbePeer refuses public IP destinations");

    mock.Stop();
}
