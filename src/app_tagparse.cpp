// Edit > Parse tags from title / filename...: offline pattern splitter that turns untagged
// "Artist - Title" rows into structured tags, with a live before/after preview and one-step undo
// through SubmitTagWrites. Its model (tag_parse.h) is shared with the Linux panel.
#include "tag_parse.h"
#include "app.h"

namespace app {

namespace {

const wchar_t kParseClass[] = L"CordinalTagParse";

enum Id : int {
    kPreset = 100,
    kPattern,
    kFromTitle,
    kFromFile,
    kOverwrite,
    kPreview,
};

struct ParseDlg {
    HWND hwnd = nullptr;
    std::vector<TrackId> ids;
    HWND presetLabel = nullptr, preset = nullptr;
    HWND patternLabel = nullptr, pattern = nullptr;
    HWND fromTitle = nullptr, fromFile = nullptr, overwrite = nullptr;
    HWND previewLabel = nullptr, preview = nullptr;
    HWND info = nullptr, apply = nullptr, cancel = nullptr;
    bool updating = false;
} d;

std::wstring EditText(HWND h) {
    int n = GetWindowTextLengthW(h);
    std::wstring s(n, L'\0');
    if (n) GetWindowTextW(h, s.data(), n + 1);
    return s;
}

void RebuildPreview() {
    if (!d.hwnd) return;
    std::wstring pat = EditText(d.pattern);
    tagparse::Source src = Button_GetCheck(d.fromFile) == BST_CHECKED ? tagparse::Source::Filename : tagparse::Source::Title;
    bool over = Button_GetCheck(d.overwrite) == BST_CHECKED;
    SendMessageW(d.preview, WM_SETREDRAW, FALSE, 0);
    SendMessageW(d.preview, LB_RESETCONTENT, 0, 0);
    size_t ready = 0, readOnly = 0, total = 0;
    TagEdit edit;
    std::wstring summary;
    for (TrackId id : d.ids) {
        if (!g_lib.Contains(id)) continue;
        ++total;
        const Track& t = g_lib[id];
        std::wstring source = (src == tagparse::Source::Title && t.title) ? g_lib.Str(t.title) : StemOf(g_lib.Str(t.file));
        bool matched = tagparse::MatchPattern(source, pat, g_lib, id, over, edit, summary);
        bool writable = CanWriteTags(g_lib.Path(id));
        std::wstring line = source;
        if (matched && writable) { ++ready; line += L"   \x2192   " + summary; }
        else if (matched) { ++readOnly; line += L"   (read-only format)"; }
        else line += L"   (no match)";
        SendMessageW(d.preview, LB_ADDSTRING, 0, (LPARAM)line.c_str());
    }
    SendMessageW(d.preview, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(d.preview, nullptr, TRUE);
    std::wstring msg;
    if (ready > 0) {
        msg = L"Applying updates " + std::to_wstring(ready) + (ready == 1 ? L" file" : L" files") +
              L" of " + std::to_wstring(total) + L". Edit > Undo last tag edit takes it back.";
        if (readOnly) msg += L" (" + std::to_wstring(readOnly) + L" read-only skipped)";
    } else if (readOnly > 0) {
        msg = L"Matched tracks are in formats cordinal cannot write tags to.";
    } else {
        msg = L"No tracks match this pattern (or matching fields are already filled).";
    }
    SetWindowTextW(d.info, msg.c_str());
    EnableWindow(d.apply, ready > 0);
}

void Apply() {
    std::wstring pat = EditText(d.pattern);
    tagparse::Source src = Button_GetCheck(d.fromFile) == BST_CHECKED ? tagparse::Source::Filename : tagparse::Source::Title;
    bool over = Button_GetCheck(d.overwrite) == BST_CHECKED;
    auto batch = tagparse::BuildEdits(g_lib, d.ids, pat, src, over);
    if (batch.empty()) return;
    if (SubmitTagWrites(batch, true, true)) DestroyWindow(d.hwnd);
}

void Layout(HWND h) {
    RECT rc;
    GetClientRect(h, &rc);
    int pad = S(12), w = rc.right - 2 * pad, y = pad;
    int lw = S(78), rowH = S(24), gap = S(8);
    MoveWindow(d.presetLabel, pad, y + S(3), lw, S(18), TRUE);
    MoveWindow(d.preset, pad + lw + gap, y, w - lw - gap, S(200), TRUE);
    y += rowH + S(8);
    MoveWindow(d.patternLabel, pad, y + S(3), lw, S(18), TRUE);
    MoveWindow(d.pattern, pad + lw + gap, y, w - lw - gap, rowH, TRUE);
    y += rowH + S(8);
    int half = (w - lw - gap) / 2;
    MoveWindow(d.fromTitle, pad + lw + gap, y, half, S(20), TRUE);
    MoveWindow(d.fromFile, pad + lw + gap + half, y, w - lw - gap - half, S(20), TRUE);
    y += S(24);
    MoveWindow(d.overwrite, pad + lw + gap, y, w - lw - gap, S(20), TRUE);
    y += S(26);
    MoveWindow(d.previewLabel, pad, y, w, S(18), TRUE);
    y += S(20);
    int btnH = S(28), btnW = S(96), footH = S(20) + S(8) + btnH + pad;
    int listH = std::max(S(80), (int)rc.bottom - y - footH - S(8));
    MoveWindow(d.preview, pad, y, w, listH, TRUE);
    y += listH + S(8);
    MoveWindow(d.info, pad, y, w, S(18), TRUE);
    y += S(24);
    MoveWindow(d.cancel, rc.right - pad - btnW, y, btnW, btnH, TRUE);
    MoveWindow(d.apply, rc.right - pad - 2 * btnW - S(8), y, btnW, btnH, TRUE);
}

LRESULT CALLBACK ParseProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE: {
            d.hwnd = h;
            auto make = [&](DWORD ex, const wchar_t* cls, const wchar_t* text, DWORD style, int id = 0) {
                HWND c = CreateWindowExW(ex, cls, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, h,
                                         (HMENU)(INT_PTR)id, g.inst, nullptr);
                SendMessageW(c, WM_SETFONT, (WPARAM)g.font, TRUE);
                return c;
            };
            d.presetLabel = make(0, WC_STATICW, L"Pre&set", SS_RIGHT);
            d.preset = make(0, WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, kPreset);
            for (const auto& p : tagparse::kPresets) SendMessageW(d.preset, CB_ADDSTRING, 0, (LPARAM)p.label);
            SendMessageW(d.preset, CB_SETCURSEL, 0, 0);
            d.patternLabel = make(0, WC_STATICW, L"&Pattern", SS_RIGHT);
            d.pattern = make(WS_EX_CLIENTEDGE, WC_EDITW, tagparse::kPresets[0].pattern, ES_AUTOHSCROLL | WS_TABSTOP, kPattern);
            d.fromTitle = make(0, WC_BUTTONW, L"Parse from current &title", BS_AUTORADIOBUTTON | WS_GROUP | WS_TABSTOP, kFromTitle);
            d.fromFile = make(0, WC_BUTTONW, L"Parse from &file name", BS_AUTORADIOBUTTON, kFromFile);
            Button_SetCheck(d.fromTitle, BST_CHECKED);
            d.overwrite = make(0, WC_BUTTONW, L"&Overwrite fields that already have a value", BS_AUTOCHECKBOX | WS_TABSTOP, kOverwrite);
            d.previewLabel = make(0, WC_STATICW, L"Pre&view (supports %artist%, %title%, %album%, %year%, %track%, %genre%, %_%)", SS_LEFT);
            d.preview = make(WS_EX_CLIENTEDGE, WC_LISTBOXW, L"",
                             WS_TABSTOP | WS_VSCROLL | WS_HSCROLL | LBS_NOINTEGRALHEIGHT, kPreview);
            d.info = make(0, WC_STATICW, L"", SS_LEFT | SS_NOPREFIX | SS_ENDELLIPSIS);
            d.apply = make(0, WC_BUTTONW, L"&Apply tags", BS_DEFPUSHBUTTON | WS_TABSTOP, IDOK);
            d.cancel = make(0, WC_BUTTONW, L"Cancel", BS_PUSHBUTTON | WS_TABSTOP, IDCANCEL);
            SetWindowTheme(d.pattern, g.dark ? L"DarkMode_CFD" : L"Explorer", nullptr);
            SetWindowTheme(d.preset, g.dark ? L"DarkMode_CFD" : L"Explorer", nullptr);
            SetWindowTheme(d.preview, g.dark ? L"DarkMode_Explorer" : L"Explorer", nullptr);
            for (HWND c : {d.fromTitle, d.fromFile, d.overwrite, d.apply, d.cancel}) ApplyControlTheme(c, g.dark);
            ApplyWindowTheme(h, P());
            return 0;
        }
        case WM_SIZE:
            Layout(h);
            return 0;
        case WM_GETMINMAXINFO:
            reinterpret_cast<MINMAXINFO*>(lp)->ptMinTrackSize = {S(520), S(400)};
            return 0;
        case WM_ERASEBKGND: {
            RECT rc;
            GetClientRect(h, &rc);
            FillRect((HDC)wp, &rc, g.surfaceBrush);
            return 1;
        }
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN:
            return SurfaceControlColor((HDC)wp, (HWND)lp == d.info ? SubColor() : TextColor());
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORLISTBOX:
            return FieldControlColor((HDC)wp);
        case WM_COMMAND: {
            int id = LOWORD(wp), code = HIWORD(wp);
            if (id == kPreset && code == CBN_SELCHANGE) {
                int sel = (int)SendMessageW(d.preset, CB_GETCURSEL, 0, 0);
                if (sel >= 0 && sel < (int)std::size(tagparse::kPresets)) {
                    d.updating = true;
                    SetWindowTextW(d.pattern, tagparse::kPresets[sel].pattern);
                    d.updating = false;
                    RebuildPreview();
                }
            } else if (id == kPattern && code == EN_CHANGE && !d.updating) {
                RebuildPreview();
            } else if ((id == kFromTitle || id == kFromFile || id == kOverwrite) && code == BN_CLICKED) {
                RebuildPreview();
            } else if (id == IDOK) {
                Apply();
            } else if (id == IDCANCEL) {
                DestroyWindow(h);
            }
            return 0;
        }
        case WM_CLOSE:
            DestroyWindow(h);
            return 0;
        case WM_DESTROY:
            d.hwnd = nullptr;
            d.ids.clear();
            return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

}  // namespace

bool TagParseDialogMessage(MSG* msg) {
    return d.hwnd && IsDialogMessageW(d.hwnd, msg) != FALSE;
}

void ShowTagParser(const std::vector<TrackId>& ids) {
    if (ids.empty()) return;
    if (d.hwnd) DestroyWindow(d.hwnd);
    RegisterAppClass(kParseClass, ParseProc);
    d.ids = ids;
    RECT r{0, 0, S(640), S(480)};
    AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, WS_EX_DLGMODALFRAME, g.dpi);
    RECT owner;
    GetWindowRect(g.hwnd, &owner);
    int w = r.right - r.left, h = r.bottom - r.top;
    CreateWindowExW(WS_EX_DLGMODALFRAME | WS_EX_CONTROLPARENT, kParseClass, L"Parse tags from title / filename",
                    (WS_OVERLAPPEDWINDOW & ~WS_MINIMIZEBOX) | WS_CLIPCHILDREN,
                    owner.left + (owner.right - owner.left - w) / 2, owner.top + S(50), w, h, g.hwnd, nullptr, g.inst, nullptr);
    RebuildPreview();
    ShowWindow(d.hwnd, SW_SHOW);
    SetFocus(d.pattern);
    SendMessageW(d.pattern, EM_SETSEL, 0, -1);
}

}  // namespace app
