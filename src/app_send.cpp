// Send to phone (app_tools.h): one lightweight modeless window offering both Quick Drop QR
// (zero apps on iPhone, plus optional Apple Shortcut / NFC endpoints) and a native, certificate-
// pinned LocalSend v2.1 sender. All sockets and transfers run on worker threads and stop cleanly
// when the window closes.
#include "app.h"
#include "qr.h"
#include "send_phone.h"

#include <cmath>
#include <cstdio>

namespace app {
namespace {

constexpr wchar_t kSendClass[] = L"CordinalSendPhone";
constexpr wchar_t kQrClass[] = L"CordinalSendQr";

enum : int {
    kIdCopyLink = 101,
    kIdShortcut = 102,
    kIdNewPin = 103,
    kIdCopyShortcut = 104,
    kIdCopyNfc = 105,
    kIdPeers = 110,
    kIdRefresh = 111,
    kIdManualIp = 112,
    kIdFindIp = 113,
    kIdPin = 114,
    kIdSend = 115,
};

// WM_APP_SEND wParam tags.
constexpr WPARAM kMsgRefresh = 0;
constexpr WPARAM kMsgProgress = 1;
constexpr WPARAM kMsgSendDone = 2;
constexpr WPARAM kMsgProbeDone = 3;

struct ProbeOutcome {
    uint64_t gen = 0;
    bool ok = false;
    sendphone::Peer peer;
    std::string error;
};

struct SendOutcome {
    uint64_t gen = 0;
    std::string peerAlias;
    sendphone::SendResult result;
};

struct ProgressUpdate {
    uint64_t gen = 0;
    sendphone::SendProgress progress;
};

struct SendWindow {
    HWND hwnd = nullptr;
    HWND summary = nullptr;
    HWND qrBox = nullptr, dropStatus = nullptr, copyLink = nullptr;
    HWND shortcutCheck = nullptr, pinLabel = nullptr, newPin = nullptr, copyShortcut = nullptr, copyNfc = nullptr;
    HWND peers = nullptr, refresh = nullptr, manualIp = nullptr, findIp = nullptr;
    HWND pinPrompt = nullptr, pinEdit = nullptr, sendBtn = nullptr, sendStatus = nullptr;
    HWND notice = nullptr;

    std::vector<sendphone::Item> items;
    size_t skippedSubtracks = 0, skippedMissing = 0, nonIosCount = 0;
    uint64_t totalBytes = 0;

    std::unique_ptr<sendphone::QuickDropServer> drop;
    std::unique_ptr<sendphone::LocalSendClient> localSend;
    std::vector<sendphone::Peer> peerList;
    std::string qrText;
    qr::Code qrCode;
    std::wstring noticeText;
    std::wstring transferText;

    std::thread sendThread;
    std::thread probeThread;
    std::atomic<bool> cancelSend{false};
    std::atomic<bool> cancelProbe{false};
    bool sending = false;
    bool probing = false;
    uint64_t generation = 0;
} sw;

std::wstring FormatBytes(uint64_t bytes) {
    wchar_t buf[32];
    if (bytes >= 1000000000ull) swprintf_s(buf, L"%.2f GB", bytes / 1e9);
    else if (bytes >= 1000000ull) swprintf_s(buf, L"%.1f MB", bytes / 1e6);
    else swprintf_s(buf, L"%.0f KB", std::max(1.0, bytes / 1e3));
    return buf;
}

std::wstring FormatSpeed(uint64_t bytesPerSec) {
    wchar_t buf[32];
    if (bytesPerSec >= 1000000ull) swprintf_s(buf, L"%.1f MB/s", bytesPerSec / 1e6);
    else swprintf_s(buf, L"%.0f KB/s", std::max(1.0, bytesPerSec / 1e3));
    return buf;
}

void CopyToClipboard(HWND owner, const std::wstring& value) {
    if (value.empty()) return;
    SIZE_T bytes = (value.size() + 1) * sizeof(wchar_t);
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!mem) return;
    void* dst = GlobalLock(mem);
    if (!dst) { GlobalFree(mem); return; }
    memcpy(dst, value.c_str(), bytes);
    GlobalUnlock(mem);
    if (!OpenClipboard(owner)) { GlobalFree(mem); return; }
    if (!EmptyClipboard() || !SetClipboardData(CF_UNICODETEXT, mem)) GlobalFree(mem);
    CloseClipboard();
}

HWND MakeCtrl(HWND parent, const wchar_t* cls, const wchar_t* text, DWORD style,
              int id, int x, int y, int w, int h) {
    HWND child = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style,
        S(x), S(y), S(w), S(h), parent, (HMENU)(INT_PTR)id, g.inst, nullptr);
    SendMessageW(child, WM_SETFONT, (WPARAM)g.font, TRUE);
    ApplyControlTheme(child, g.dark);
    return child;
}

