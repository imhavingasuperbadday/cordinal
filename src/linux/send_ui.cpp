// Library > Send to phone... on Linux (panels.h): Quick Drop QR (+ optional Apple Shortcut / NFC
// endpoints) and native certificate-pinned LocalSend v2.1 sender, matching Windows' app_send.cpp.
#include "panels_internal.h"
#include "qr.h"
#include "send_phone.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <thread>

namespace lx {
namespace {

using namespace panel;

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

struct SendPanel {
    std::vector<sendphone::Item> items;
    size_t skippedSubtracks = 0, skippedMissing = 0, nonIosCount = 0;
    uint64_t totalBytes = 0;

    sendphone::QuickDropServer drop;
    sendphone::LocalSendClient localSend;
    std::vector<sendphone::Peer> peers;
    int selectedPeer = -1;
    std::string qrText;
    qr::Code qrCode;
    std::string notice;
    std::string transferStatus;

    TextField ipField;
    TextField pinField;
    int focus = 0;  // 0 = none, 1 = ipField, 2 = pinField
    bool shortcutEnabled = false;

    Rect panelRect, qrRect, copyLinkBtn, shortcutCheck, newPinBtn, copyShortcutBtn, copyNfcBtn;
    Rect peerListRect, refreshBtn, findBtn, sendBtn, closeBtn;
    std::vector<Rect> peerRows;

