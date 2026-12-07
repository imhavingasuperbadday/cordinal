// Lightweight Win32 edition picker for cordinal and cordinal lite, with a built-in
// official GitHub Releases installer/updater and "Set as default" toggle.
#include "launcher_dialog.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <windowsx.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <memory>
#include <string>

namespace launcher {
namespace {

constexpr UINT WM_LCH_RELEASE = WM_APP + 101;
constexpr UINT WM_LCH_PROGRESS = WM_APP + 102;
constexpr UINT WM_LCH_INSTALL_DONE = WM_APP + 103;

constexpr wchar_t kClass[] = L"CordinalLauncherPicker";
constexpr int kBaseW = 528;
constexpr int kBaseH = 312;

struct Palette {
    bool dark;
    COLORREF bg, surface, card, cardHover, border, borderHot, text, sub, faint;
    COLORREF accent, accentHover, accentSoft, ok, okSoft, amber, err;
};

constexpr COLORREF Hex(uint32_t c) {
    return RGB((c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF);
}

bool SystemDark() {
    DWORD val = 1, sz = sizeof(val);
    if (RegGetValueW(HKEY_CURRENT_USER,
                     L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &val, &sz) == ERROR_SUCCESS) {
        return val == 0;
    }
    return false;
}

const Palette& ThemeOf(bool dark) {
    static const Palette light{
        false,
        Hex(0xF8F7FA), Hex(0xF0EDF3), Hex(0xFFFFFF), Hex(0xF6F1F4), Hex(0xDDD7E0), Hex(0xC8303A),
        Hex(0x1D1A20), Hex(0x5E5764), Hex(0x9A92A0),
        Hex(0xC8303A), Hex(0xAD2630), Hex(0xF6DFE3),
        Hex(0x2E7D32), Hex(0xE2F4E5), Hex(0xA67300), Hex(0xC62828),
    };
    static const Palette darkP{
        true,
        Hex(0x17151A), Hex(0x1D1A22), Hex(0x231F29), Hex(0x2C2733), Hex(0x38323F), Hex(0xE5484D),
        Hex(0xECE7EE), Hex(0xA69FAB), Hex(0x736B7A),
        Hex(0xE5484D), Hex(0xF25C61), Hex(0x3B2329),
        Hex(0x4CC27A), Hex(0x1E3528), Hex(0xE6C34C), Hex(0xFF6B6B),
    };
    return dark ? darkP : light;
}

enum Hit {
    kNone = 0,
    kFullCard,
    kLiteCard,
    kFullPrimary,
    kFullSecondary,
    kLitePrimary,
    kLiteSecondary,
    kDefaultCheck,
    kClearDefault,
    kReleasePill,
    kGitHubLink,
    kCancelBtn,
};

struct InstallDone {
    Edition ed = Edition::Ask;
    bool ok = false;
    bool autoLaunch = false;
    std::wstring error;
};

struct State {
    HINSTANCE inst = nullptr;
    HWND hwnd = nullptr;
    HICON icon = nullptr;
    UINT dpi = 96;
    bool dark = false;
    bool inProcessFull = false;
    std::wstring dir;
    std::vector<std::wstring> forwardArgs;

    HFONT fTitle = nullptr, fCard = nullptr, fBody = nullptr, fBold = nullptr, fSmall = nullptr;

    LocalEdition full;
    LocalEdition lite;
    ReleaseInfo release;
    bool checking = false;

    Edition savedDefault = Edition::Ask;
    bool setAsDefault = false;

    bool downloading = false;
    Edition dlEdition = Edition::Ask;
    DownloadProgress progress{};
    std::wstring status;
    bool statusErr = false;

    std::atomic<bool> cancelFetch{false};
    std::atomic<bool> cancelDl{false};
    HANDLE fetchThread = nullptr;
    HANDLE dlThread = nullptr;

    RECT rcReleasePill{};
    RECT rcFull{}, rcLite{};
    RECT rcFullPrim{}, rcFullSec{}, rcLitePrim{}, rcLiteSec{};
    RECT rcCheck{}, rcClear{}, rcLink{}, rcCancel{};
    Hit hover = kNone;

    LauncherOutcome outcome = LauncherOutcome::Cancelled;
    bool closed = false;
};

int S(const State& st, int px) { return MulDiv(px, (int)st.dpi, 96); }

HFONT MakeFont(const State& st, int pt, int weight = FW_NORMAL) {
    LOGFONTW lf{};
    lf.lfHeight = -MulDiv(pt, (int)st.dpi, 72);
    lf.lfWeight = weight;
    lf.lfQuality = CLEARTYPE_QUALITY;
    wcscpy_s(lf.lfFaceName, L"Segoe UI");
    return CreateFontIndirectW(&lf);
}

void RebuildFonts(State& st) {
    for (HFONT* f : {&st.fTitle, &st.fCard, &st.fBody, &st.fBold, &st.fSmall}) {
        if (*f) { DeleteObject(*f); *f = nullptr; }
    }
    st.fTitle = MakeFont(st, 14, FW_SEMIBOLD);
    st.fCard = MakeFont(st, 11, FW_SEMIBOLD);
    st.fBody = MakeFont(st, 9, FW_NORMAL);
    st.fBold = MakeFont(st, 9, FW_SEMIBOLD);
    st.fSmall = MakeFont(st, 8, FW_NORMAL);
}

void RefreshLocal(State& st) {
    st.full = InspectEdition(st.dir, Edition::Full);
    st.lite = InspectEdition(st.dir, Edition::Lite);
}

bool HasUpdate(const State& st, const LocalEdition& loc, const ReleaseAsset& asset) {
    if (!loc.installed || !st.release.ok || asset.downloadUrl.empty()) return false;
    if (loc.version.empty() || st.release.version.empty()) return false;
    return CompareVersions(loc.version, st.release.version) < 0;
}

void JoinHandle(HANDLE& h) {
    if (h) {
        WaitForSingleObject(h, INFINITE);
        CloseHandle(h);
        h = nullptr;
    }
}

struct FetchCtx {
    State* st;
    HWND target;
};

DWORD WINAPI FetchThreadProc(LPVOID raw) {
    std::unique_ptr<FetchCtx> ctx(static_cast<FetchCtx*>(raw));
    auto info = std::make_unique<ReleaseInfo>(FetchLatestRelease(ctx->st->cancelFetch));
    if (!ctx->st->cancelFetch.load() && IsWindow(ctx->target)) {
        if (PostMessageW(ctx->target, WM_LCH_RELEASE, 0, reinterpret_cast<LPARAM>(info.get())))
            info.release();
    }
    return 0;
}

void StartFetch(State& st) {
    if (st.checking) return;
    JoinHandle(st.fetchThread);
    st.checking = true;
    st.cancelFetch.store(false);
    auto* ctx = new FetchCtx{&st, st.hwnd};
    st.fetchThread = CreateThread(nullptr, 0, FetchThreadProc, ctx, 0, nullptr);
    if (!st.fetchThread) { delete ctx; st.checking = false; }
}

struct DlCtx {
    State* st;
    HWND target;
    Edition ed;
    bool autoLaunch;
    ReleaseAsset asset;
    std::wstring dest;
};

void ReportProgress(void* raw, const DownloadProgress& p) {
    HWND target = static_cast<HWND>(raw);
    auto* msg = new DownloadProgress(p);
    if (!PostMessageW(target, WM_LCH_PROGRESS, 0, reinterpret_cast<LPARAM>(msg))) delete msg;
}

DWORD WINAPI DownloadThreadProc(LPVOID raw) {
    std::unique_ptr<DlCtx> ctx(static_cast<DlCtx*>(raw));
    std::wstring err;
    bool ok = DownloadAndInstallAsset(ctx->asset, ctx->dest, ctx->st->cancelDl, ReportProgress, ctx->target, err);
    auto* res = new InstallDone{ctx->ed, ok, ctx->autoLaunch, std::move(err)};
    if (!IsWindow(ctx->target) || !PostMessageW(ctx->target, WM_LCH_INSTALL_DONE, 0, reinterpret_cast<LPARAM>(res)))
        delete res;
    return 0;
}

void StartInstall(State& st, Edition ed, bool autoLaunch) {
    if (st.downloading) return;
    const ReleaseAsset& asset = (ed == Edition::Lite) ? st.release.liteAsset : st.release.fullAsset;
    if (!st.release.ok || asset.downloadUrl.empty()) {
        std::wstring url = st.release.htmlUrl.empty() ? std::wstring(kReleasesPageUrl) : FromUtf8(st.release.htmlUrl);
        ShellExecuteW(st.hwnd, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return;
    }
    JoinHandle(st.dlThread);
    st.downloading = true;
    st.dlEdition = ed;
    st.progress = {};
    st.statusErr = false;
    st.status = std::wstring(L"Downloading ") + (ed == Edition::Lite ? L"cordinal lite" : L"cordinal") + L"...";
    st.cancelDl.store(false);
    InvalidateRect(st.hwnd, nullptr, FALSE);

    const std::wstring dest = (ed == Edition::Lite)
        ? (st.lite.installed ? st.lite.path : (st.dir + L"\\" + kLiteExeName))
        : (st.full.installed ? st.full.path : (st.dir + L"\\" + kFullExeName));
    auto* ctx = new DlCtx{&st, st.hwnd, ed, autoLaunch, asset, dest};
    st.dlThread = CreateThread(nullptr, 0, DownloadThreadProc, ctx, 0, nullptr);
    if (!st.dlThread) { delete ctx; st.downloading = false; }
}

void ChooseEdition(State& st, Edition ed) {
    if (st.downloading) return;
    if (st.setAsDefault) {
        SaveDefaultEdition(ed);
        st.savedDefault = ed;
    }
    if (ed == Edition::Full && st.inProcessFull) {
        st.outcome = LauncherOutcome::RunFullInProcess;
        st.closed = true;
        DestroyWindow(st.hwnd);
        return;
    }
    const LocalEdition& loc = (ed == Edition::Lite) ? st.lite : st.full;
    if (!loc.installed) {
        StartInstall(st, ed, true);
        return;
    }
    std::vector<std::wstring> launchArgs = st.forwardArgs;
    if (ed == Edition::Full) launchArgs.insert(launchArgs.begin(), L"--no-launcher");
    if (LaunchEditionProcess(loc.path, launchArgs)) {
        st.outcome = LauncherOutcome::LaunchedExternal;
        st.closed = true;
        DestroyWindow(st.hwnd);
    } else {
        st.statusErr = true;
        st.status = L"Could not start " + loc.path;
        InvalidateRect(st.hwnd, nullptr, FALSE);
    }
}

void FillRound(HDC dc, RECT r, int rad, COLORREF fill, COLORREF border, int bw = 1) {
    HBRUSH br = CreateSolidBrush(fill);
    HPEN pen = CreatePen(PS_SOLID, bw, border);
    HGDIOBJ ob = SelectObject(dc, br);
    HGDIOBJ op = SelectObject(dc, pen);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, rad * 2, rad * 2);
    SelectObject(dc, op);
    SelectObject(dc, ob);
    DeleteObject(pen);
    DeleteObject(br);
}

void DrawDot(HDC dc, int cx, int cy, int rad, COLORREF col) {
    HBRUSH br = CreateSolidBrush(col);
    HPEN pen = CreatePen(PS_SOLID, 1, col);
    HGDIOBJ ob = SelectObject(dc, br);
    HGDIOBJ op = SelectObject(dc, pen);
    Ellipse(dc, cx - rad, cy - rad, cx + rad, cy + rad);
    SelectObject(dc, op);
    SelectObject(dc, ob);
    DeleteObject(pen);
    DeleteObject(br);
}

void DrawStr(HDC dc, HFONT f, COLORREF col, const std::wstring& s, RECT r, UINT fmt = DT_LEFT | DT_SINGLELINE | DT_VCENTER) {
    HGDIOBJ of = SelectObject(dc, f);
    SetTextColor(dc, col);
    DrawTextW(dc, s.c_str(), (int)s.size(), &r, fmt | DT_NOPREFIX);
    SelectObject(dc, of);
}

void DrawBtn(HDC dc, const State& st, RECT r, const std::wstring& label, bool primary, bool hot, bool disabled, const Palette& p) {
    COLORREF fill = disabled ? p.surface : (primary ? (hot ? p.accentHover : p.accent) : (hot ? p.cardHover : p.surface));
    COLORREF border = disabled ? p.border : (primary ? fill : (hot ? p.borderHot : p.border));
    COLORREF txt = disabled ? p.faint : (primary ? RGB(255, 255, 255) : p.text);
    FillRound(dc, r, S(st, 6), fill, border);
    DrawStr(dc, primary ? st.fBold : st.fSmall, txt, label, r, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
}

void ComputeLayout(State& st, RECT rc) {
    const int W = rc.right, H = rc.bottom;
    const int pad = S(st, 18);
    const int headerH = S(st, 48);
    const int footerH = st.downloading ? S(st, 58) : S(st, 44);
    const int gap = S(st, 12);

    st.rcReleasePill = {W - pad - S(st, 120), pad + S(st, 4), W - pad, pad + S(st, 26)};

    const int cardTop = pad + headerH;
    const int cardBot = H - footerH - S(st, 12);
    const int cardW = (W - pad * 2 - gap) / 2;
    st.rcFull = {pad, cardTop, pad + cardW, cardBot};
    st.rcLite = {pad + cardW + gap, cardTop, W - pad, cardBot};

    auto cardBtns = [&](const RECT& c, RECT& prim, RECT& sec) {
        const int cp = S(st, 14), bh = S(st, 30), secW = S(st, 74);
        const int by = c.bottom - cp - bh;
        prim = {c.left + cp, by, c.right - cp - secW - S(st, 6), by + bh};
        sec = {prim.right + S(st, 6), by, c.right - cp, by + bh};
    };
    cardBtns(st.rcFull, st.rcFullPrim, st.rcFullSec);
    cardBtns(st.rcLite, st.rcLitePrim, st.rcLiteSec);

    const int fy = H - footerH;
    if (st.downloading) {
        st.rcCancel = {W - pad - S(st, 68), fy + S(st, 14), W - pad, fy + S(st, 40)};
        st.rcCheck = {};
        st.rcClear = {};
        st.rcLink = {};
    } else {
        st.rcCancel = {};
        st.rcCheck = {pad, fy + S(st, 10), pad + S(st, 224), fy + S(st, 34)};
        st.rcClear = (st.savedDefault != Edition::Ask)
            ? RECT{st.rcCheck.right + S(st, 8), fy + S(st, 11), st.rcCheck.right + S(st, 96), fy + S(st, 33)}
            : RECT{};
        st.rcLink = {W - pad - S(st, 74), fy + S(st, 10), W - pad, fy + S(st, 34)};
    }
}

void DrawCard(HDC dc, const State& st, const RECT& card, const RECT& rPrim, const RECT& rSec, bool isLite,
              const LocalEdition& loc, const ReleaseAsset& asset, Hit hCard, Hit hPrim, Hit hSec, const Palette& p) {
    const bool hot = !st.downloading && (st.hover == hCard || st.hover == hPrim || st.hover == hSec);
    const bool isDef = (st.savedDefault == (isLite ? Edition::Lite : Edition::Full));
    FillRound(dc, card, S(st, 9), hot ? p.cardHover : p.card, hot ? p.borderHot : p.border, hot ? 2 : 1);

    const int cp = S(st, 14);
    int y = card.top + S(st, 13);

    DrawStr(dc, st.fCard, p.text, isLite ? L"cordinal lite" : L"cordinal",
            {card.left + cp, y, card.right - cp - S(st, 66), y + S(st, 20)});

    RECT br{card.right - cp - S(st, 58), y + S(st, 1), card.right - cp, y + S(st, 19)};
    if (isDef) {
        FillRound(dc, br, S(st, 8), p.okSoft, p.ok);
        DrawStr(dc, st.fSmall, p.ok, L"Default", br, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
    } else {
        FillRound(dc, br, S(st, 8), isLite ? p.accentSoft : p.surface, isLite ? p.accent : p.border);
        DrawStr(dc, st.fSmall, isLite ? p.accent : p.sub, isLite ? L"Offline" : L"Full", br,
                DT_CENTER | DT_SINGLELINE | DT_VCENTER);
    }
    y += S(st, 25);

    const bool upd = HasUpdate(st, loc, asset);
    COLORREF dotCol = loc.installed ? (upd ? p.amber : p.ok) : p.faint;
    DrawDot(dc, card.left + cp + S(st, 4), y + S(st, 8), S(st, 3), dotCol);

    std::wstring meta;
    if (loc.installed) {
        meta = !loc.version.empty() ? (L"v" + FromUtf8(loc.version)) : L"Installed";
        if (loc.size) meta += L" \x00B7 " + FormatBytes(loc.size);
        if (upd) meta += L" (update)";
    } else if (st.release.ok && !asset.downloadUrl.empty()) {
        meta = L"GitHub v" + FromUtf8(st.release.version);
        if (asset.size) meta += L" \x00B7 " + FormatBytes(asset.size);
    } else {
        meta = L"Not installed";
    }
    DrawStr(dc, st.fSmall, loc.installed ? p.text : p.sub, meta,
            {card.left + cp + S(st, 12), y, card.right - cp, y + S(st, 16)});
    y += S(st, 22);

    const wchar_t* d1 = isLite ? L"Offline player: all codecs, EQ," : L"Everything in lite, plus web,";
    const wchar_t* d2 = isLite ? L"Reverb, seek bars, lyrics & tags." : L"radio, covers, sync, rip & games.";
    DrawStr(dc, st.fBody, p.sub, d1, {card.left + cp, y, card.right - cp, y + S(st, 17)});
    y += S(st, 17);
    DrawStr(dc, st.fBody, p.sub, d2, {card.left + cp, y, card.right - cp, y + S(st, 17)});

    const bool canDl = st.release.ok && !asset.downloadUrl.empty();
    std::wstring primLbl = loc.installed ? L"Launch" : (canDl ? L"Install" : L"GitHub");
    std::wstring secLbl = !loc.installed ? L"Releases" : (upd ? L"Update" : L"Reinstall");
    DrawBtn(dc, st, rPrim, primLbl, true, st.hover == hPrim || st.hover == hCard, st.downloading, p);
    DrawBtn(dc, st, rSec, secLbl, false, st.hover == hSec, st.downloading || (loc.installed && !canDl), p);
}

void Paint(State& st, HWND h, HDC rawDc) {
    RECT rc;
    GetClientRect(h, &rc);
    ComputeLayout(st, rc);
    const Palette& p = ThemeOf(st.dark);

    HDC dc = CreateCompatibleDC(rawDc);
    HBITMAP bmp = CreateCompatibleBitmap(rawDc, std::max(1, (int)rc.right), std::max(1, (int)rc.bottom));
    HGDIOBJ ob = SelectObject(dc, bmp);

    HBRUSH bg = CreateSolidBrush(p.bg);
    FillRect(dc, &rc, bg);
    DeleteObject(bg);
    SetBkMode(dc, TRANSPARENT);

    const int pad = S(st, 18);
    if (st.icon) DrawIconEx(dc, pad, pad + S(st, 2), st.icon, S(st, 32), S(st, 32), 0, nullptr, DI_NORMAL);
    DrawStr(dc, st.fTitle, p.text, L"cordinal", {pad + S(st, 42), pad - S(st, 1), st.rcReleasePill.left - S(st, 8), pad + S(st, 22)});
    std::wstring sub = !st.status.empty() ? st.status
        : L"Both editions share your library & settings. Hold Ctrl to reopen.";
    DrawStr(dc, st.fSmall, st.statusErr ? p.err : p.sub, sub,
            {pad + S(st, 42), pad + S(st, 21), rc.right - pad, pad + S(st, 37)});

    std::wstring pill = st.checking ? L"Checking GitHub..."
        : st.release.ok ? (L"Latest: v" + FromUtf8(st.release.version))
        : L"Offline";
    FillRound(dc, st.rcReleasePill, S(st, 11), st.hover == kReleasePill ? p.cardHover : p.surface,
              st.hover == kReleasePill ? p.borderHot : p.border);
    DrawStr(dc, st.fSmall, st.release.ok ? p.text : p.sub, pill, st.rcReleasePill,
            DT_CENTER | DT_SINGLELINE | DT_VCENTER);

    DrawCard(dc, st, st.rcFull, st.rcFullPrim, st.rcFullSec, false, st.full, st.release.fullAsset,
             kFullCard, kFullPrimary, kFullSecondary, p);
    DrawCard(dc, st, st.rcLite, st.rcLitePrim, st.rcLiteSec, true, st.lite, st.release.liteAsset,
             kLiteCard, kLitePrimary, kLiteSecondary, p);

    // Footer bar
    const int footerH = st.downloading ? S(st, 58) : S(st, 44);
    RECT foot{0, rc.bottom - footerH, rc.right, rc.bottom};
    HBRUSH fb = CreateSolidBrush(p.surface);
    FillRect(dc, &foot, fb);
    DeleteObject(fb);
    HPEN fp = CreatePen(PS_SOLID, 1, p.border);
    HGDIOBJ op = SelectObject(dc, fp);
    MoveToEx(dc, 0, foot.top, nullptr);
    LineTo(dc, rc.right, foot.top);
    SelectObject(dc, op);
    DeleteObject(fp);

    if (st.downloading) {
        const int fy = foot.top;
        std::wstring info = FormatBytes(st.progress.downloaded);
        if (st.progress.total) {
            int pct = (int)std::clamp((st.progress.downloaded * 100) / st.progress.total, (uint64_t)0, (uint64_t)100);
            info += L" / " + FormatBytes(st.progress.total) + L" (" + std::to_wstring(pct) + L"%)";
        }
        if (st.progress.bytesPerSec > 1024.0) {
            wchar_t spd[32]{};
            swprintf_s(spd, L" \x00B7 %.1f MB/s", st.progress.bytesPerSec / (1024.0 * 1024.0));
            info += spd;
        }
        DrawStr(dc, st.fSmall, p.text, info, {pad, fy + S(st, 8), st.rcCancel.left - S(st, 10), fy + S(st, 24)});

        RECT bar{pad, fy + S(st, 29), st.rcCancel.left - S(st, 10), fy + S(st, 38)};
        FillRound(dc, bar, S(st, 4), p.card, p.border);
        if (st.progress.total > 0) {
            double frac = std::clamp((double)st.progress.downloaded / (double)st.progress.total, 0.0, 1.0);
            int fw = std::max(S(st, 8), (int)((bar.right - bar.left) * frac));
            FillRound(dc, {bar.left, bar.top, bar.left + fw, bar.bottom}, S(st, 4), p.accent, p.accent);
        }
        DrawBtn(dc, st, st.rcCancel, L"Cancel", false, st.hover == kCancelBtn, false, p);
    } else {
        const int box = S(st, 14);
        int bx = st.rcCheck.left;
        int by = (st.rcCheck.top + st.rcCheck.bottom - box) / 2;
        RECT chk{bx, by, bx + box, by + box};
        FillRound(dc, chk, S(st, 3), st.setAsDefault ? p.accent : p.card,
                  (st.setAsDefault || st.hover == kDefaultCheck) ? p.accent : p.border);
        if (st.setAsDefault) {
            HPEN cp = CreatePen(PS_SOLID, std::max(2, S(st, 2)), RGB(255, 255, 255));
            HGDIOBJ ocp = SelectObject(dc, cp);
            MoveToEx(dc, bx + S(st, 3), by + S(st, 7), nullptr);
            LineTo(dc, bx + S(st, 6), by + S(st, 10));
            LineTo(dc, bx + S(st, 11), by + S(st, 4));
            SelectObject(dc, ocp);
            DeleteObject(cp);
        }
        DrawStr(dc, st.fBody, p.text, L"Set clicked edition as default",
                {bx + box + S(st, 8), st.rcCheck.top, st.rcCheck.right, st.rcCheck.bottom});

        if (st.savedDefault != Edition::Ask) {
            DrawBtn(dc, st, st.rcClear, L"Clear default", false, st.hover == kClearDefault, false, p);
        }
        DrawStr(dc, st.fSmall, st.hover == kGitHubLink ? p.accent : p.sub, L"GitHub \x2197", st.rcLink,
                DT_RIGHT | DT_SINGLELINE | DT_VCENTER);
    }

    BitBlt(rawDc, 0, 0, rc.right, rc.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, ob);
    DeleteObject(bmp);
    DeleteDC(dc);
}

Hit HitTest(const State& st, POINT pt) {
    if (st.downloading) {
        if (PtInRect(&st.rcCancel, pt)) return kCancelBtn;
        return kNone;
    }
    if (PtInRect(&st.rcFullPrim, pt)) return kFullPrimary;
    if (PtInRect(&st.rcFullSec, pt)) return kFullSecondary;
    if (PtInRect(&st.rcLitePrim, pt)) return kLitePrimary;
    if (PtInRect(&st.rcLiteSec, pt)) return kLiteSecondary;
    if (PtInRect(&st.rcFull, pt)) return kFullCard;
    if (PtInRect(&st.rcLite, pt)) return kLiteCard;
    if (PtInRect(&st.rcCheck, pt)) return kDefaultCheck;
    if (st.savedDefault != Edition::Ask && PtInRect(&st.rcClear, pt)) return kClearDefault;
    if (PtInRect(&st.rcReleasePill, pt)) return kReleasePill;
    if (PtInRect(&st.rcLink, pt)) return kGitHubLink;
    return kNone;
}

LRESULT CALLBACK PickerProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return TRUE;
    }
    auto* st = reinterpret_cast<State*>(GetWindowLongPtrW(h, GWLP_USERDATA));
    if (!st) return DefWindowProcW(h, msg, wp, lp);

    switch (msg) {
    case WM_CREATE: {
        st->hwnd = h;
        st->dpi = GetDpiForWindow(h);
        if (!st->dpi) st->dpi = 96;
        st->dark = SystemDark();
        BOOL darkVal = st->dark ? TRUE : FALSE;
        DwmSetWindowAttribute(h, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &darkVal, sizeof(darkVal));
        RebuildFonts(*st);
        StartFetch(*st);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        Paint(*st, h, dc);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_MOUSEMOVE: {
        POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        Hit hit = HitTest(*st, pt);
        if (hit != st->hover) {
            st->hover = hit;
            InvalidateRect(h, nullptr, FALSE);
        }
        TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, h, 0};
        TrackMouseEvent(&tme);
        return 0;
    }
    case WM_MOUSELEAVE:
        if (st->hover != kNone) {
            st->hover = kNone;
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT && st->hover != kNone) {
            SetCursor(LoadCursorW(nullptr, IDC_HAND));
            return TRUE;
        }
        return DefWindowProcW(h, msg, wp, lp);
    case WM_LBUTTONUP: {
        POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        switch (HitTest(*st, pt)) {
        case kFullCard:
        case kFullPrimary:
            ChooseEdition(*st, Edition::Full);
            break;
        case kLiteCard:
        case kLitePrimary:
            ChooseEdition(*st, Edition::Lite);
            break;
        case kFullSecondary:
            if (!st->full.installed)
                ShellExecuteW(h, L"open", kReleasesPageUrl, nullptr, nullptr, SW_SHOWNORMAL);
            else if (st->release.ok && !st->release.fullAsset.downloadUrl.empty())
                StartInstall(*st, Edition::Full, false);
            break;
        case kLiteSecondary:
            if (!st->lite.installed)
                ShellExecuteW(h, L"open", kReleasesPageUrl, nullptr, nullptr, SW_SHOWNORMAL);
            else if (st->release.ok && !st->release.liteAsset.downloadUrl.empty())
                StartInstall(*st, Edition::Lite, false);
            break;
        case kDefaultCheck:
            st->setAsDefault = !st->setAsDefault;
            InvalidateRect(h, nullptr, FALSE);
            break;
        case kClearDefault:
            SaveDefaultEdition(Edition::Ask);
            st->savedDefault = Edition::Ask;
            st->setAsDefault = false;
            st->statusErr = false;
            st->status = L"Default cleared — launcher will ask on startup.";
            InvalidateRect(h, nullptr, FALSE);
            break;
        case kReleasePill:
        case kGitHubLink:
            ShellExecuteW(h, L"open", kReleasesPageUrl, nullptr, nullptr, SW_SHOWNORMAL);
            break;
        case kCancelBtn:
            st->cancelDl.store(true);
            st->status = L"Cancelling...";
            InvalidateRect(h, nullptr, FALSE);
            break;
        default: break;
        }
        return 0;
    }
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) {
            if (st->downloading) st->cancelDl.store(true);
            else DestroyWindow(h);
        } else if (wp == '1' || wp == VK_RETURN) {
            ChooseEdition(*st, Edition::Full);
        } else if (wp == '2') {
            ChooseEdition(*st, Edition::Lite);
        } else if (wp == VK_SPACE && !st->downloading) {
            st->setAsDefault = !st->setAsDefault;
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    case WM_LCH_RELEASE: {
        std::unique_ptr<ReleaseInfo> info(reinterpret_cast<ReleaseInfo*>(lp));
        st->checking = false;
        if (info) st->release = std::move(*info);
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    case WM_LCH_PROGRESS: {
        std::unique_ptr<DownloadProgress> p(reinterpret_cast<DownloadProgress*>(lp));
        if (p) st->progress = *p;
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    case WM_LCH_INSTALL_DONE: {
        std::unique_ptr<InstallDone> res(reinterpret_cast<InstallDone*>(lp));
        st->downloading = false;
        RefreshLocal(*st);
        if (res && res->ok) {
            st->statusErr = false;
            st->status = std::wstring(res->ed == Edition::Lite ? L"Installed cordinal lite" : L"Installed cordinal");
            if (res->autoLaunch) {
                ChooseEdition(*st, res->ed);
                return 0;
            }
        } else if (res) {
            st->statusErr = true;
            st->status = res->error.empty() ? L"Download failed." : res->error;
        }
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    case WM_DPICHANGED: {
        st->dpi = HIWORD(wp);
        RebuildFonts(*st);
        const auto* r = reinterpret_cast<const RECT*>(lp);
        SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    case WM_DESTROY:
        st->cancelFetch.store(true);
        st->cancelDl.store(true);
        st->closed = true;
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

}  // namespace

bool LaunchEditionProcess(const std::wstring& targetExe, const std::vector<std::wstring>& args) {
    std::wstring cmd = L"\"" + targetExe + L"\"";
    for (const auto& a : args) {
        cmd += L" ";
        bool needsQuote = a.empty() || a.find_first_of(L" \t\"") != std::wstring::npos;
        if (!needsQuote) {
            cmd += a;
        } else {
            cmd += L'"';
            for (wchar_t c : a) {
                if (c == L'"') cmd += L"\\\"";
                else cmd += c;
            }
            cmd += L'"';
        }
    }
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(targetExe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

LauncherOutcome RunLauncherDialog(HINSTANCE inst, const std::vector<std::wstring>& forwardArgs,
                                  bool inProcessFull, int iconResId) {
    State st;
    st.inst = inst;
    st.inProcessFull = inProcessFull;
    st.dir = LauncherDir();
    st.forwardArgs = forwardArgs;
    st.savedDefault = LoadDefaultEdition();
    st.setAsDefault = false;
    RefreshLocal(st);

    if (iconResId > 0) {
        st.icon = static_cast<HICON>(LoadImageW(inst, MAKEINTRESOURCEW(iconResId), IMAGE_ICON, 32, 32, 0));
    }

    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = PickerProc;
    wc.hInstance = inst;
    wc.hIcon = st.icon;
    wc.hIconSm = st.icon;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kClass;
    RegisterClassExW(&wc);

    UINT sysDpi = GetDpiForSystem();
    if (!sysDpi) sysDpi = 96;
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT wr{0, 0, MulDiv(kBaseW, (int)sysDpi, 96), MulDiv(kBaseH, (int)sysDpi, 96)};
    AdjustWindowRectExForDpi(&wr, style, FALSE, 0, sysDpi);
    int winW = wr.right - wr.left;
    int winH = wr.bottom - wr.top;
    int x = (GetSystemMetrics(SM_CXSCREEN) - winW) / 2;
    int y = (GetSystemMetrics(SM_CYSCREEN) - winH) / 2;

    HWND hwnd = CreateWindowExW(0, kClass, L"cordinal", style, x, y, winW, winH,
                                nullptr, nullptr, inst, &st);
    if (!hwnd) {
        if (st.icon) DestroyIcon(st.icon);
        return LauncherOutcome::Cancelled;
    }
    ShowWindow(hwnd, SW_SHOWNORMAL);
    UpdateWindow(hwnd);

    MSG msg{};
    while (!st.closed && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    st.cancelFetch.store(true);
    st.cancelDl.store(true);
    JoinHandle(st.fetchThread);
    JoinHandle(st.dlThread);
    for (HFONT f : {st.fTitle, st.fCard, st.fBody, st.fBold, st.fSmall}) if (f) DeleteObject(f);
    if (st.icon) DestroyIcon(st.icon);
    UnregisterClassW(kClass, inst);
    return st.outcome;
}

}  // namespace launcher