void DrawQr(HDC dc, RECT r) {
    const Palette& p = P();
    FillSolid(dc, r, SurfaceColor());
    const qr::Code& code = sw.qrCode;
    if (!code.size) return;
    int modules = code.size + 8;
    int unit = std::max(1, (int)std::min(r.right - r.left, r.bottom - r.top) / modules);
    int side = unit * modules;
    int left = r.left + (r.right - r.left - side) / 2;
    int top = r.top + (r.bottom - r.top - side) / 2;
    // Always dark modules on a light field from the active palette so every theme scans cleanly.
    FillSolid(dc, {left, top, left + side, top + side}, Ref(p.dark ? p.text : p.bg));
    SetDCBrushColor(dc, Ref(p.dark ? p.bg : p.text));
    for (int y = 0; y < code.size; ++y)
        for (int x = 0; x < code.size; ++x)
            if (code.Dark(x, y)) {
                RECT m{left + (x + 4) * unit, top + (y + 4) * unit, left + (x + 5) * unit, top + (y + 5) * unit};
                FillRect(dc, &m, (HBRUSH)GetStockObject(DC_BRUSH));
            }
}

LRESULT CALLBACK QrProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_PAINT) { DoubleBufferedPaint(h, DrawQr); return 0; }
    if (msg == WM_ERASEBKGND) return 1;
    return DefWindowProcW(h, msg, wp, lp);
}

void JoinProbe() {
    sw.cancelProbe = true;
    if (sw.probeThread.joinable()) sw.probeThread.join();
    sw.probing = false;
    sw.cancelProbe = false;
}

void JoinSend() {
    sw.cancelSend = true;
    if (sw.sendThread.joinable()) sw.sendThread.join();
    sw.sending = false;
    sw.cancelSend = false;
}

std::wstring PeerRowText(const sendphone::Peer& p) {
    std::wstring row = FromUtf8(p.alias);
    if (!p.deviceModel.empty()) row += L" (" + FromUtf8(p.deviceModel) + L")";
    row += L"  \x2022  " + FromUtf8(p.ip);
    if (p.protocol == "https") {
        std::string fp = sendphone::ShortFingerprint(p.fingerprint);
        row += L"  \x2022  HTTPS";
        if (!fp.empty()) row += L" [" + FromUtf8(fp) + L"]";
        if (p.pinnedVerified) row += L" \x2713";
    } else {
        row += L"  \x2022  HTTP (unencrypted)";
    }
    return row;
}