    std::thread sendThread;
    std::thread probeThread;
    std::atomic<bool> cancelSend{false};
    std::atomic<bool> cancelProbe{false};
    bool sending = false;
    bool probing = false;
    uint64_t generation = 0;
} sp;

std::string FormatBytes(uint64_t bytes) {
    char buf[32];
    if (bytes >= 1000000000ull) snprintf(buf, sizeof(buf), "%.2f GB", bytes / 1e9);
    else if (bytes >= 1000000ull) snprintf(buf, sizeof(buf), "%.1f MB", bytes / 1e6);
    else snprintf(buf, sizeof(buf), "%.0f KB", std::max(1.0, bytes / 1e3));
    return buf;
}

std::string FormatSpeed(uint64_t bps) {
    char buf[32];
    if (bps >= 1000000ull) snprintf(buf, sizeof(buf), "%.1f MB/s", bps / 1e6);
    else snprintf(buf, sizeof(buf), "%.0f KB/s", std::max(1.0, bps / 1e3));
    return buf;
}

void JoinProbe() {
    sp.cancelProbe = true;
    if (sp.probeThread.joinable()) sp.probeThread.join();
    sp.probing = false;
    sp.cancelProbe = false;
}

void JoinSend() {
    sp.cancelSend = true;
    if (sp.sendThread.joinable()) sp.sendThread.join();
    sp.sending = false;
    sp.cancelSend = false;
}

void SyncPeers() {
    std::string key;
    if (sp.selectedPeer >= 0 && (size_t)sp.selectedPeer < sp.peers.size())
        key = sp.peers[(size_t)sp.selectedPeer].fingerprint + "|" + sp.peers[(size_t)sp.selectedPeer].ip;
    sp.peers = sp.localSend.GetPeers();
    sp.selectedPeer = -1;
    for (size_t i = 0; i < sp.peers.size(); ++i) {
        if ((sp.peers[i].fingerprint + "|" + sp.peers[i].ip) == key) { sp.selectedPeer = (int)i; break; }
    }
    if (sp.selectedPeer < 0 && !sp.peers.empty()) sp.selectedPeer = 0;
}

void DrawQrBox(const Rect& box, const Palette& p) {
    if (!sp.qrCode.size) return;
    float modules = (float)(sp.qrCode.size + 8);
    float unit = std::max(1.0f, std::floor(std::min(box.w, box.h) / modules));
    float side = unit * modules;
    float left = std::round(box.x + (box.w - side) / 2), top = std::round(box.y + (box.h - side) / 2);
    Fill({left, top, side, side}, p.dark ? p.text : p.bg);
    uint32_t dark = p.dark ? p.bg : p.text;
    for (int y = 0; y < sp.qrCode.size; ++y)
        for (int x = 0; x < sp.qrCode.size; ++x)
            if (sp.qrCode.Dark(x, y)) Fill({left + (x + 4) * unit, top + (y + 4) * unit, unit, unit}, dark);
}

void DrawBtn(const Rect& r, const char* label, bool enabled, bool primary, const Palette& p) {
    bool hot = enabled && r.In(g_mx, g_my);
    uint32_t bg = primary && enabled ? p.accent : (hot ? p.hover : p.surface2);
    uint32_t fg = primary && enabled ? TextOn(p.accent) : (enabled ? p.text : p.faint);
    Fill(r, bg);
    Frame(r, primary && enabled ? p.accent : p.border);
    DrawText(Font::Normal, label, r.x + S(6), TextY(r), fg, r.w - S(12), 1);
}

void StartSend() {
    if (sp.sending) {
        sp.cancelSend = true;
        sp.transferStatus = "Cancelling transfer...";
        g.redraw = true;
        return;
    }
    if (sp.selectedPeer < 0 || (size_t)sp.selectedPeer >= sp.peers.size() || sp.items.empty()) return;
    JoinSend();
    sendphone::Peer target = sp.peers[(size_t)sp.selectedPeer];
    std::vector<sendphone::Item> batch = sp.items;
    std::string pin = compat::Narrow(Trimmed(sp.pinField.text).c_str());
    sp.sending = true;
    sp.cancelSend = false;
    sp.notice.clear();
    sp.transferStatus = "Verifying files (SHA-256)...";
    uint64_t gen = sp.generation;
    g.redraw = true;

    sp.sendThread = std::thread([target, batch = std::move(batch), pin = std::move(pin), gen] {
        auto res = sp.localSend.SendToPeer(target, batch, pin, sp.cancelSend,
            [gen](const sendphone::SendProgress& prog) {
                auto* u = new ProgressUpdate{gen, prog};
                if (!PostMessageW(nullptr, WM_APP_SEND, kMsgProgress, (LPARAM)u)) delete u;
            });
        auto* out = new SendOutcome{gen, target.alias, std::move(res)};
        if (!PostMessageW(nullptr, WM_APP_SEND, kMsgSendDone, (LPARAM)out)) delete out;
    });
}

void StartProbe() {
    if (sp.probing || sp.sending) return;
    std::string raw = compat::Narrow(Trimmed(sp.ipField.text).c_str());
    if (raw.empty()) {
        sp.notice = "Enter your iPhone's local IP address (for example 192.168.1.42).";
        g.redraw = true;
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
        sp.notice = "Blocked: only local Wi-Fi (LAN) IP addresses are allowed.";
        g.redraw = true;
        return;
    }
    JoinProbe();
    sp.probing = true;
    sp.cancelProbe = false;
    sp.notice = "Checking " + ip + ":" + std::to_string(port) + "...";
    uint64_t gen = sp.generation;
    g.redraw = true;

    sp.probeThread = std::thread([ip, port, gen] {
        auto* out = new ProbeOutcome{gen, false, {}, {}};
        std::string errHttps, errHttp;
        out->ok = sp.localSend.ProbePeer(ip, port, true, out->peer, errHttps, &sp.cancelProbe);
        if (!out->ok && !sp.cancelProbe && errHttps.find("Security check failed") == std::string::npos) {
            out->ok = sp.localSend.ProbePeer(ip, port, false, out->peer, errHttp, &sp.cancelProbe);
            out->error = out->ok ? "" : errHttps;
        } else if (!out->ok) {
            out->error = errHttps;
        }
        if (!PostMessageW(nullptr, WM_APP_SEND, kMsgProbeDone, (LPARAM)out)) delete out;
    });
}

void DrawSend(const Palette& p) {
    SyncPeers();
    sendphone::DropStatus ds = sp.drop.GetStatus();
    if (ds.qrUrl != sp.qrText) {
        sp.qrText = ds.qrUrl;
        sp.qrCode = ds.qrUrl.empty() ? qr::Code{} : qr::Encode(ds.qrUrl);
    }

    Rect panel = DrawFrame(p, S(780), S(520), "Send to phone");
    sp.panelRect = panel;
    float x = panel.x + S(16), y = panel.y + S(44);
    float innerW = panel.w - S(32);

    std::string summary = std::to_string(sp.items.size()) + (sp.items.size() == 1 ? " song" : " songs") +
        "  \xC2\xB7  " + FormatBytes(sp.totalBytes);
    if (sp.skippedSubtracks) summary += "  \xC2\xB7  " + std::to_string(sp.skippedSubtracks) + " subtracks skipped";
    if (sp.nonIosCount) summary += "  \xC2\xB7  " + std::to_string(sp.nonIosCount) + " need VLC/foobar on iOS";
    DrawText(Font::Normal, summary, x, y, p.sub, innerW);
    y += S(28);

    // Left column: Quick Drop QR + Shortcut / NFC
    float leftW = S(356);
    float rightX = x + leftW + S(20);
    float rightW = panel.R() - S(16) - rightX;

    DrawText(Font::Normal, "Quick Drop (iPhone camera \xE2\x80\x94 no app needed)", x, y, p.text, leftW);
    DrawText(Font::Normal, "Native LocalSend (SHA-256 + TLS pinned)", rightX, y, p.text, rightW);
    y += S(24);

    sp.qrRect = {x, y, S(196), S(196)};
    DrawQrBox(sp.qrRect, p);
    sp.copyLinkBtn = {sp.qrRect.R() + S(12), y, leftW - S(208), S(28)};
    DrawBtn(sp.copyLinkBtn, "Copy drop link", !ds.qrUrl.empty(), false, p);

    std::string dropMsg = !ds.error.empty() ? ds.error
        : ds.expired ? "Drop link expired after 15 minutes idle."
        : !ds.running ? "Quick Drop stopped."
        : ("Port " + std::to_string(ds.port) + " on local Wi-Fi." +
           (ds.activeTransfers ? " Transferring..." :
            ds.downloads ? (" Downloaded " + std::to_string(ds.downloads) + "x (" + FormatBytes(ds.bytesSent) + ").") : ""));
    float dy = sp.copyLinkBtn.B() + S(10);
    for (const std::string& line : Wrap(Font::Small, dropMsg, sp.copyLinkBtn.w)) {
        DrawText(Font::Small, line, sp.copyLinkBtn.x, dy, p.sub, sp.copyLinkBtn.w);
        dy += LineHeight(Font::Small);
    }

    float sy = sp.qrRect.B() + S(12);
    sp.shortcutCheck = {x, sy, S(254), S(24)};
    DrawCheck(sp.shortcutCheck, "Allow Apple Shortcut / NFC link", ds.shortcutEnabled ? 1 : 0, p);
    sp.newPinBtn = {x + S(262), sy - S(2), S(94), S(26)};
    DrawBtn(sp.newPinBtn, "New PIN", ds.running && ds.shortcutEnabled, false, p);
    sy += S(30);
    std::string pinText = !ds.shortcutEnabled ? "Off (PIN-protected, local Wi-Fi only)."
        : ds.pinLocked ? "PIN locked after 5 wrong tries. Choose New PIN."
        : ("PIN: " + ds.pin + "  (local Wi-Fi only)");
    DrawText(Font::Small, pinText, x, sy, ds.pinLocked ? p.error : p.sub, leftW);
    sy += S(24);
    sp.copyShortcutBtn = {x, sy, S(174), S(28)};
    sp.copyNfcBtn = {x + S(182), sy, S(174), S(28)};
    DrawBtn(sp.copyShortcutBtn, "Copy Shortcut URL", ds.running && ds.shortcutEnabled && !ds.shortcutUrl.empty(), false, p);
    DrawBtn(sp.copyNfcBtn, "Copy NFC tag URL", ds.running && ds.shortcutEnabled && !ds.nfcUrl.empty(), false, p);

    // Right column: Native LocalSend peers
    sp.peerListRect = {rightX, y, rightW, S(156)};
    Fill(sp.peerListRect, p.surface2);
    Frame(sp.peerListRect, p.border);
    sp.peerRows.clear();
    float py = sp.peerListRect.y + S(4);
    float rh = S(26);
    for (size_t i = 0; i < sp.peers.size() && py + rh <= sp.peerListRect.B() - S(4); ++i) {
        const auto& peer = sp.peers[i];
        Rect row{sp.peerListRect.x + S(2), py, sp.peerListRect.w - S(4), rh};
        sp.peerRows.push_back(row);
        bool sel = ((int)i == sp.selectedPeer);
        if (sel) Fill(row, p.select);
        else if (row.In(g_mx, g_my)) Fill(row, p.hover);
        std::string label = peer.alias + "  \xC2\xB7  " + peer.ip +
            (peer.protocol == "https" ? ("  \xC2\xB7  HTTPS [" + sendphone::ShortFingerprint(peer.fingerprint) + "]")
                                      : "  \xC2\xB7  HTTP");
        DrawText(Font::Normal, label, row.x + S(6), TextY(row), sel ? p.selectText : p.text, row.w - S(12));
        py += rh;
    }
    if (sp.peers.empty()) {
        DrawText(Font::Small, "Searching Wi-Fi for LocalSend devices...", rightX + S(10), y + S(12), p.sub, rightW - S(20));
    }

    float ry = sp.peerListRect.B() + S(10);
    sp.refreshBtn = {rightX, ry, S(82), S(26)};
    DrawBtn(sp.refreshBtn, "Refresh", !sp.sending, false, p);
    sp.ipField.rect = {sp.refreshBtn.R() + S(8), ry, rightW - S(82) - S(8) - S(72) - S(8), S(26)};
    DrawLineField(sp.ipField, sp.ipField.rect, sp.focus == 1, !sp.sending && !sp.probing, "LAN IP (e.g. 192.168.1.42)", p);
    sp.findBtn = {sp.ipField.rect.R() + S(8), ry, S(72), S(26)};
    DrawBtn(sp.findBtn, "Find", !sp.sending && !sp.probing, false, p);

    ry += S(36);
    sp.pinField.rect = {rightX, ry, S(130), S(26)};
    DrawLineField(sp.pinField, sp.pinField.rect, sp.focus == 2, !sp.sending, "Device PIN (opt)", p);
    sp.sendBtn = {sp.pinField.rect.R() + S(10), ry, rightW - S(140), S(28)};
    bool canSend = sp.sending || (sp.selectedPeer >= 0 && (size_t)sp.selectedPeer < sp.peers.size() && !sp.items.empty());
    DrawBtn(sp.sendBtn, sp.sending ? "Cancel send" : "Send to device", canSend, true, p);

    ry += S(38);
    std::string st = sp.transferStatus.empty()
        ? "Open LocalSend on your iPhone (same Wi-Fi) or enter its LAN IP." : sp.transferStatus;
    for (const std::string& line : Wrap(Font::Small, st, rightW)) {
        DrawText(Font::Small, line, rightX, ry, p.sub, rightW);
        ry += LineHeight(Font::Small);
    }

    // Bottom bar
    sp.closeBtn = {panel.R() - S(16) - S(92), panel.B() - S(14) - S(28), S(92), S(28)};
    DrawBtn(sp.closeBtn, "Close", true, false, p);
    if (!sp.notice.empty()) {
        DrawText(Font::Small, sp.notice, x, sp.closeBtn.y + S(6), p.sub, sp.closeBtn.x - x - S(12));
    }
}

void SendMouseDown(float x, float y, int clicks) {
    if (!sp.panelRect.In(x, y)) { ClosePanel(); return; }
    sp.focus = 0;
    if (sp.ipField.rect.In(x, y)) { sp.focus = 1; g.redraw = true; return; }
    if (sp.pinField.rect.In(x, y)) { sp.focus = 2; g.redraw = true; return; }
    if (sp.closeBtn.In(x, y)) { ClosePanel(); return; }
    if (sp.copyLinkBtn.In(x, y)) {
        auto ds = sp.drop.GetStatus();
        if (!ds.qrUrl.empty()) { SDL_SetClipboardText(ds.qrUrl.c_str()); sp.notice = "Copied Quick Drop link."; }
        g.redraw = true; return;
    }
    if (sp.shortcutCheck.In(x, y)) {
        sp.shortcutEnabled = !sp.shortcutEnabled;
        sp.drop.SetShortcutEnabled(sp.shortcutEnabled);
        sp.notice = sp.shortcutEnabled ? "Shortcut / NFC endpoint enabled (PIN-protected)." : "Shortcut / NFC endpoint off.";
        g.redraw = true; return;
    }
    if (sp.newPinBtn.In(x, y) && sp.shortcutEnabled) {
        sp.drop.RegeneratePin();
        sp.notice = "Generated a fresh 6-digit PIN.";
        g.redraw = true; return;
    }
    if (sp.copyShortcutBtn.In(x, y) && sp.shortcutEnabled) {
        auto ds = sp.drop.GetStatus();
        if (!ds.shortcutUrl.empty()) { SDL_SetClipboardText(ds.shortcutUrl.c_str()); sp.notice = "Copied Shortcut JSON URL."; }
        g.redraw = true; return;
    }
    if (sp.copyNfcBtn.In(x, y) && sp.shortcutEnabled) {
        auto ds = sp.drop.GetStatus();
        if (!ds.nfcUrl.empty()) { SDL_SetClipboardText(ds.nfcUrl.c_str()); sp.notice = "Copied NFC tag URL."; }
        g.redraw = true; return;
    }
    if (sp.refreshBtn.In(x, y) && !sp.sending) {
        sp.localSend.RefreshDiscovery();
        sp.notice = "Scanning local Wi-Fi for LocalSend devices...";
        g.redraw = true; return;
    }
    if (sp.findBtn.In(x, y)) { StartProbe(); return; }
    if (sp.sendBtn.In(x, y)) { StartSend(); return; }
    for (size_t i = 0; i < sp.peerRows.size(); ++i) {
        if (sp.peerRows[i].In(x, y)) {
            sp.selectedPeer = (int)i;
            g.redraw = true;
            if (clicks >= 2) StartSend();
            return;
        }
    }
}

void SendKey(const SDL_KeyboardEvent& e) {
    if (e.key == SDLK_ESCAPE) {
        if (sp.sending) { sp.cancelSend = true; sp.transferStatus = "Cancelling transfer..."; g.redraw = true; }
        else ClosePanel();
        return;
    }
    if (sp.focus == 1 && LineFieldKey(sp.ipField, e) >= 0) { g.redraw = true; return; }
    if (sp.focus == 2 && LineFieldKey(sp.pinField, e) >= 0) { g.redraw = true; return; }
    if (e.key == SDLK_RETURN || e.key == SDLK_KP_ENTER) {
        if (sp.focus == 1) StartProbe();
        else StartSend();
    }
}

void SendText(const char* utf8) {
    if (sp.focus == 1) { LineFieldInsert(sp.ipField, Printable(compat::Widen(utf8))); g.redraw = true; }
    else if (sp.focus == 2) { LineFieldInsert(sp.pinField, Printable(compat::Widen(utf8))); g.redraw = true; }
}

bool SendWantsText(float x, float y) { return sp.ipField.rect.In(x, y) || sp.pinField.rect.In(x, y); }

void SendClose() {
    ++sp.generation;
    JoinProbe();
    JoinSend();
    sp.drop.Stop();
    sp.localSend.StopDiscovery();
    sp.items.clear();
    sp.peers.clear();
    sp.qrText.clear();
    sp.qrCode = {};
}

}  // namespace

namespace panel {
const Ops kSendOps{
    .draw = DrawSend,
    .mouseDown = SendMouseDown,
    .key = SendKey,
    .text = SendText,
    .wantsText = SendWantsText,
    .close = SendClose,
    .typing = true,
};
}  // namespace panel

bool SendToPhoneBusy() { return sp.sending; }

void OpenSendToPhone(const std::vector<TrackId>& ids) {
    if (ids.empty()) { ShowMessage(L"Select one or more songs to send to your phone."); return; }
    std::vector<sendphone::Item> raw;
    raw.reserve(ids.size());
    for (TrackId id : ids) {
        if (!g_lib.Contains(id)) continue;
        const Track& t = g_lib[id];
        sendphone::Item it;
        it.path = g_lib.Path(id);
        it.title = compat::Narrow(g_lib.Str(t.title).c_str());
        it.artist = compat::Narrow(g_lib.Str(t.artist).c_str());
        it.album = compat::Narrow(g_lib.Str(t.album).c_str());
        raw.push_back(std::move(it));
    }
    std::vector<sendphone::Item> batch;
    size_t skippedSub = 0, skippedMiss = 0;
    sendphone::PrepareBatch(raw, batch, skippedSub, skippedMiss);
    if (batch.empty()) {
        ShowMessage(skippedSub ? L"The selected songs are subtracks inside larger files and can't be sent directly."
                               : L"None of the selected songs could be opened on disk.");
        return;
    }

    ClosePanel();
    ++sp.generation;
    sp.items = std::move(batch);
    sp.skippedSubtracks = skippedSub;
    sp.skippedMissing = skippedMiss;
    sp.totalBytes = 0;
    sp.nonIosCount = 0;
    for (const auto& it : sp.items) {
        sp.totalBytes += it.size;
        if (!it.iosFriendly) ++sp.nonIosCount;
    }
    sp.notice.clear();
    sp.transferStatus.clear();
    sp.focus = 0;

    sendphone::DropConfig cfg;
    cfg.port = 8788;
    cfg.shortcutEnabled = sp.shortcutEnabled;
    cfg.notify = [] { PostMessageW(nullptr, WM_APP_SEND, kMsgRefresh, 0); };
    sp.drop.Start(sp.items, cfg);
    sp.localSend.StartDiscovery([] { PostMessageW(nullptr, WM_APP_SEND, kMsgRefresh, 0); });

    g_kind = Kind::Send;
    SDL_StartTextInput(g.window);
    g.redraw = true;
}

void CancelSendToPhone() {
    if (sp.sending) {
        sp.cancelSend = true;
        sp.transferStatus = "Cancelling transfer...";
        g.redraw = true;
    }
}

void OnSendToPhoneMessage(WPARAM wp, LPARAM lp) {
    if (wp == kMsgRefresh) { g.redraw = true; return; }
    if (wp == kMsgProgress) {
        std::unique_ptr<ProgressUpdate> u((ProgressUpdate*)lp);
        if (!u || u->gen != sp.generation) return;
        const auto& p = u->progress;
        if (p.phase == sendphone::SendProgress::Phase::Hashing)
            sp.transferStatus = "Verifying SHA-256 (" + std::to_string(p.filesDone + 1) + "/" +
                std::to_string(p.filesTotal) + "): " + p.currentFile;
        else if (p.phase == sendphone::SendProgress::Phase::WaitingAccept)
            sp.transferStatus = "Waiting for you to tap Accept on your phone...";
        else if (p.phase == sendphone::SendProgress::Phase::Uploading)
            sp.transferStatus = "Sending " + std::to_string(p.filesDone) + "/" + std::to_string(p.filesTotal) +
                " (" + FormatBytes(p.bytesSent) + " / " + FormatBytes(p.totalBytes) + "  \xC2\xB7  " +
                FormatSpeed(p.bytesPerSec) + ")...";
        else if (p.phase == sendphone::SendProgress::Phase::Cancelling)
            sp.transferStatus = "Cancelling on phone...";
        g.redraw = true;
        return;
    }
    if (wp == kMsgSendDone) {
        std::unique_ptr<SendOutcome> out((SendOutcome*)lp);
        if (sp.sendThread.joinable()) sp.sendThread.join();
        sp.sending = false;
        if (!out || out->gen != sp.generation) return;
        const auto& r = out->result;
        if (r.ok) {
            char sec[32];
            snprintf(sec, sizeof(sec), "%.1f s", std::max(0.1, r.elapsedMs / 1000.0));
            sp.transferStatus = "Sent " + std::to_string(r.filesSent) + (r.filesSent == 1 ? " song (" : " songs (") +
                FormatBytes(r.bytesSent) + ") to " + out->peerAlias + " in " + sec + " \xE2\x80\x94 SHA-256 verified.";
            ShowMessage(compat::Widen(sp.transferStatus.c_str()));
        } else {
            sp.transferStatus = r.error;
            if (r.needsPin) sp.focus = 2;
            ShowMessage(compat::Widen(r.error.c_str()));
        }
        g.redraw = true;
        return;
    }
    if (wp == kMsgProbeDone) {
        std::unique_ptr<ProbeOutcome> out((ProbeOutcome*)lp);
        if (sp.probeThread.joinable()) sp.probeThread.join();
        sp.probing = false;
        if (!out || out->gen != sp.generation) return;
        sp.notice = out->ok
            ? ("Found " + out->peer.alias + " (" + out->peer.ip + ")" +
               (out->peer.pinnedVerified ? " \xE2\x80\x94 TLS fingerprint verified." : " (HTTP)."))
            : (out->error.empty() ? "No LocalSend device answered at that address." : out->error);
        g.redraw = true;
    }
}

void StopSendToPhone() { SendClose(); }

}  // namespace lx