void RefreshUi() {
    if (!sw.hwnd) return;
    // Summary bar
    std::wstring sum = std::to_wstring(sw.items.size()) + (sw.items.size() == 1 ? L" song" : L" songs") +
        L"  \x2022  " + FormatBytes(sw.totalBytes);
    if (sw.skippedSubtracks) sum += L"  \x2022  " + std::to_wstring(sw.skippedSubtracks) + L" subtracks skipped";
    if (sw.skippedMissing) sum += L"  \x2022  " + std::to_wstring(sw.skippedMissing) + L" missing";
    if (sw.nonIosCount) sum += L"  \x2022  " + std::to_wstring(sw.nonIosCount) + L" need VLC/foobar on iOS";
    SetWindowTextW(sw.summary, sum.c_str());

    // Quick Drop QR pane
    sendphone::DropStatus ds = sw.drop ? sw.drop->GetStatus() : sendphone::DropStatus{};
    if (ds.qrUrl != sw.qrText) {
        sw.qrText = ds.qrUrl;
        sw.qrCode = ds.qrUrl.empty() ? qr::Code{} : qr::Encode(ds.qrUrl);
        InvalidateRect(sw.qrBox, nullptr, FALSE);
    }
    std::wstring dText;
    if (!ds.error.empty()) dText = FromUtf8(ds.error);
    else if (ds.expired) dText = L"Drop link expired after 15 minutes idle. Reopen Send to phone to start a fresh link.";
    else if (!ds.running) dText = L"Quick Drop stopped.";
    else {
        dText = L"Ready on local Wi-Fi (port " + std::to_wstring(ds.port) + L"). Scan with your iPhone camera.";
        if (ds.activeTransfers) dText += L"\nTransferring now...";
        else if (ds.downloads) {
            dText += L"\nDownloaded " + std::to_wstring(ds.downloads) + (ds.downloads == 1 ? L" time (" : L" times (") +
                     FormatBytes(ds.bytesSent) + L")";
            if (!ds.lastClientIp.empty()) dText += L" from " + FromUtf8(ds.lastClientIp);
            dText += L".";
        }
    }
    SetWindowTextW(sw.dropStatus, dText.c_str());
    EnableWindow(sw.copyLink, !ds.qrUrl.empty());

    SendMessageW(sw.shortcutCheck, BM_SETCHECK, ds.shortcutEnabled ? BST_CHECKED : BST_UNCHECKED, 0);
    std::wstring pinInfo;
    if (!ds.shortcutEnabled) {
        pinInfo = L"Off. Turn on to grab songs via Apple Shortcuts or a desk NFC tag (PIN-protected, LAN-only).";
    } else if (ds.pinLocked) {
        pinInfo = L"PIN locked after 5 wrong tries. Choose New PIN to unlock.";
    } else {
        pinInfo = L"PIN: " + FromUtf8(ds.pin) + L"  (local Wi-Fi only)";
    }
    SetWindowTextW(sw.pinLabel, pinInfo.c_str());
    EnableWindow(sw.newPin, ds.running && ds.shortcutEnabled);
    EnableWindow(sw.copyShortcut, ds.running && ds.shortcutEnabled && !ds.shortcutUrl.empty());
    EnableWindow(sw.copyNfc, ds.running && ds.shortcutEnabled && !ds.nfcUrl.empty());

    // LocalSend peers list (preserve selection by fingerprint/IP across refreshes)
    std::string selectedKey;
    LRESULT cur = SendMessageW(sw.peers, LB_GETCURSEL, 0, 0);
    if (cur >= 0 && (size_t)cur < sw.peerList.size())
        selectedKey = sw.peerList[(size_t)cur].fingerprint + "|" + sw.peerList[(size_t)cur].ip;

    auto latest = sw.localSend ? sw.localSend->GetPeers() : std::vector<sendphone::Peer>{};
    bool listChanged = latest.size() != sw.peerList.size();
    if (!listChanged) {
        for (size_t i = 0; i < latest.size(); ++i) {
            if (latest[i].alias != sw.peerList[i].alias || latest[i].ip != sw.peerList[i].ip ||
                latest[i].port != sw.peerList[i].port || latest[i].fingerprint != sw.peerList[i].fingerprint ||
                latest[i].pinnedVerified != sw.peerList[i].pinnedVerified || latest[i].protocol != sw.peerList[i].protocol) {
                listChanged = true;
                break;
            }
        }
    }
    if (listChanged) {
        sw.peerList = std::move(latest);
        SendMessageW(sw.peers, LB_RESETCONTENT, 0, 0);
        int restore = -1;
        for (size_t i = 0; i < sw.peerList.size(); ++i) {
            std::wstring row = PeerRowText(sw.peerList[i]);
            SendMessageW(sw.peers, LB_ADDSTRING, 0, (LPARAM)row.c_str());
            if ((sw.peerList[i].fingerprint + "|" + sw.peerList[i].ip) == selectedKey) restore = (int)i;
        }
        if (restore < 0 && !sw.peerList.empty()) restore = 0;
        if (restore >= 0) SendMessageW(sw.peers, LB_SETCURSEL, (WPARAM)restore, 0);
    }

    bool hasPeer = SendMessageW(sw.peers, LB_GETCURSEL, 0, 0) >= 0 && !sw.peerList.empty();
    SetWindowTextW(sw.sendBtn, sw.sending ? L"Cancel send" : L"Send to device");
    EnableWindow(sw.sendBtn, sw.sending || (hasPeer && !sw.items.empty()));
    EnableWindow(sw.findIp, !sw.probing && !sw.sending);
    EnableWindow(sw.refresh, !sw.sending);

    std::wstring sText = sw.transferText;
    if (sText.empty()) {
        if (sw.peerList.empty()) sText = L"Open LocalSend on your iPhone (same Wi-Fi), or enter its LAN IP above.";
        else sText = L"Pick a device and choose Send to device. HTTPS fingerprints and SHA-256 checksums are verified automatically.";
    }
    SetWindowTextW(sw.sendStatus, sText.c_str());
    SetWindowTextW(sw.notice, sw.noticeText.c_str());
}

void StartSendSelected() {
    if (sw.sending) {
        sw.cancelSend = true;
        sw.transferText = L"Cancelling transfer...";
        RefreshUi();
        return;
    }
    LRESULT cur = SendMessageW(sw.peers, LB_GETCURSEL, 0, 0);
    if (cur < 0 || (size_t)cur >= sw.peerList.size() || sw.items.empty()) return;
    JoinSend();
    sendphone::Peer target = sw.peerList[(size_t)cur];
    std::vector<sendphone::Item> batch = sw.items;
    std::string pin = ToUtf8(WindowText(sw.pinEdit));
    // Trim whitespace on PIN.
    while (!pin.empty() && (pin.back() == ' ' || pin.back() == '\t')) pin.pop_back();
    while (!pin.empty() && (pin.front() == ' ' || pin.front() == '\t')) pin.erase(0, 1);

    sw.sending = true;
    sw.cancelSend = false;
    sw.noticeText.clear();
    sw.transferText = L"Verifying files (SHA-256)...";
    uint64_t gen = sw.generation;
    HWND notify = g.hwnd;
    RefreshUi();
    ShowMessage(L"Sending to " + FromUtf8(target.alias) + L"...");

    sw.sendThread = std::thread([target, batch = std::move(batch), pin = std::move(pin), gen, notify] {
        auto res = sw.localSend->SendToPeer(target, batch, pin, sw.cancelSend,
            [gen, notify](const sendphone::SendProgress& p) {
                auto* upd = new ProgressUpdate{gen, p};
                if (!PostMessageW(notify, WM_APP_SEND, kMsgProgress, (LPARAM)upd)) delete upd;
            });
        auto* out = new SendOutcome{gen, target.alias, std::move(res)};
        if (!PostMessageW(notify, WM_APP_SEND, kMsgSendDone, (LPARAM)out)) delete out;
    });
}

void StartManualProbe() {
    if (sw.probing || sw.sending) return;
    std::string raw = ToUtf8(WindowText(sw.manualIp));
    while (!raw.empty() && (raw.back() == ' ' || raw.back() == '\t')) raw.pop_back();
    while (!raw.empty() && (raw.front() == ' ' || raw.front() == '\t')) raw.erase(0, 1);
    if (raw.empty()) {
        sw.noticeText = L"Enter your iPhone's local IP address (for example 192.168.1.42).";
        RefreshUi();
        return;
    }
    uint16_t port = 53317;
    std::string ip = raw;
    size_t colon = raw.rfind(':');
    if (colon != raw.npos && raw.find(':') == colon) {
        unsigned long p = strtoul(raw.c_str() + colon + 1, nullptr, 10);
        if (p >= 1 && p <= 65535) port = (uint16_t)p;
        ip = raw.substr(0, colon);
    }
    if (!sendphone::IsPrivateLanIp(ip)) {
        sw.noticeText = L"Blocked: only local Wi-Fi (LAN) IP addresses are allowed.";
        RefreshUi();
        return;
    }
    JoinProbe();
    sw.probing = true;
    sw.cancelProbe = false;
    sw.noticeText = L"Checking " + FromUtf8(ip) + L":" + std::to_wstring(port) + L"...";
    uint64_t gen = sw.generation;
    HWND notify = g.hwnd;
    RefreshUi();

    sw.probeThread = std::thread([ip, port, gen, notify] {
        auto* out = new ProbeOutcome{gen, false, {}, {}};
        std::string errHttps, errHttp;
        // Prefer HTTPS with strict certificate pinning; only fall back to HTTP if device has TLS off.
        out->ok = sw.localSend->ProbePeer(ip, port, true, out->peer, errHttps, &sw.cancelProbe);
        if (!out->ok && !sw.cancelProbe && errHttps.find("Security check failed") == std::string::npos) {
            out->ok = sw.localSend->ProbePeer(ip, port, false, out->peer, errHttp, &sw.cancelProbe);
            out->error = out->ok ? "" : errHttps;
        } else if (!out->ok) {
            out->error = errHttps;
        }
        if (!PostMessageW(notify, WM_APP_SEND, kMsgProbeDone, (LPARAM)out)) delete out;
    });
}

LRESULT CALLBACK SendProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE: {
            sw.hwnd = h;
            sw.summary = MakeCtrl(h, L"STATIC", L"", 0, 0, 14, 12, 732, 22);

            // Left pane: Quick Drop QR + Apple Shortcut / NFC
            MakeCtrl(h, L"STATIC", L"Quick Drop (iPhone camera \x2014 no app needed)", 0, 0, 14, 40, 310, 20);
            RegisterAppClass(kQrClass, QrProc, 0, false);
            sw.qrBox = CreateWindowExW(0, kQrClass, L"Quick Drop QR code", WS_CHILD | WS_VISIBLE,
                S(14), S(64), S(210), S(210), h, nullptr, g.inst, nullptr);
            sw.copyLink = MakeCtrl(h, L"BUTTON", L"Copy drop link", WS_TABSTOP, kIdCopyLink, 234, 64, 114, 28);
            sw.dropStatus = MakeCtrl(h, L"STATIC", L"", 0, 0, 234, 100, 118, 174);

            sw.shortcutCheck = MakeCtrl(h, L"BUTTON", L"Allow Apple Shortcut / NFC link",
                WS_TABSTOP | BS_AUTOCHECKBOX, kIdShortcut, 14, 286, 250, 24);
            sw.newPin = MakeCtrl(h, L"BUTTON", L"New PIN", WS_TABSTOP, kIdNewPin, 272, 284, 76, 26);
            sw.pinLabel = MakeCtrl(h, L"STATIC", L"", 0, 0, 14, 316, 338, 42);
            sw.copyShortcut = MakeCtrl(h, L"BUTTON", L"Copy Shortcut JSON URL", WS_TABSTOP, kIdCopyShortcut, 14, 364, 166, 28);
            sw.copyNfc = MakeCtrl(h, L"BUTTON", L"Copy NFC tag URL", WS_TABSTOP, kIdCopyNfc, 188, 364, 164, 28);

            // Right pane: Native LocalSend v2.1
            MakeCtrl(h, L"STATIC", L"Native LocalSend (direct to iPhone, SHA-256 + TLS pinned)", 0, 0, 372, 40, 374, 20);
            sw.peers = MakeCtrl(h, L"LISTBOX", L"", WS_TABSTOP | WS_BORDER | LBS_NOTIFY | WS_VSCROLL,
                kIdPeers, 372, 64, 374, 150);
            sw.refresh = MakeCtrl(h, L"BUTTON", L"Refresh", WS_TABSTOP, kIdRefresh, 372, 222, 84, 26);
            MakeCtrl(h, L"STATIC", L"LAN IP:", 0, 0, 466, 226, 48, 20);
            sw.manualIp = MakeCtrl(h, L"EDIT", L"", WS_TABSTOP | WS_BORDER | ES_AUTOHSCROLL,
                kIdManualIp, 516, 222, 142, 25);
            SendMessageW(sw.manualIp, EM_LIMITTEXT, 48, 0);
            sw.findIp = MakeCtrl(h, L"BUTTON", L"Find", WS_TABSTOP, kIdFindIp, 666, 222, 80, 26);

            sw.pinPrompt = MakeCtrl(h, L"STATIC", L"Device PIN (if set):", 0, 0, 372, 260, 118, 20);
            sw.pinEdit = MakeCtrl(h, L"EDIT", L"", WS_TABSTOP | WS_BORDER | ES_AUTOHSCROLL,
                kIdPin, 494, 256, 112, 25);
            SendMessageW(sw.pinEdit, EM_LIMITTEXT, 24, 0);
            sw.sendBtn = MakeCtrl(h, L"BUTTON", L"Send to device", WS_TABSTOP | BS_DEFPUSHBUTTON,
                kIdSend, 614, 255, 132, 28);
            sw.sendStatus = MakeCtrl(h, L"STATIC", L"", 0, 0, 372, 294, 374, 100);

            // Bottom bar
            sw.notice = MakeCtrl(h, L"STATIC", L"", 0, 0, 14, 412, 628, 42);
            MakeCtrl(h, L"BUTTON", L"Close", WS_TABSTOP, IDCANCEL, 654, 418, 92, 28);

            ApplyWindowTheme(h, P());
            SetTimer(h, 1, 1000, nullptr);
            RefreshUi();
            return 0;
        }
        case WM_TIMER:
            RefreshUi();
            return 0;
        case WM_COMMAND: {
            int id = LOWORD(wp), code = HIWORD(wp);
            if (id == kIdPeers && code == LBN_DBLCLK) { StartSendSelected(); return 0; }
            if (id == kIdPeers && code == LBN_SELCHANGE) { RefreshUi(); return 0; }
            if (code != BN_CLICKED && id != IDCANCEL && id != IDOK) return 0;
            switch (id) {
                case kIdCopyLink: {
                    if (!sw.drop) break;
                    auto ds = sw.drop->GetStatus();
                    CopyToClipboard(h, FromUtf8(ds.qrUrl));
                    sw.noticeText = L"Copied Quick Drop link. Anyone on this Wi-Fi with the link can download these songs until you close this window.";
                    break;
                }
                case kIdShortcut: {
                    if (!sw.drop) break;
                    bool on = SendMessageW(sw.shortcutCheck, BM_GETCHECK, 0, 0) == BST_CHECKED;
                    IniWrite(L"SendPhone", L"Shortcut", on ? L"1" : L"0");
                    sw.drop->SetShortcutEnabled(on);
                    sw.noticeText = on ? L"Apple Shortcut / NFC endpoint enabled on this Wi-Fi (PIN-protected)."
                                       : L"Apple Shortcut / NFC endpoint turned off.";
                    break;
                }
                case kIdNewPin:
                    if (sw.drop) sw.drop->RegeneratePin();
                    sw.noticeText = L"Generated a fresh 6-digit PIN.";
                    break;
                case kIdCopyShortcut: {
                    if (!sw.drop) break;
                    auto ds = sw.drop->GetStatus();
                    CopyToClipboard(h, FromUtf8(ds.shortcutUrl));
                    sw.noticeText = L"Copied Shortcut JSON URL. In Apple Shortcuts: Get Contents of URL -> Get Dictionary Value (files) -> Repeat -> Get Contents of URL (url) -> Save File.";
                    break;
                }
                case kIdCopyNfc: {
                    if (!sw.drop) break;
                    auto ds = sw.drop->GetStatus();
                    CopyToClipboard(h, FromUtf8(ds.nfcUrl));
                    sw.noticeText = L"Copied NFC URL. Write this to a desk NFC sticker to open Quick Drop in one tap.";
                    break;
                }
                case kIdRefresh:
                    if (sw.localSend) sw.localSend->RefreshDiscovery();
                    sw.noticeText = L"Scanning your Wi-Fi for LocalSend devices...";
                    break;
                case kIdFindIp:
                    StartManualProbe();
                    return 0;
                case kIdSend:
                case IDOK:
                    StartSendSelected();
                    return 0;
                case IDCANCEL:
                    if (sw.sending) {
                        sw.cancelSend = true;
                        sw.transferText = L"Cancelling transfer...";
                        RefreshUi();
                        return 0;
                    }
                    DestroyWindow(h);
                    return 0;
                default:
                    return 0;
            }
            RefreshUi();
            return 0;
        }
        case WM_ERASEBKGND: {
            RECT rc; GetClientRect(h, &rc);
            FillRect((HDC)wp, &rc, g.surfaceBrush);
            return 1;
        }
        case WM_CTLCOLORSTATIC: return SurfaceControlColor((HDC)wp, TextColor());
        case WM_CTLCOLORLISTBOX:
        case WM_CTLCOLOREDIT: return FieldControlColor((HDC)wp);
        case WM_CLOSE:
            DestroyWindow(h);
            return 0;
        case WM_NCDESTROY:
            KillTimer(h, 1);
            ++sw.generation;
            JoinProbe();
            JoinSend();
            sw.drop.reset();
            sw.localSend.reset();
            sw.hwnd = nullptr;
            sw.qrText.clear();
            sw.qrCode = {};
            sw.items.clear();
            sw.peerList.clear();
            return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

std::vector<sendphone::Item> CaptureSelection(const std::vector<TrackId>& ids) {
    std::vector<sendphone::Item> raw;
    raw.reserve(ids.size());
    for (TrackId id : ids) {
        if (!g_lib.Contains(id)) continue;
        const Track& t = g_lib[id];
        sendphone::Item item;
        item.path = g_lib.Path(id);
        item.title = ToUtf8(g_lib.Str(t.title));
        item.artist = ToUtf8(g_lib.Str(t.artist));
        item.album = ToUtf8(g_lib.Str(t.album));
        raw.push_back(std::move(item));
    }
    return raw;
}

}  // namespace

bool SendToPhoneBusy() { return sw.sending; }
bool SendToPhoneDialogMessage(MSG* msg) { return sw.hwnd && IsDialogMessageW(sw.hwnd, msg); }

void ShowSendToPhone(const std::vector<TrackId>& ids) {
    if (ids.empty()) {
        ShowMessage(L"Select one or more songs to send to your phone.");
        return;
    }
    std::vector<sendphone::Item> raw = CaptureSelection(ids);
    std::vector<sendphone::Item> batch;
    size_t skippedSub = 0, skippedMiss = 0;
    sendphone::PrepareBatch(raw, batch, skippedSub, skippedMiss);
    if (batch.empty()) {
        std::wstring msg = skippedSub
            ? L"The selected songs are subtracks inside larger files and can't be sent directly."
            : L"None of the selected songs could be opened on disk.";
        ShowMessage(msg);
        return;
    }

    // Close any previous Send window cleanly before opening for the new selection.
    if (sw.hwnd) DestroyWindow(sw.hwnd);
    ++sw.generation;

    sw.items = std::move(batch);
    sw.skippedSubtracks = skippedSub;
    sw.skippedMissing = skippedMiss;
    sw.totalBytes = 0;
    sw.nonIosCount = 0;
    for (const auto& it : sw.items) {
        sw.totalBytes += it.size;
        if (!it.iosFriendly) ++sw.nonIosCount;
    }
    sw.noticeText.clear();
    sw.transferText.clear();

    HWND notify = g.hwnd;
    sendphone::DropConfig cfg;
    int savedPort = IniInt(L"SendPhone", L"Port", 8788);
    cfg.port = (savedPort >= 1024 && savedPort <= 65535) ? (uint16_t)savedPort : 8788;
    cfg.shortcutEnabled = IniInt(L"SendPhone", L"Shortcut", 0) == 1;
    cfg.notify = [notify] { PostMessageW(notify, WM_APP_SEND, kMsgRefresh, 0); };
    sw.drop = std::make_unique<sendphone::QuickDropServer>();
    sw.localSend = std::make_unique<sendphone::LocalSendClient>();
    sw.drop->Start(sw.items, cfg);
    sw.localSend->StartDiscovery([notify] { PostMessageW(notify, WM_APP_SEND, kMsgRefresh, 0); });

    RegisterAppClass(kSendClass, SendProc);
    RECT r{0, 0, S(760), S(466)};
    AdjustWindowRectExForDpi(&r, WS_CAPTION | WS_SYSMENU, FALSE, WS_EX_DLGMODALFRAME, g.dpi);
    RECT owner{};
    GetWindowRect(g.hwnd, &owner);
    HWND h = CreateWindowExW(WS_EX_DLGMODALFRAME | WS_EX_CONTROLPARENT, kSendClass, L"Send to phone",
        WS_CAPTION | WS_SYSMENU, owner.left + S(36), owner.top + S(44),
        r.right - r.left, r.bottom - r.top, g.hwnd, nullptr, g.inst, nullptr);
    ShowWindow(h, SW_SHOW);
    SetFocus(sw.peers);
}

bool SendToPhoneCommand(int id) {
    switch (id) {
        case IDM_SEND_PHONE: {
            std::vector<TrackId> sel = SelectedTracks();
            if (sel.empty()) sel = Active().items;
            ShowSendToPhone(sel);
            return true;
        }
        case IDM_SEND_PHONE_PL:
            ShowSendToPhone(Active().items);
            return true;
        case IDM_SEND_PHONE_CANCEL:
            if (sw.sending) {
                sw.cancelSend = true;
                sw.transferText = L"Cancelling transfer...";
                RefreshUi();
            }
            return true;
        default:
            return false;
    }
}

void OnSendToPhoneMessage(WPARAM wp, LPARAM lp) {
    if (wp == kMsgRefresh) {
        RefreshUi();
        return;
    }
    if (wp == kMsgProgress) {
        std::unique_ptr<ProgressUpdate> upd((ProgressUpdate*)lp);
        if (!upd || upd->gen != sw.generation) return;
        const auto& p = upd->progress;
        switch (p.phase) {
            case sendphone::SendProgress::Phase::Hashing:
                sw.transferText = L"Verifying SHA-256 (" + std::to_wstring(p.filesDone + 1) + L"/" +
                    std::to_wstring(p.filesTotal) + L"): " + FromUtf8(p.currentFile);
                break;
            case sendphone::SendProgress::Phase::WaitingAccept:
                sw.transferText = L"Waiting for you to tap Accept on your phone...";
                break;
            case sendphone::SendProgress::Phase::Uploading:
                sw.transferText = L"Sending " + std::to_wstring(p.filesDone) + L"/" + std::to_wstring(p.filesTotal) +
                    L" (" + FormatBytes(p.bytesSent) + L" / " + FormatBytes(p.totalBytes) + L"  \x2022  " +
                    FormatSpeed(p.bytesPerSec) + L")...";
                break;
            case sendphone::SendProgress::Phase::Cancelling:
                sw.transferText = L"Cancelling on phone...";
                break;
            case sendphone::SendProgress::Phase::Done:
                break;
        }
        RefreshUi();
        return;
    }
    if (wp == kMsgSendDone) {
        std::unique_ptr<SendOutcome> out((SendOutcome*)lp);
        if (sw.sendThread.joinable()) sw.sendThread.join();
        sw.sending = false;
        if (!out || out->gen != sw.generation) return;
        const auto& r = out->result;
        if (r.ok) {
            wchar_t sec[32];
            swprintf_s(sec, L"%.1f s", std::max(0.1, r.elapsedMs / 1000.0));
            sw.transferText = L"Sent " + std::to_wstring(r.filesSent) + (r.filesSent == 1 ? L" song (" : L" songs (") +
                FormatBytes(r.bytesSent) + L") to " + FromUtf8(out->peerAlias) + L" in " + sec +
                L" \x2014 SHA-256 verified.";
            ShowMessage(sw.transferText);
        } else {
            sw.transferText = FromUtf8(r.error);
            if (r.needsPin && sw.pinEdit) SetFocus(sw.pinEdit);
            ShowMessage(sw.transferText);
        }
        RefreshUi();
        return;
    }
    if (wp == kMsgProbeDone) {
        std::unique_ptr<ProbeOutcome> out((ProbeOutcome*)lp);
        if (sw.probeThread.joinable()) sw.probeThread.join();
        sw.probing = false;
        if (!out || out->gen != sw.generation) return;
        if (out->ok) {
            sw.noticeText = L"Found " + FromUtf8(out->peer.alias) + L" (" + FromUtf8(out->peer.ip) + L")" +
                (out->peer.pinnedVerified ? L" \x2014 TLS fingerprint verified." : L" (HTTP).");
        } else {
            sw.noticeText = FromUtf8(out->error.empty() ? "No LocalSend device answered at that address." : out->error);
        }
        RefreshUi();
        return;
    }
}

void StopSendToPhone() {
    if (sw.hwnd) DestroyWindow(sw.hwnd);
    else {
        ++sw.generation;
        JoinProbe();
        JoinSend();
        sw.drop.reset();
        sw.localSend.reset();
    }
    MSG m;
    while (g.hwnd && PeekMessageW(&m, g.hwnd, WM_APP_SEND, WM_APP_SEND, PM_REMOVE)) {
        if (m.wParam == kMsgProgress) delete (ProgressUpdate*)m.lParam;
        else if (m.wParam == kMsgSendDone) delete (SendOutcome*)m.lParam;
        else if (m.wParam == kMsgProbeDone) delete (ProbeOutcome*)m.lParam;
    }
}

}  // namespace app
