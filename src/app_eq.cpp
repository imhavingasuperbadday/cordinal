// One equalizer window with switchable cordinal and headphone controls. Page switches preserve
// drafts and audio settings; only the controls themselves apply sound changes.
// Edits update g.eq, push it to the engine through EqApply(), and persist on TB_ENDTRACK, the end of a
// drag on the curve, or window destroy. Only one window exists at a time, tracked by g.eqWnd.
// The curve above the sliders draws what the EQ really does (the filters as designed, overlap
// included) and is edited directly: in graphic mode dragging sets the nearest band, in parametric
// mode every filter is a point to drag, scroll, add or delete, paired with direct frequency/gain/Q/type
// controls below the curve.
#include "app.h"
#include "streamfile.h"

namespace app {

struct EqControls {
    HWND enable = nullptr, label = nullptr, preset = nullptr, savePreset = nullptr, reset = nullptr, autoPreamp = nullptr, graph = nullptr;
    HWND parametric = nullptr, crossfeed = nullptr, import = nullptr, apply = nullptr, text = nullptr, hint = nullptr;
    HWND cordinalPage = nullptr, headphonePage = nullptr, pageHint = nullptr;
    bool headphones = false;
    HWND sliders[kEqBands + 1] = {};  // [0] = preamp
    HWND names[kEqBands + 1] = {}, values[kEqBands + 1] = {};
    // Parametric filter controls (shown in place of the 10 graphic sliders when parametric mode is on).
    HWND pFilterLabel = nullptr, pFilter = nullptr, pOn = nullptr, pAdd = nullptr, pDel = nullptr, pType = nullptr;
    HWND pFreqLabel = nullptr, pFreq = nullptr, pFreqEdit = nullptr, pFreqUnit = nullptr;
    HWND pGainLabel = nullptr, pGain = nullptr, pGainEdit = nullptr, pGainUnit = nullptr;
    HWND pQLabel = nullptr, pQ = nullptr, pQEdit = nullptr;
    int selected = -1;      // the curve's selected filter (parametric) or band (graphic)
    int hovered = -1;       // hovered node on the curve for visual feedback
    bool dragging = false;  // a drag on the curve is changing g.eq; it is saved when it ends
    bool syncing = false;   // suppresses EN_CHANGE / CBN_SELCHANGE feedback during EqSync
    std::wstring lastPresetName;  // pre-fills Save... so updating a custom preset is one Enter away
} g_eqc;

static void UpdateEqModeVisibility() {
    if (!g.eqWnd) return;
    const bool showCordinal = !g_eqc.headphones;
    const bool showGraphic = showCordinal && !g.eq.parametric;
    const bool showParametric = showCordinal && g.eq.parametric;
    if (g.headphonesWnd) ShowWindow(g.headphonesWnd, g_eqc.headphones ? SW_SHOW : SW_HIDE);
    for (HWND c : {g_eqc.enable, g_eqc.label, g_eqc.preset, g_eqc.savePreset, g_eqc.reset, g_eqc.autoPreamp, g_eqc.graph,
                   g_eqc.parametric, g_eqc.crossfeed, g_eqc.import, g_eqc.apply, g_eqc.text, g_eqc.hint,
                   g_eqc.sliders[0], g_eqc.names[0], g_eqc.values[0]})
        if (c) ShowWindow(c, showCordinal ? SW_SHOW : SW_HIDE);
    for (int i = 1; i <= kEqBands; ++i) {
        if (g_eqc.sliders[i]) ShowWindow(g_eqc.sliders[i], showGraphic ? SW_SHOW : SW_HIDE);
        if (g_eqc.names[i]) ShowWindow(g_eqc.names[i], showGraphic ? SW_SHOW : SW_HIDE);
        if (g_eqc.values[i]) ShowWindow(g_eqc.values[i], showGraphic ? SW_SHOW : SW_HIDE);
    }
    for (HWND c : {g_eqc.pFilterLabel, g_eqc.pFilter, g_eqc.pOn, g_eqc.pAdd, g_eqc.pDel, g_eqc.pType,
                   g_eqc.pFreqLabel, g_eqc.pFreq, g_eqc.pFreqEdit, g_eqc.pFreqUnit,
                   g_eqc.pGainLabel, g_eqc.pGain, g_eqc.pGainEdit, g_eqc.pGainUnit,
                   g_eqc.pQLabel, g_eqc.pQ, g_eqc.pQEdit})
        if (c) ShowWindow(c, showParametric ? SW_SHOW : SW_HIDE);
}

void SelectEqPage(bool headphones) {
    if (!g.eqWnd) return;
    if (headphones && !g.headphonesWnd) {
        g.headphonesWnd = CreateWindowExW(WS_EX_CONTROLPARENT, kHeadphonesClass, L"Headphone EQ",
            WS_CHILD | WS_CLIPCHILDREN, 0, 0, 0, 0, g.eqWnd, (HMENU)(INT_PTR)IDC_EQ_HARDWARE, g.inst, nullptr);
        if (!g.headphonesWnd) { ShowMessage(L"Couldn't open headphone controls."); headphones = false; }
        else {
            // Refresh only wakes the poller. Start it first, or the wake is lost and the page
            // stays on an empty snapshot until the next two-second pass that never comes.
            g.headsets.Start();
            HeadphonesSync(true);
            g.headsets.Refresh();
        }
    }
    g_eqc.headphones = headphones;
    Button_SetCheck(g_eqc.cordinalPage, headphones ? BST_UNCHECKED : BST_CHECKED);
    Button_SetCheck(g_eqc.headphonePage, headphones ? BST_CHECKED : BST_UNCHECKED);
    // Keep both panels alive so a draft profile or unapplied headset setting survives switching.
    UpdateEqModeVisibility();
    EqLayout(g.eqWnd);
    InvalidateRect(g.eqWnd, nullptr, TRUE);
}

bool EqualizerDialogMessage(MSG* message) {
    if (!g.eqWnd || (message->hwnd != g.eqWnd && !IsChild(g.eqWnd, message->hwnd))) return false;
    if (message->message == WM_KEYDOWN && message->wParam == VK_TAB && (GetKeyState(VK_CONTROL) & 0x8000)) {
        SelectEqPage(!g_eqc.headphones);
        SetFocus(g_eqc.headphones ? g_eqc.headphonePage : g_eqc.cordinalPage);
        return true;
    }
    return IsDialogMessageW(g.eqWnd, message) != FALSE;
}

float* EqValue(int i) { return i == 0 ? &g.eq.preamp : &g.eq.gains[i - 1]; }

static unsigned EqRate() { return g.engine.Rate() ? g.engine.Rate() : 48000; }

static const wchar_t* FilterTypeName(EqFilterType type) {
    return type == EqFilterType::Peak ? L"Peak" : type == EqFilterType::LowShelf ? L"Low shelf" : L"High shelf";
}

// Parametric slider mappings: frequency (20..20000 Hz log), gain (-18..+18 dB linear), Q (0.1..18 log).
constexpr int kParamFreqSteps = 1000, kParamGainSteps = 360, kParamQSteps = 1000;
constexpr double kParamMinHz = 20.0, kParamMaxHz = 20000.0;
constexpr double kParamMinGain = -18.0, kParamMaxGain = 18.0;
constexpr double kParamMinQ = 0.1, kParamMaxQ = 18.0;

static int FreqToPos(double hz) {
    const double t = std::log(std::clamp(hz, kParamMinHz, kParamMaxHz) / kParamMinHz) / std::log(kParamMaxHz / kParamMinHz);
    return (int)std::lround(std::clamp(t, 0.0, 1.0) * kParamFreqSteps);
}
static double PosToFreq(int pos) {
    const double t = std::clamp((double)pos / kParamFreqSteps, 0.0, 1.0);
    return kParamMinHz * std::pow(kParamMaxHz / kParamMinHz, t);
}
static int GainToPos(double db) {
    return (int)std::lround((std::clamp(db, kParamMinGain, kParamMaxGain) - kParamMinGain) * 10.0);
}
static double PosToGain(int pos) {
    return kParamMinGain + std::clamp(pos, 0, kParamGainSteps) / 10.0;
}
static int QToPos(double q) {
    const double t = std::log(std::clamp(q, kParamMinQ, kParamMaxQ) / kParamMinQ) / std::log(kParamMaxQ / kParamMinQ);
    return (int)std::lround(std::clamp(t, 0.0, 1.0) * kParamQSteps);
}
static double PosToQ(int pos) {
    const double t = std::clamp((double)pos / kParamQSteps, 0.0, 1.0);
    return kParamMinQ * std::pow(kParamMaxQ / kParamMinQ, t);
}

// What the curve can do in the current mode, and, in parametric mode, which filter is selected.
static void UpdateEqHint() {
    std::wstring text;
    if (!g.eq.parametric) {
        text = L"Drag the sliders or the curve; double-click a band to reset it to 0 dB.\n"
               L"Parametric EQ adds up to 20 Peak, Low shelf and High shelf filters; crossfeed works independently.";
    } else {
        const int i = g_eqc.selected;
        if (i >= 0 && i < g.eq.filterCount) {
            const EqFilter& f = g.eq.filters[i];
            wchar_t line[160];
            swprintf_s(line, L"Filter %d of %d: %ls at %.0f Hz, %+.1f dB, Q %.2f%ls.\n", i + 1, g.eq.filterCount,
                       FilterTypeName(f.type), f.frequency, f.gain, f.q, f.enabled ? L"" : L" (off)");
            text = line;
        } else {
            text = L"Click + Add or double-click the curve to add a filter.\n";
        }
        text += L"Drag points on the curve, scroll for Q, or use the controls above. AutoEq text edits apply below.";
    }
    SetTextIfChanged(g_eqc.hint, text.c_str());
}

static void SyncParametricControls(HWND skipEdit = nullptr) {
    if (!g_eqc.pFilter) return;
    const bool prevSync = g_eqc.syncing;
    g_eqc.syncing = true;
    if (g.eq.parametric && g_eqc.selected < 0 && g.eq.filterCount > 0) g_eqc.selected = 0;
    if (g_eqc.selected >= g.eq.filterCount) g_eqc.selected = g.eq.filterCount - 1;

    SendMessageW(g_eqc.pFilter, CB_RESETCONTENT, 0, 0);
    for (int i = 0; i < g.eq.filterCount; ++i) {
        const EqFilter& f = g.eq.filters[i];
        wchar_t item[96];
        swprintf_s(item, L"%d: %ls  %.0f Hz  %+.1f dB  Q %.2f%ls", i + 1, FilterTypeName(f.type),
                   f.frequency, f.gain, f.q, f.enabled ? L"" : L" (off)");
        SendMessageW(g_eqc.pFilter, CB_ADDSTRING, 0, (LPARAM)item);
    }
    const bool hasSel = g_eqc.selected >= 0 && g_eqc.selected < g.eq.filterCount;
    if (hasSel) SendMessageW(g_eqc.pFilter, CB_SETCURSEL, g_eqc.selected, 0);

    EnableWindow(g_eqc.pFilter, g.eq.filterCount > 0);
    EnableWindow(g_eqc.pAdd, g.eq.filterCount < kParametricBands);
    for (HWND c : {g_eqc.pDel, g_eqc.pOn, g_eqc.pType, g_eqc.pFreq, g_eqc.pFreqEdit,
                   g_eqc.pGain, g_eqc.pGainEdit, g_eqc.pQ, g_eqc.pQEdit})
        EnableWindow(c, hasSel);

    if (hasSel) {
        const EqFilter& f = g.eq.filters[g_eqc.selected];
        Button_SetCheck(g_eqc.pOn, f.enabled ? BST_CHECKED : BST_UNCHECKED);
        SendMessageW(g_eqc.pType, CB_SETCURSEL, (WPARAM)f.type, 0);
        SendMessageW(g_eqc.pFreq, TBM_SETPOS, TRUE, FreqToPos(f.frequency));
        SendMessageW(g_eqc.pGain, TBM_SETPOS, TRUE, GainToPos(f.gain));
        SendMessageW(g_eqc.pQ, TBM_SETPOS, TRUE, QToPos(f.q));
        wchar_t buf[32];
        if (skipEdit != g_eqc.pFreqEdit) {
            swprintf_s(buf, L"%.0f", f.frequency);
            SetTextIfChanged(g_eqc.pFreqEdit, buf);
        }
        if (skipEdit != g_eqc.pGainEdit) {
            swprintf_s(buf, L"%+.1f", f.gain);
            SetTextIfChanged(g_eqc.pGainEdit, buf);
        }
        if (skipEdit != g_eqc.pQEdit) {
            swprintf_s(buf, L"%.2f", f.q);
            SetTextIfChanged(g_eqc.pQEdit, buf);
        }
    } else {
        Button_SetCheck(g_eqc.pOn, BST_UNCHECKED);
        SendMessageW(g_eqc.pType, CB_SETCURSEL, 0, 0);
        SendMessageW(g_eqc.pFreq, TBM_SETPOS, TRUE, FreqToPos(1000));
        SendMessageW(g_eqc.pGain, TBM_SETPOS, TRUE, GainToPos(0));
        SendMessageW(g_eqc.pQ, TBM_SETPOS, TRUE, QToPos(0.707));
        if (skipEdit != g_eqc.pFreqEdit) SetTextIfChanged(g_eqc.pFreqEdit, L"");
        if (skipEdit != g_eqc.pGainEdit) SetTextIfChanged(g_eqc.pGainEdit, L"");
        if (skipEdit != g_eqc.pQEdit) SetTextIfChanged(g_eqc.pQEdit, L"");
    }
    g_eqc.syncing = prevSync;
}

// Pushes g.eq into the controls: the enable check, each slider position, its signed dB label,
// the parametric controls, and the curve.
void EqSync() {
    // Vertical trackbars have their minimum at the top: position = (12 - dB) * 2.
    Button_SetCheck(g_eqc.enable, g.eq.enabled ? BST_CHECKED : BST_UNCHECKED);
    Button_SetCheck(g_eqc.parametric, g.eq.parametric ? BST_CHECKED : BST_UNCHECKED);
    Button_SetCheck(g_eqc.crossfeed, g.eq.crossfeed ? BST_CHECKED : BST_UNCHECKED);
    for (int i = 0; i <= kEqBands; ++i) {
        SendMessageW(g_eqc.sliders[i], TBM_SETPOS, TRUE, (LPARAM)std::lround(((i ? 12 : 24) - *EqValue(i)) * 2));
        EnableWindow(g_eqc.sliders[i], i == 0 || !g.eq.parametric);
        wchar_t v[16];
        swprintf_s(v, L"%+.1f", *EqValue(i));
        SetWindowTextW(g_eqc.values[i], v);
    }
    if (g_eqc.selected >= (g.eq.parametric ? g.eq.filterCount : kEqBands)) g_eqc.selected = -1;
    SyncParametricControls();
    UpdateEqModeVisibility();
    UpdateEqHint();
    if (g_eqc.graph) InvalidateRect(g_eqc.graph, nullptr, FALSE);
}

static void ProfileToEditor() {
    SetWindowTextW(g_eqc.text, FromUtf8(FormatAutoEq(g.eq)).c_str());
}

static void PopulateEqPresets() {
    if (!g_eqc.preset) return;
    SendMessageW(g_eqc.preset, CB_RESETCONTENT, 0, 0);
    // Item 0 is a "Presets..." placeholder; custom presets come first, then built-in, then packs,
    // and finally "Delete saved preset..." when at least one custom preset exists.
    SendMessageW(g_eqc.preset, CB_ADDSTRING, 0, (LPARAM)L"Presets...");
    for (const auto& p : g.customEqPresets) {
        std::wstring label = p.name + (p.eq.parametric ? L" (parametric)" : L" (saved)");
        SendMessageW(g_eqc.preset, CB_ADDSTRING, 0, (LPARAM)label.c_str());
    }
    for (auto& p : EqPresets()) SendMessageW(g_eqc.preset, CB_ADDSTRING, 0, (LPARAM)p.name);
    for (const PackPreset* p : PackPresets()) SendMessageW(g_eqc.preset, CB_ADDSTRING, 0, (LPARAM)p->name.c_str());
    if (!g.customEqPresets.empty()) SendMessageW(g_eqc.preset, CB_ADDSTRING, 0, (LPARAM)L"Delete saved preset...");
    SendMessageW(g_eqc.preset, CB_SETCURSEL, 0, 0);
}

static bool PromptPresetName(HWND owner, std::wstring& out) {
    struct State {
        HWND edit = nullptr;
        std::wstring* out = nullptr;
        bool ok = false;
    } st{nullptr, &out, false};
    auto proc = [](HWND h, UINT msg, WPARAM wp, LPARAM lp) -> LRESULT {
        auto* s = (State*)GetWindowLongPtrW(h, GWLP_USERDATA);
        switch (msg) {
            case WM_CREATE: {
                auto* cs = (CREATESTRUCTW*)lp;
                s = (State*)cs->lpCreateParams;
                SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)s);
                auto make = [&](const wchar_t* cls, const wchar_t* text, DWORD style, int id, int x, int y, int w, int ht) {
                    HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style,
                        S(x), S(y), S(w), S(ht), h, (HMENU)(INT_PTR)id, g.inst, nullptr);
                    SendMessageW(c, WM_SETFONT, (WPARAM)g.font, TRUE);
                    ApplyControlTheme(c, g.dark);
                    return c;
                };
                make(WC_STATICW, L"Preset name (saves current graphic or parametric EQ):", SS_LEFT, 0, 12, 12, 316, 20);
                s->edit = make(WC_EDITW, s->out->c_str(), ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, 100, 12, 36, 316, 26);
                SendMessageW(s->edit, EM_SETLIMITTEXT, 64, 0);
                SendMessageW(s->edit, EM_SETSEL, 0, -1);
                make(WC_BUTTONW, L"Save", BS_DEFPUSHBUTTON | WS_TABSTOP, IDOK, 154, 74, 84, 28);
                make(WC_BUTTONW, L"Cancel", BS_PUSHBUTTON | WS_TABSTOP, IDCANCEL, 244, 74, 84, 28);
                ApplyWindowTheme(h, P());
                return 0;
            }
            case WM_ERASEBKGND: {
                RECT rc; GetClientRect(h, &rc); FillRect((HDC)wp, &rc, g.surfaceBrush); return 1;
            }
            case WM_CTLCOLORSTATIC: return SurfaceControlColor((HDC)wp, TextColor());
            case WM_CTLCOLOREDIT: return FieldControlColor((HDC)wp);
            case WM_COMMAND:
                if (LOWORD(wp) == IDOK && s) {
                    wchar_t buf[128]{};
                    GetWindowTextW(s->edit, buf, (int)std::size(buf));
                    std::wstring trimmed = buf;
                    while (!trimmed.empty() && (trimmed.front() == L' ' || trimmed.front() == L'\t')) trimmed.erase(trimmed.begin());
                    while (!trimmed.empty() && (trimmed.back() == L' ' || trimmed.back() == L'\t')) trimmed.pop_back();
                    if (trimmed.empty()) { SetFocus(s->edit); return 0; }
                    *s->out = std::move(trimmed);
                    s->ok = true;
                    DestroyWindow(h);
                } else if (LOWORD(wp) == IDCANCEL) {
                    DestroyWindow(h);
                }
                return 0;
            case WM_CLOSE: DestroyWindow(h); return 0;
        }
        return DefWindowProcW(h, msg, wp, lp);
    };
    RegisterAppClass(L"CordinalEqPresetPrompt", proc);
    RECT r{0, 0, S(340), S(114)};
    AdjustWindowRectExForDpi(&r, WS_CAPTION | WS_SYSMENU, FALSE, WS_EX_DLGMODALFRAME, g.dpi);
    RECT ow{};
    GetWindowRect(owner, &ow);
    int w = r.right - r.left, ht = r.bottom - r.top;
    int x = ow.left + ((ow.right - ow.left) - w) / 2, y = ow.top + ((ow.bottom - ow.top) - ht) / 2;
    HWND dlg = CreateWindowExW(WS_EX_DLGMODALFRAME, L"CordinalEqPresetPrompt", L"Save EQ preset",
                               WS_CAPTION | WS_SYSMENU | WS_POPUP, x, y, w, ht, owner, nullptr, g.inst, &st);
    if (!dlg) return false;
    EnableWindow(owner, FALSE);
    ShowWindow(dlg, SW_SHOW);
    SetFocus(st.edit);
    MSG msg;
    while (IsWindow(dlg) && GetMessageW(&msg, nullptr, 0, 0)) {
        if (!IsDialogMessageW(dlg, &msg)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    }
    EnableWindow(owner, TRUE);
    SetForegroundWindow(owner);
    return st.ok;
}

static void SaveCurrentEqPreset(std::wstring name) {
    EqSettings saved = g.eq;
    saved.enabled = true;
    auto it = std::find_if(g.customEqPresets.begin(), g.customEqPresets.end(),
                           [&](const SavedEqPreset& p) { return _wcsicmp(p.name.c_str(), name.c_str()) == 0; });
    if (it != g.customEqPresets.end()) {
        it->name = name;
        it->eq = saved;
    } else {
        if (g.customEqPresets.size() >= 64) {
            ShowMessage(L"You can save up to 64 custom EQ presets.");
            return;
        }
        g.customEqPresets.push_back({name, saved});
    }
    g_eqc.lastPresetName = name;
    SaveCustomEqPresets();
    PopulateEqPresets();
    ShowMessage((L"Saved EQ preset \"" + name + L"\".").c_str());
}

static void DeleteSavedEqPresetMenu(HWND owner) {
    if (g.customEqPresets.empty()) return;
    HMENU menu = CreatePopupMenu();
    for (size_t i = 0; i < g.customEqPresets.size(); ++i)
        AppendMenuW(menu, MF_STRING, (UINT_PTR)(i + 1), (L"Delete " + g.customEqPresets[i].name).c_str());
    RECT rc{};
    GetWindowRect(g_eqc.preset, &rc);
    int cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY, rc.left, rc.bottom, 0, owner, nullptr);
    DestroyMenu(menu);
    if (cmd >= 1 && cmd <= (int)g.customEqPresets.size()) {
        std::wstring removed = g.customEqPresets[cmd - 1].name;
        g.customEqPresets.erase(g.customEqPresets.begin() + (cmd - 1));
        if (_wcsicmp(g_eqc.lastPresetName.c_str(), removed.c_str()) == 0) g_eqc.lastPresetName.clear();
        SaveCustomEqPresets();
        PopulateEqPresets();
        ShowMessage((L"Deleted EQ preset \"" + removed + L"\".").c_str());
    }
}

void EqDeviceSync(bool changedOutput) {
    if (!g.eqWnd) return;
    std::wstring title = L"Equalizer";
    if (!g.headset.name.empty()) title += L" - " + (g.headset.model.empty() ? g.headset.name : g.headset.model);
    if (g.rememberOutputEq) title += L" (device profile)";
    SetWindowTextW(g.eqWnd, title.c_str());
    if (changedOutput) { EqSync(); ProfileToEditor(); }
}

static bool ApplyProfile(std::string_view text) {
    std::wstring error;
    EqSettings settings = g.eq;
    if (!ParseAutoEq(text, settings, error)) {
        MessageBoxW(g.eqWnd, error.c_str(), L"Parametric EQ", MB_OK | MB_ICONWARNING);
        return false;
    }
    g.eq = settings;
    g_eqc.selected = g.eq.filterCount > 0 ? 0 : -1;
    EqApply();
    ProfileToEditor();
    SaveEq();
    return true;
}

static void ImportAutoEq() {
    ComPtr<IFileOpenDialog> dlg;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return;
    COMDLG_FILTERSPEC filter[] = {{L"AutoEq parametric profiles", L"*.txt"}};
    dlg->SetFileTypes(1, filter);
    dlg->SetTitle(L"Import AutoEq ParametricEQ.txt");
    ComPtr<IShellItem> item;
    PWSTR path = nullptr;
    if (FAILED(dlg->Show(g.eqWnd)) || FAILED(dlg->GetResult(&item)) ||
        FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) return;
    FileSource file(path);
    CoTaskMemFree(path);
    std::string bytes;
    if (!file.Valid() || file.Size() > 65536 || !file.Read(0, (size_t)file.Size(), bytes)) {
        MessageBoxW(g.eqWnd, L"Couldn't read the profile (maximum 64 KiB).", L"Parametric EQ", MB_OK | MB_ICONWARNING);
        return;
    }
    if (bytes.starts_with("\xFF\xFE") && bytes.size() % 2 == 0) {
        std::wstring wide((bytes.size() - 2) / 2, L'\0');
        memcpy(wide.data(), bytes.data() + 2, bytes.size() - 2);
        bytes = ToUtf8(wide);
    }
    ApplyProfile(bytes);
}

void EqApply() {
    g.engine.SetEq(g.eq);
    if (g.eqWnd) EqSync();
}

// A curve edit is heard at once; the profile text and settings.ini follow when it is finished.
static void CurveEdited(bool finished) {
    g.eq.enabled = true;
    EqApply();
    if (finished) {
        ProfileToEditor();
        SaveEq();
    }
}

// Turns the preamp down by the curve's highest boost, so a boosted EQ has headroom instead of
// leaning on the limiter. A curve that only cuts gets 0 dB.
static void AutoPreamp() {
    EqSettings curve = g.eq;
    curve.enabled = true;
    curve.preamp = 0;
    Equalizer eq;
    eq.Configure(curve, EqRate());
    g.eq.preamp = -(float)(std::ceil(std::max(0.0, eq.PeakGainDb()) * 10) / 10);
    CurveEdited(true);
}

// ---- the curve

namespace {
constexpr double kGraphLow = 20, kGraphHigh = 20000, kGraphRange = 18;  // Hz, Hz, +/- dB

COLORREF BlendRef(COLORREF bg, COLORREF fg, int pct) {
    const int inv = 100 - pct;
    return RGB((GetRValue(bg) * inv + GetRValue(fg) * pct) / 100,
               (GetGValue(bg) * inv + GetGValue(fg) * pct) / 100,
               (GetBValue(bg) * inv + GetBValue(fg) * pct) / 100);
}

struct GraphArea {
    RECT plot;
    double X(double hz) const {
        return plot.left + std::log(hz / kGraphLow) / std::log(kGraphHigh / kGraphLow) * (plot.right - plot.left);
    }
    double Hz(int x) const {
        const double t = std::clamp((double)(x - plot.left) / std::max(1L, plot.right - plot.left), 0.0, 1.0);
        return kGraphLow * std::pow(kGraphHigh / kGraphLow, t);
    }
    double Y(double db) const { return plot.top + (kGraphRange - db) / (2 * kGraphRange) * (plot.bottom - plot.top); }
    double Db(int y) const {
        return std::clamp(kGraphRange - (double)(y - plot.top) / std::max(1L, plot.bottom - plot.top) * 2 * kGraphRange,
                          -kGraphRange, kGraphRange);
    }
};

GraphArea AreaOf(HWND h) {
    RECT rc;
    GetClientRect(h, &rc);
    return {{rc.left + S(34), rc.top + S(6), rc.right - S(8), rc.bottom - S(18)}};
}

// The point a filter or band is drawn at: its frequency, and its gain (the slider's value for a band).
POINT NodeAt(const GraphArea& a, int i) {
    const double hz = g.eq.parametric ? g.eq.filters[i].frequency : kEqFrequencies[i];
    const double db = g.eq.parametric ? g.eq.filters[i].gain : g.eq.gains[i];
    return {(LONG)std::lround(a.X(std::clamp(hz, kGraphLow, kGraphHigh))),
            (LONG)std::lround(a.Y(std::clamp(db, -kGraphRange, kGraphRange)))};
}

int NodeCount() { return g.eq.parametric ? g.eq.filterCount : kEqBands; }

int HitNode(const GraphArea& a, POINT pt) {
    int best = -1;
    long bestDistance = S(10) * S(10) + 1;
    for (int i = 0; i < NodeCount(); ++i) {
        const POINT n = NodeAt(a, i);
        const long d = (n.x - pt.x) * (n.x - pt.x) + (n.y - pt.y) * (n.y - pt.y);
        if (d < bestDistance) { bestDistance = d; best = i; }
    }
    return best;
}

int NearestBand(double hz) {
    int best = 0;
    for (int i = 1; i < kEqBands; ++i)
        if (std::fabs(std::log(hz / kEqFrequencies[i])) < std::fabs(std::log(hz / kEqFrequencies[best]))) best = i;
    return best;
}

double RoundTo(double v, double step) { return std::round(v / step) * step; }

// Three significant figures, the precision AutoEq profiles use.
float RoundHz(double hz) {
    const double step = std::pow(10.0, std::floor(std::log10(std::max(hz, 1.0))) - 2);
    return (float)RoundTo(hz, step);
}

void SetFilterAt(int i, const GraphArea& a, POINT pt) {
    EqFilter& f = g.eq.filters[i];
    f.frequency = RoundHz(a.Hz(pt.x));
    f.gain = (float)RoundTo(a.Db(pt.y), 0.1);
}

void SetBandAt(const GraphArea& a, POINT pt) {
    const int band = NearestBand(a.Hz(pt.x));
    g_eqc.selected = band;
    g.eq.gains[band] = (float)std::clamp(RoundTo(a.Db(pt.y), 0.5), -12.0, 12.0);
}

bool AddFilter(double hz, double db, EqFilterType type = EqFilterType::Peak) {
    if (g.eq.filterCount >= kParametricBands) {
        ShowMessage(L"The parametric EQ holds 20 filters.");
        return false;
    }
    const float defaultQ = type == EqFilterType::Peak ? kGraphicQ : 0.71f;
    g.eq.filters[g.eq.filterCount] = {type, RoundHz(hz), (float)RoundTo(db, 0.1), defaultQ, true};
    g_eqc.selected = g.eq.filterCount++;
    return true;
}

void DeleteFilter(int i) {
    if (i < 0 || i >= g.eq.filterCount) return;
    std::copy(g.eq.filters.begin() + i + 1, g.eq.filters.begin() + g.eq.filterCount, g.eq.filters.begin() + i);
    g.eq.filters[--g.eq.filterCount] = {};
    g_eqc.selected = std::min(i, g.eq.filterCount - 1);
}

void ScaleQ(int i, double factor) {
    EqFilter& f = g.eq.filters[i];
    f.q = (float)std::clamp(RoundTo(f.q * factor, 0.01), 0.1, 30.0);
}

void FilterMenu(HWND h, POINT client) {
    const GraphArea a = AreaOf(h);
    const int i = HitNode(a, client);
    HMENU menu = CreatePopupMenu();
    if (g.eq.parametric && i >= 0) {
        g_eqc.selected = i;
        const EqFilter& f = g.eq.filters[i];
        AppendMenuW(menu, MF_STRING | (f.type == EqFilterType::Peak ? MF_CHECKED : 0), 1, L"&Peak");
        AppendMenuW(menu, MF_STRING | (f.type == EqFilterType::LowShelf ? MF_CHECKED : 0), 2, L"&Low shelf");
        AppendMenuW(menu, MF_STRING | (f.type == EqFilterType::HighShelf ? MF_CHECKED : 0), 3, L"&High shelf");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING | (f.enabled ? MF_CHECKED : 0), 4, L"&On");
        AppendMenuW(menu, MF_STRING, 10, L"&Reset gain (0 dB)");
        AppendMenuW(menu, MF_STRING, 5, L"&Delete\tDel");
    } else if (g.eq.parametric) {
        const UINT canAdd = g.eq.filterCount < kParametricBands ? 0 : MF_GRAYED;
        AppendMenuW(menu, MF_STRING | canAdd, 6, L"&Add peak filter here");
        AppendMenuW(menu, MF_STRING | canAdd, 8, L"Add &low shelf here");
        AppendMenuW(menu, MF_STRING | canAdd, 9, L"Add &high shelf here");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, 7, L"Auto &preamp");
    } else {
        if (i >= 0) {
            g_eqc.selected = i;
            AppendMenuW(menu, MF_STRING, 11, L"&Reset band (0 dB)");
        }
        AppendMenuW(menu, MF_STRING, 12, L"Reset &all bands");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, 7, L"Auto &preamp");
    }
    POINT screen = client;
    ClientToScreen(h, &screen);
    const int command = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, screen.x, screen.y, 0, h, nullptr);
    DestroyMenu(menu);
    if (command >= 1 && command <= 3) g.eq.filters[i].type = (EqFilterType)(command - 1);
    else if (command == 4) g.eq.filters[i].enabled = !g.eq.filters[i].enabled;
    else if (command == 5) DeleteFilter(i);
    else if (command == 6 && !AddFilter(a.Hz(client.x), a.Db(client.y), EqFilterType::Peak)) return;
    else if (command == 8 && !AddFilter(a.Hz(client.x), a.Db(client.y), EqFilterType::LowShelf)) return;
    else if (command == 9 && !AddFilter(a.Hz(client.x), a.Db(client.y), EqFilterType::HighShelf)) return;
    else if (command == 10) g.eq.filters[i].gain = 0;
    else if (command == 11 && i >= 0 && i < kEqBands) g.eq.gains[i] = 0;
    else if (command == 12) g.eq.gains.fill(0);
    else if (command == 7) return AutoPreamp();
    if (command) CurveEdited(true);
    else InvalidateRect(h, nullptr, FALSE);
}

void PaintGraph(HWND h, HDC target) {
    RECT rc;
    GetClientRect(h, &rc);
    HDC dc = CreateCompatibleDC(target);
    HBITMAP bitmap = CreateCompatibleBitmap(target, rc.right, rc.bottom), oldBitmap = (HBITMAP)SelectObject(dc, bitmap);
    const Palette& p = P();
    const COLORREF bgRef = Ref(p.bg), curveRef = Ref(g.eq.enabled ? p.accent : p.faint);
    HBRUSH surface = CreateSolidBrush(Ref(p.surface)), field = CreateSolidBrush(bgRef);
    HBRUSH fillBrush = CreateSolidBrush(BlendRef(bgRef, curveRef, 20));
    FillRect(dc, &rc, surface);
    const GraphArea a = AreaOf(h);
    FillRect(dc, &a.plot, field);
    HFONT oldFont = (HFONT)SelectObject(dc, g.font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, Ref(p.sub));

    // Build the curve as the engine builds it, even while EQ is off (dimmed), so it can be shaped first.
    EqSettings curve = g.eq;
    curve.enabled = true;
    Equalizer eq;
    eq.Configure(curve, EqRate());
    std::vector<POINT> line, selLine;
    const bool drawSelectedBand = g.eq.parametric && g_eqc.selected >= 0 && g_eqc.selected < g.eq.filterCount &&
                                  g.eq.filters[g_eqc.selected].enabled && g.eq.filterCount > 1;
    line.reserve(std::max(0L, a.plot.right - a.plot.left + 1));
    if (drawSelectedBand) selLine.reserve(line.capacity());
    for (LONG x = a.plot.left; x <= a.plot.right; ++x) {
        const double hz = a.Hz(x);
        const double db = std::clamp(eq.FilterDb(hz), -kGraphRange - 1, kGraphRange + 1);
        line.push_back({x, (LONG)std::lround(a.Y(db))});
        if (drawSelectedBand) {
            const double sdb = std::clamp(eq.BandDb(g_eqc.selected, hz), -kGraphRange - 1, kGraphRange + 1);
            selLine.push_back({x, (LONG)std::lround(a.Y(sdb))});
        }
    }

    // Soft tinted fill between 0 dB and the response curve so boosts and cuts read at a glance.
    HRGN clip = CreateRectRgnIndirect(&a.plot);
    SelectClipRgn(dc, clip);
    HPEN oldPen = (HPEN)SelectObject(dc, GetStockObject(NULL_PEN));
    HBRUSH oldBrush = (HBRUSH)SelectObject(dc, fillBrush);
    if (line.size() >= 2) {
        const LONG zeroY = (LONG)std::lround(a.Y(0));
        std::vector<POINT> poly;
        poly.reserve(line.size() + 2);
        poly.push_back({line.front().x, zeroY});
        poly.insert(poly.end(), line.begin(), line.end());
        poly.push_back({line.back().x, zeroY});
        Polygon(dc, poly.data(), (int)poly.size());
    }
    SelectClipRgn(dc, nullptr);

    HPEN grid = CreatePen(PS_SOLID, 1, Ref(p.border)), zero = CreatePen(PS_SOLID, 1, Ref(p.faint));
    SelectObject(dc, grid);
    SelectObject(dc, GetStockObject(NULL_BRUSH));
    for (double hz : {50.0, 100.0, 200.0, 500.0, 1000.0, 2000.0, 5000.0, 10000.0}) {
        const int x = (int)std::lround(a.X(hz));
        MoveToEx(dc, x, a.plot.top, nullptr);
        LineTo(dc, x, a.plot.bottom);
        wchar_t label[8];
        swprintf_s(label, hz >= 1000 ? L"%gk" : L"%g", hz >= 1000 ? hz / 1000 : hz);
        RECT text{x - S(30), a.plot.bottom + S(2), x + S(30), rc.bottom};
        DrawTextW(dc, label, -1, &text, DT_CENTER | DT_TOP | DT_SINGLELINE | DT_NOPREFIX);
    }
    for (int db = -12; db <= 12; db += 6) {
        const int y = (int)std::lround(a.Y(db));
        SelectObject(dc, db ? grid : zero);
        MoveToEx(dc, a.plot.left, y, nullptr);
        LineTo(dc, a.plot.right, y);
        wchar_t label[8];
        swprintf_s(label, db ? L"%+d" : L"0", db);
        RECT text{0, y - S(9), a.plot.left - S(4), y + S(9)};
        DrawTextW(dc, label, -1, &text, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }

    SelectClipRgn(dc, clip);
    HPEN selBandPen = CreatePen(PS_DOT, 1, BlendRef(bgRef, curveRef, 60));
    if (drawSelectedBand && selLine.size() >= 2) {
        SelectObject(dc, selBandPen);
        Polyline(dc, selLine.data(), (int)selLine.size());
    }
    HPEN curvePen = CreatePen(PS_SOLID, S(2), curveRef);
    SelectObject(dc, curvePen);
    if (line.size() >= 2) Polyline(dc, line.data(), (int)line.size());

    // Nodes: filled when on, a ring when off; the selected one is larger and outlined in the text colour.
    HBRUSH accent = CreateSolidBrush(curveRef);
    HPEN ring = CreatePen(PS_SOLID, 1, Ref(p.surface)), selectedRing = CreatePen(PS_SOLID, S(2), Ref(p.text));
    for (int i = 0; i < NodeCount(); ++i) {
        const POINT n = NodeAt(a, i);
        const bool on = !g.eq.parametric || g.eq.filters[i].enabled;
        const bool selected = i == g_eqc.selected, hovered = i == g_eqc.hovered;
        const int r = selected ? S(6) : hovered ? S(5) : g.eq.parametric ? S(5) : S(3);
        SelectObject(dc, (selected || hovered) ? selectedRing : on ? ring : curvePen);
        SelectObject(dc, on ? accent : field);
        Ellipse(dc, n.x - r, n.y - r, n.x + r + 1, n.y + r + 1);
    }

    // Subtle peak/preamp readout in the top-right corner of the plot.
    {
        const double peak = eq.PeakGainDb();
        wchar_t info[64];
        if (std::fabs(g.eq.preamp) >= 0.05f)
            swprintf_s(info, L"Preamp %+.1f dB  |  Peak %+.1f dB", g.eq.preamp, peak);
        else
            swprintf_s(info, L"Peak %+.1f dB", peak);
        RECT badge{a.plot.left + S(6), a.plot.top + S(3), a.plot.right - S(6), a.plot.top + S(20)};
        SetTextColor(dc, Ref(p.sub));
        DrawTextW(dc, info, -1, &badge, DT_RIGHT | DT_TOP | DT_SINGLELINE | DT_NOPREFIX);
    }

    SelectClipRgn(dc, nullptr);
    DeleteObject(clip);
    if (g.showFocusBoxes && GetFocus() == h) {
        RECT focus = a.plot;
        InflateRect(&focus, 1, 1);
        SetTextColor(dc, Ref(p.text));
        DrawFocusRect(dc, &focus);
    }
    SelectObject(dc, oldPen);
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldFont);
    BitBlt(target, 0, 0, rc.right, rc.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, oldBitmap);
    for (HGDIOBJ o : {(HGDIOBJ)bitmap, (HGDIOBJ)surface, (HGDIOBJ)field, (HGDIOBJ)fillBrush, (HGDIOBJ)grid, (HGDIOBJ)zero,
                      (HGDIOBJ)selBandPen, (HGDIOBJ)curvePen, (HGDIOBJ)accent, (HGDIOBJ)ring, (HGDIOBJ)selectedRing})
        DeleteObject(o);
    DeleteDC(dc);
}

// Keys for the selected point: arrows move it (Shift: by a third of an octave or 3 dB), Page Up/Down
// change Q, Home/End pick the previous/next point, Insert adds one and Delete removes it.
bool GraphKey(WPARAM key) {
    const bool shift = GetKeyState(VK_SHIFT) & 0x8000;
    const int count = NodeCount();
    int& i = g_eqc.selected;
    if (key == VK_HOME || key == VK_END) {
        if (count) i = i < 0 ? 0 : (i + (key == VK_END ? 1 : count - 1)) % count;
        EqSync();
        return true;
    }
    if (key == VK_INSERT && g.eq.parametric) {
        if (AddFilter(1000, 0)) CurveEdited(true);
        return true;
    }
    if (i < 0 || i >= count) return false;
    const double octave = shift ? 1.0 / 3 : 1.0 / 12, step = shift ? 3 : 0.5;
    if (!g.eq.parametric) {
        if (key == VK_LEFT || key == VK_RIGHT) i = std::clamp(i + (key == VK_RIGHT ? 1 : -1), 0, kEqBands - 1);
        else if (key == VK_UP || key == VK_DOWN)
            g.eq.gains[i] = (float)std::clamp(g.eq.gains[i] + (key == VK_UP ? step : -step), -12.0, 12.0);
        else return false;
        if (key == VK_UP || key == VK_DOWN) CurveEdited(true);
        else EqSync();
        return true;
    }
    EqFilter& f = g.eq.filters[i];
    if (key == VK_LEFT || key == VK_RIGHT)
        f.frequency = RoundHz(std::clamp(f.frequency * std::pow(2.0, key == VK_RIGHT ? octave : -octave), kGraphLow, kGraphHigh));
    else if (key == VK_UP || key == VK_DOWN)
        f.gain = (float)std::clamp(RoundTo(f.gain + (key == VK_UP ? step : -step), 0.1), -kGraphRange, kGraphRange);
    else if (key == VK_PRIOR || key == VK_NEXT) ScaleQ(i, key == VK_PRIOR ? 1.15 : 1 / 1.15);
    else if (key == VK_DELETE) DeleteFilter(i);
    else return false;
    CurveEdited(true);
    return true;
}

LRESULT CALLBACK GraphProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(h, &ps);
            PaintGraph(h, dc);
            EndPaint(h, &ps);
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_SETFOCUS:
        case WM_KILLFOCUS:
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        case WM_GETDLGCODE:
            return DLGC_WANTARROWS;
        case WM_KEYDOWN:
            if (GraphKey(wp)) return 0;
            break;
        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT) {
                SetCursor(LoadCursorW(nullptr, g_eqc.hovered >= 0 || g_eqc.dragging ? IDC_HAND : IDC_ARROW));
                return TRUE;
            }
            break;
        case WM_LBUTTONDOWN: {
            SetFocus(h);
            const POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            const GraphArea a = AreaOf(h);
            if (g.eq.parametric) {
                g_eqc.selected = HitNode(a, pt);
                g_eqc.dragging = g_eqc.selected >= 0;
                EqSync();
            } else {
                g_eqc.dragging = true;
                SetBandAt(a, pt);
                CurveEdited(false);
            }
            if (g_eqc.dragging) SetCapture(h);
            return 0;
        }
        case WM_MOUSEMOVE: {
            const POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            const GraphArea a = AreaOf(h);
            if (g_eqc.dragging && GetCapture() == h) {
                if (g.eq.parametric) SetFilterAt(g_eqc.selected, a, pt);
                else SetBandAt(a, pt);
                CurveEdited(false);
            } else {
                const int hit = HitNode(a, pt);
                if (hit != g_eqc.hovered) {
                    g_eqc.hovered = hit;
                    TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, h, 0};
                    TrackMouseEvent(&tme);
                    InvalidateRect(h, nullptr, FALSE);
                }
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            if (g_eqc.hovered >= 0) {
                g_eqc.hovered = -1;
                InvalidateRect(h, nullptr, FALSE);
            }
            return 0;
        case WM_LBUTTONUP:
        case WM_CAPTURECHANGED:
            if (g_eqc.dragging) {
                g_eqc.dragging = false;
                if (GetCapture() == h) ReleaseCapture();
                CurveEdited(true);
            }
            return 0;
        case WM_LBUTTONDBLCLK: {
            const POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            const GraphArea a = AreaOf(h);
            if (g.eq.parametric) {
                const int hit = HitNode(a, pt);
                if (hit >= 0) {
                    g_eqc.selected = hit;
                    g.eq.filters[hit].gain = 0;
                    CurveEdited(true);
                } else if (AddFilter(a.Hz(pt.x), a.Db(pt.y))) CurveEdited(true);
            } else {
                const int band = NearestBand(a.Hz(pt.x));
                g_eqc.selected = band;
                g.eq.gains[band] = 0;
                CurveEdited(true);
            }
            return 0;
        }
        case WM_MOUSEWHEEL:
            if (g.eq.parametric && g_eqc.selected >= 0 && g_eqc.selected < g.eq.filterCount) {
                ScaleQ(g_eqc.selected, std::pow(1.15, GET_WHEEL_DELTA_WPARAM(wp) / (double)WHEEL_DELTA));
                CurveEdited(true);
            }
            return 0;
        case WM_CONTEXTMENU: {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            if (pt.x == -1 && pt.y == -1) {  // the keyboard's menu key: at the selected point
                pt = g_eqc.selected >= 0 && g_eqc.selected < NodeCount() ? NodeAt(AreaOf(h), g_eqc.selected) : POINT{S(40), S(10)};
            } else ScreenToClient(h, &pt);
            FilterMenu(h, pt);
            return 0;
        }
    }
    return DefWindowProcW(h, msg, wp, lp);
}
}  // namespace

// Layout from the top: page buttons, the enable row with presets, the curve, the band sliders (or
// parametric filter controls next to the preamp), then the mode and profile controls.
void EqLayout(HWND h) {
    RECT rc;
    GetClientRect(h, &rc);
    int pad = S(12), header = S(50);
    MoveWindow(g_eqc.cordinalPage, pad, pad, S(180), S(28), TRUE);
    MoveWindow(g_eqc.headphonePage, pad + S(188), pad, S(180), S(28), TRUE);
    MoveWindow(g_eqc.pageHint, pad + S(382), pad + S(5), rc.right - pad * 2 - S(382), S(22), TRUE);
    if (g.headphonesWnd && GetParent(g.headphonesWnd) == h)
        MoveWindow(g.headphonesWnd, (rc.right - S(690)) / 2, header, S(690), rc.bottom - header, TRUE);
    const int row = header + pad;
    MoveWindow(g_eqc.enable, pad, row + S(2), S(18), S(20), TRUE);
    MoveWindow(g_eqc.label, pad + S(22), row + S(4), S(148), S(18), TRUE);
    MoveWindow(g_eqc.reset, rc.right - pad - S(66), row, S(66), S(26), TRUE);
    MoveWindow(g_eqc.savePreset, rc.right - pad - S(66) - S(6) - S(68), row, S(68), S(26), TRUE);
    MoveWindow(g_eqc.preset, rc.right - pad - S(66) - S(6) - S(68) - S(6) - S(162), row + S(1), S(162), S(300), TRUE);
    MoveWindow(g_eqc.autoPreamp, rc.right - pad - S(66) - S(6) - S(68) - S(6) - S(162) - S(6) - S(104), row, S(104), S(26), TRUE);
    const int graphTop = row + S(36), graphHeight = S(150);
    MoveWindow(g_eqc.graph, pad, graphTop, rc.right - pad * 2, graphHeight, TRUE);
    int top = graphTop + graphHeight + S(8), colW = (rc.right - pad * 2) / (kEqBands + 2);
    int bottom = rc.bottom - S(178);
    for (int i = 0; i <= kEqBands; ++i) {
        int x = pad + (i == 0 ? 0 : (i + 1) * colW);
        MoveWindow(g_eqc.values[i], x, top, colW, S(18), TRUE);
        MoveWindow(g_eqc.sliders[i], x + (colW - S(30)) / 2, top + S(20), S(30), std::max(S(40), bottom - top - S(48)), TRUE);
        MoveWindow(g_eqc.names[i], x, bottom - S(26), colW, S(18), TRUE);
    }
    // Parametric controls occupy the area to the right of the Preamp slider.
    const int px = pad + colW + S(16), pright = rc.right - pad;
    const int typeW = S(104), delW = S(64), addW = S(64), onW = S(44), flLabelW = S(40), gap = S(6);
    const int filterW = std::max(S(120), pright - px - flLabelW - onW - addW - delW - typeW - gap * 5);
    int py = top + S(2);
    MoveWindow(g_eqc.pFilterLabel, px, py + S(4), flLabelW, S(18), TRUE);
    int cx = px + flLabelW + gap;
    MoveWindow(g_eqc.pFilter, cx, py, filterW, S(240), TRUE);
    cx += filterW + gap;
    MoveWindow(g_eqc.pOn, cx, py + S(2), onW, S(22), TRUE);
    cx += onW + gap;
    MoveWindow(g_eqc.pAdd, cx, py, addW, S(24), TRUE);
    cx += addW + gap;
    MoveWindow(g_eqc.pDel, cx, py, delW, S(24), TRUE);
    cx += delW + gap;
    MoveWindow(g_eqc.pType, cx, py, typeW, S(140), TRUE);

    const int lblW = S(72), editW = S(64), unitW = S(24);
    const int sldX = px + lblW + gap, sldW = std::max(S(80), pright - sldX - editW - unitW - gap * 2);
    const int editX = sldX + sldW + gap, unitX = editX + editW + S(4);
    const int rowStep = std::min(S(38), std::max(S(30), (bottom - top - S(34)) / 3));
    py += S(34);
    MoveWindow(g_eqc.pFreqLabel, px, py + S(4), lblW, S(18), TRUE);
    MoveWindow(g_eqc.pFreq, sldX, py, sldW, S(26), TRUE);
    MoveWindow(g_eqc.pFreqEdit, editX, py + S(2), editW, S(22), TRUE);
    MoveWindow(g_eqc.pFreqUnit, unitX, py + S(4), unitW, S(18), TRUE);
    py += rowStep;
    MoveWindow(g_eqc.pGainLabel, px, py + S(4), lblW, S(18), TRUE);
    MoveWindow(g_eqc.pGain, sldX, py, sldW, S(26), TRUE);
    MoveWindow(g_eqc.pGainEdit, editX, py + S(2), editW, S(22), TRUE);
    MoveWindow(g_eqc.pGainUnit, unitX, py + S(4), unitW, S(18), TRUE);
    py += rowStep;
    MoveWindow(g_eqc.pQLabel, px, py + S(4), lblW, S(18), TRUE);
    MoveWindow(g_eqc.pQ, sldX, py, sldW, S(26), TRUE);
    MoveWindow(g_eqc.pQEdit, editX, py + S(2), editW, S(22), TRUE);

    MoveWindow(g_eqc.parametric, pad, bottom + S(6), S(150), S(24), TRUE);
    MoveWindow(g_eqc.crossfeed, pad + S(160), bottom + S(6), S(200), S(24), TRUE);
    MoveWindow(g_eqc.apply, rc.right - pad - S(125), bottom + S(4), S(125), S(28), TRUE);
    MoveWindow(g_eqc.import, rc.right - pad - S(125) - S(8) - S(140), bottom + S(4), S(140), S(28), TRUE);
    MoveWindow(g_eqc.hint, pad, bottom + S(40), rc.right - 2 * pad, S(48), TRUE);
    MoveWindow(g_eqc.text, pad, bottom + S(92), rc.right - 2 * pad, rc.bottom - pad - bottom - S(92), TRUE);
}

static bool ParseEditFloat(HWND edit, double& out) {
    wchar_t buf[32]{};
    GetWindowTextW(edit, buf, (int)std::size(buf));
    wchar_t* end = nullptr;
    double v = wcstod(buf, &end);
    if (end == buf || !std::isfinite(v)) return false;
    while (*end == L' ' || *end == L'\t') ++end;
    if (*end != L'\0') return false;
    out = v;
    return true;
}

LRESULT CALLBACK EqProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE: {
            auto make = [&](const wchar_t* cls, const wchar_t* text, DWORD style, int id) {
                HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, h, (HMENU)(INT_PTR)id,
                                         g.inst, nullptr);
                SendMessageW(c, WM_SETFONT, (WPARAM)g.font, TRUE);
                return c;
            };
            // Registered here rather than at startup, so every way of creating the window has it.
            WNDCLASSW graphClass{};
            graphClass.style = CS_DBLCLKS;
            graphClass.hInstance = g.inst;
            graphClass.lpszClassName = kEqGraphClass;
            graphClass.lpfnWndProc = GraphProc;
            graphClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            RegisterClassW(&graphClass);
            g_eqc.headphones = false;
            g_eqc.selected = -1;
            g_eqc.hovered = -1;
            g_eqc.dragging = false;
            g_eqc.syncing = false;
            g_eqc.cordinalPage = make(WC_BUTTONW, L"cordinal EQ", BS_AUTORADIOBUTTON | BS_PUSHLIKE | WS_GROUP | WS_TABSTOP,
                                      IDC_EQ_CORDINAL_PAGE);
            g_eqc.headphonePage = make(WC_BUTTONW, L"Headphone EQ", BS_AUTORADIOBUTTON | BS_PUSHLIKE | WS_TABSTOP,
                                       IDC_EQ_HEADPHONE_PAGE);
            g_eqc.pageHint = make(WC_STATICW, L"Switch panels: Ctrl+Tab", SS_LEFT, IDC_EQ_PAGE_HINT);
            Button_SetCheck(g_eqc.cordinalPage, BST_CHECKED);
            g_eqc.enable = make(WC_BUTTONW, L"", BS_AUTOCHECKBOX | WS_GROUP | WS_TABSTOP, IDC_EQ_ENABLE);
            g_eqc.label = make(WC_STATICW, L"Enable equalizer", SS_LEFT | SS_NOTIFY, IDC_EQ_LABEL);
            g_eqc.autoPreamp = make(WC_BUTTONW, L"Auto preamp", BS_PUSHBUTTON | WS_TABSTOP, IDC_EQ_AUTO_PREAMP);
            g_eqc.preset = make(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, IDC_EQ_PRESET);
            PopulateEqPresets();
            g_eqc.savePreset = make(WC_BUTTONW, L"Save...", BS_PUSHBUTTON | WS_TABSTOP, IDC_EQ_SAVE_PRESET);
            g_eqc.reset = make(WC_BUTTONW, L"Reset", BS_PUSHBUTTON | WS_TABSTOP, IDC_EQ_RESET);
            g_eqc.graph = make(kEqGraphClass, L"EQ curve", WS_TABSTOP, IDC_EQ_GRAPH);
            g_eqc.parametric = make(WC_BUTTONW, L"Parametric EQ", BS_AUTOCHECKBOX | WS_TABSTOP, IDC_EQ_PARAMETRIC);
            g_eqc.crossfeed = make(WC_BUTTONW, L"Headphone crossfeed", BS_AUTOCHECKBOX | WS_TABSTOP, IDC_EQ_CROSSFEED);
            g_eqc.import = make(WC_BUTTONW, L"Import AutoEq...", BS_PUSHBUTTON | WS_TABSTOP, IDC_EQ_IMPORT);
            g_eqc.apply = make(WC_BUTTONW, L"Apply profile", BS_PUSHBUTTON | WS_TABSTOP, IDC_EQ_APPLY);
            g_eqc.hint = make(WC_STATICW, L"", SS_LEFT, IDC_EQ_HINT);
            g_eqc.text = make(WC_EDITW, L"", WS_BORDER | WS_VSCROLL | WS_HSCROLL | ES_MULTILINE | ES_AUTOVSCROLL |
                             ES_AUTOHSCROLL | ES_WANTRETURN | WS_TABSTOP, IDC_EQ_TEXT);
            SendMessageW(g_eqc.text, EM_SETLIMITTEXT, 65536, 0);
            for (int i = 0; i <= kEqBands; ++i) {
                g_eqc.sliders[i] = make(TRACKBAR_CLASSW, L"", TBS_VERT | TBS_BOTH | TBS_AUTOTICKS | WS_TABSTOP, IDC_EQ_SLIDER0 + i);
                SendMessageW(g_eqc.sliders[i], TBM_SETRANGE, FALSE, MAKELPARAM(0, i ? 48 : 168));
                SendMessageW(g_eqc.sliders[i], TBM_SETTICFREQ, 6, 0);
                SendMessageW(g_eqc.sliders[i], TBM_SETPAGESIZE, 0, 2);
                wchar_t name[16];
                if (i == 0) wcscpy_s(name, L"Preamp");
                else if (kEqFrequencies[i - 1] >= 1000) swprintf_s(name, L"%gk", kEqFrequencies[i - 1] / 1000);
                else swprintf_s(name, L"%g", kEqFrequencies[i - 1]);
                g_eqc.names[i] = make(WC_STATICW, name, SS_CENTER | SS_NOTIFY, 0);
                g_eqc.values[i] = make(WC_STATICW, L"", SS_CENTER | SS_NOTIFY, 0);
            }
            // Parametric filter editor controls (hidden in graphic mode).
            g_eqc.pFilterLabel = make(WC_STATICW, L"Filter", SS_LEFT, 0);
            g_eqc.pFilter = make(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, IDC_EQ_P_FILTER);
            g_eqc.pOn = make(WC_BUTTONW, L"On", BS_AUTOCHECKBOX | WS_TABSTOP, IDC_EQ_P_ON);
            g_eqc.pAdd = make(WC_BUTTONW, L"+ Add", BS_PUSHBUTTON | WS_TABSTOP, IDC_EQ_P_ADD);
            g_eqc.pDel = make(WC_BUTTONW, L"Delete", BS_PUSHBUTTON | WS_TABSTOP, IDC_EQ_P_DEL);
            g_eqc.pType = make(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_TABSTOP, IDC_EQ_P_TYPE);
            for (const wchar_t* name : {L"Peak", L"Low shelf", L"High shelf"})
                SendMessageW(g_eqc.pType, CB_ADDSTRING, 0, (LPARAM)name);
            g_eqc.pFreqLabel = make(WC_STATICW, L"Frequency", SS_LEFT, 0);
            g_eqc.pFreq = make(TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_NOTICKS | WS_TABSTOP, IDC_EQ_P_FREQ);
            SendMessageW(g_eqc.pFreq, TBM_SETRANGE, FALSE, MAKELPARAM(0, kParamFreqSteps));
            SendMessageW(g_eqc.pFreq, TBM_SETPAGESIZE, 0, 40);
            g_eqc.pFreqEdit = make(WC_EDITW, L"", WS_BORDER | ES_RIGHT | ES_AUTOHSCROLL | WS_TABSTOP, IDC_EQ_P_FREQ_EDIT);
            g_eqc.pFreqUnit = make(WC_STATICW, L"Hz", SS_LEFT, 0);
            g_eqc.pGainLabel = make(WC_STATICW, L"Gain", SS_LEFT, 0);
            g_eqc.pGain = make(TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_NOTICKS | WS_TABSTOP, IDC_EQ_P_GAIN);
            SendMessageW(g_eqc.pGain, TBM_SETRANGE, FALSE, MAKELPARAM(0, kParamGainSteps));
            SendMessageW(g_eqc.pGain, TBM_SETPAGESIZE, 0, 10);
            g_eqc.pGainEdit = make(WC_EDITW, L"", WS_BORDER | ES_RIGHT | ES_AUTOHSCROLL | WS_TABSTOP, IDC_EQ_P_GAIN_EDIT);
            g_eqc.pGainUnit = make(WC_STATICW, L"dB", SS_LEFT, 0);
            g_eqc.pQLabel = make(WC_STATICW, L"Q (width)", SS_LEFT, 0);
            g_eqc.pQ = make(TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_NOTICKS | WS_TABSTOP, IDC_EQ_P_Q);
            SendMessageW(g_eqc.pQ, TBM_SETRANGE, FALSE, MAKELPARAM(0, kParamQSteps));
            SendMessageW(g_eqc.pQ, TBM_SETPAGESIZE, 0, 40);
            g_eqc.pQEdit = make(WC_EDITW, L"", WS_BORDER | ES_RIGHT | ES_AUTOHSCROLL | WS_TABSTOP, IDC_EQ_P_Q_EDIT);

            ApplyWindowTheme(h, P());
            ThemeEqControls();
            EqSync();
            ProfileToEditor();
            return 0;
        }
        case WM_SIZE:
            EqLayout(h);
            return 0;
        case WM_ERASEBKGND: {
            RECT rc;
            GetClientRect(h, &rc);
            FillRect((HDC)wp, &rc, g.surfaceBrush);
            return 1;
        }
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN: {
            HDC dc = (HDC)wp;
            SetTextColor(dc, TextColor());
            SetBkColor(dc, SurfaceColor());
            return (LRESULT)g.surfaceBrush;
        }
        case WM_CTLCOLORLISTBOX:
        case WM_CTLCOLOREDIT:
            return FieldControlColor((HDC)wp);
        case WM_VSCROLL: {
            // Band sliders span +/-12 dB; the preamp spans +24..-60 dB for headphone profiles.
            // Touching any slider enables the EQ; saving waits for TB_ENDTRACK to avoid a write
            // per tick.
            HWND src = (HWND)lp;
            for (int i = 0; i <= kEqBands; ++i)
                if (src == g_eqc.sliders[i]) {
                    int pos = (int)SendMessageW(src, TBM_GETPOS, 0, 0);
                    *EqValue(i) = (i ? 12.0f : 24.0f) - pos / 2.0f;
                    if (i) g_eqc.selected = i - 1;
                    g.eq.enabled = true;
                    EqApply();
                    if (i == 0) ProfileToEditor();
                    if (LOWORD(wp) == TB_ENDTRACK) SaveEq();
                }
            return 0;
        }
        case WM_HSCROLL: {
            if (!g.eq.parametric || g_eqc.selected < 0 || g_eqc.selected >= g.eq.filterCount) return 0;
            HWND src = (HWND)lp;
            EqFilter& f = g.eq.filters[g_eqc.selected];
            const int pos = (int)SendMessageW(src, TBM_GETPOS, 0, 0);
            if (src == g_eqc.pFreq) f.frequency = RoundHz(PosToFreq(pos));
            else if (src == g_eqc.pGain) f.gain = (float)RoundTo(PosToGain(pos), 0.1);
            else if (src == g_eqc.pQ) f.q = (float)std::clamp(RoundTo(PosToQ(pos), 0.01), 0.1, 30.0);
            else return 0;
            CurveEdited(LOWORD(wp) == TB_ENDTRACK);
            return 0;
        }
        case WM_COMMAND: {
            const HWND src = (HWND)lp;
            if (HIWORD(wp) == STN_DBLCLK) {
                for (int i = 0; i <= kEqBands; ++i)
                    if (src == g_eqc.values[i] || src == g_eqc.names[i]) {
                        *EqValue(i) = 0;
                        if (i) g_eqc.selected = i - 1;
                        CurveEdited(true);
                        return 0;
                    }
            }
            switch (LOWORD(wp)) {
                case IDC_EQ_CORDINAL_PAGE:
                case IDC_EQ_HEADPHONE_PAGE:
                    SelectEqPage(LOWORD(wp) == IDC_EQ_HEADPHONE_PAGE);
                    break;
                case IDCANCEL:
                    DestroyWindow(h);
                    break;
                case IDC_EQ_IMPORT:
                    ImportAutoEq();
                    break;
                case IDC_EQ_APPLY: {
                    int length = GetWindowTextLengthW(g_eqc.text);
                    std::wstring text(length + 1, L'\0');
                    GetWindowTextW(g_eqc.text, text.data(), length + 1);
                    text.resize(length);
                    ApplyProfile(ToUtf8(text));
                    break;
                }
                case IDC_EQ_AUTO_PREAMP:
                    AutoPreamp();
                    break;
                case IDC_EQ_PARAMETRIC:
                    g.eq.parametric = Button_GetCheck(g_eqc.parametric) == BST_CHECKED;
                    g_eqc.selected = g.eq.parametric && g.eq.filterCount > 0 ? 0 : -1;
                    if (g.eq.parametric && !g.eq.filterCount) {
                        // Start from the graphic curve as the filters it already runs as, so switching
                        // keeps the sound; a flat curve starts with one flat filter to drag.
                        const auto gains = GraphicFilterGains(g.eq.gains, EqRate());
                        for (int i = 0; i < kEqBands; ++i)
                            if (g.eq.enabled && std::fabs(gains[i]) >= 0.01f)
                                g.eq.filters[g.eq.filterCount++] = {EqFilterType::Peak, kEqFrequencies[i],
                                                                    (float)RoundTo(gains[i], 0.01), kGraphicQ, true};
                        if (!g.eq.filterCount) {
                            g.eq.filters[0] = {};
                            g.eq.filterCount = 1;
                        }
                        g_eqc.selected = 0;
                        ProfileToEditor();
                    }
                    EqApply();
                    SaveEq();
                    break;
                case IDC_EQ_CROSSFEED:
                    g.eq.crossfeed = Button_GetCheck(g_eqc.crossfeed) == BST_CHECKED;
                    EqApply();
                    SaveEq();
                    break;
                case IDC_EQ_ENABLE:
                    g.eq.enabled = Button_GetCheck(g_eqc.enable) == BST_CHECKED;
                    EqApply();
                    SaveEq();
                    break;
                case IDC_EQ_LABEL:
                    if (HIWORD(wp) == STN_CLICKED) {
                        g.eq.enabled = !g.eq.enabled;
                        EqApply();
                        SaveEq();
                    }
                    break;
                case IDC_EQ_RESET:
                    g.eq.preamp = 0;
                    g.eq.gains.fill(0);
                    g.eq.parametric = false;
                    g.eq.filterCount = 0;
                    g_eqc.selected = -1;
                    EqApply();
                    ProfileToEditor();
                    SaveEq();
                    break;
                case IDC_EQ_SAVE_PRESET: {
                    std::wstring name = g_eqc.lastPresetName;
                    if (PromptPresetName(h, name)) SaveCurrentEqPreset(std::move(name));
                    break;
                }
                case IDC_EQ_PRESET:
                    // Combo layout: [0] "Presets...", [1..custom] saved custom presets,
                    // then built-in presets, then pack presets, then optional "Delete saved preset...".
                    if (HIWORD(wp) == CBN_SELCHANGE) {
                        const int sel = (int)SendMessageW(g_eqc.preset, CB_GETCURSEL, 0, 0);
                        const int customCount = (int)g.customEqPresets.size();
                        const int builtIn = (int)EqPresets().size();
                        auto packs = PackPresets();
                        const int packCount = (int)packs.size();
                        SendMessageW(g_eqc.preset, CB_SETCURSEL, 0, 0);
                        if (sel >= 1 && sel <= customCount) {
                            const auto& saved = g.customEqPresets[sel - 1];
                            g.eq = saved.eq;
                            g.eq.enabled = true;
                            g_eqc.lastPresetName = saved.name;
                            g_eqc.selected = g.eq.parametric && g.eq.filterCount > 0 ? 0 : -1;
                            EqApply();
                            ProfileToEditor();
                            SaveEq();
                        } else if (sel > customCount && sel <= customCount + builtIn + packCount) {
                            const int idx = sel - 1 - customCount;
                            static_assert(std::tuple_size_v<decltype(PackPreset::gains)> == kEqBands);
                            g.eq.gains = idx < builtIn ? EqPresets()[idx].gains : packs[idx - builtIn]->gains;
                            g.eq.parametric = false;
                            g.eq.enabled = true;
                            EqApply();
                            ProfileToEditor();
                            SaveEq();
                        } else if (customCount > 0 && sel == customCount + builtIn + packCount + 1) {
                            DeleteSavedEqPresetMenu(h);
                        }
                    }
                    break;
                case IDC_EQ_P_FILTER:
                    if (HIWORD(wp) == CBN_SELCHANGE && !g_eqc.syncing) {
                        int sel = (int)SendMessageW(g_eqc.pFilter, CB_GETCURSEL, 0, 0);
                        if (sel >= 0 && sel < g.eq.filterCount) {
                            g_eqc.selected = sel;
                            EqSync();
                        }
                    }
                    break;
                case IDC_EQ_P_ADD: {
                    double hz = 1000;
                    if (g_eqc.selected >= 0 && g_eqc.selected < g.eq.filterCount) {
                        const double cur = g.eq.filters[g_eqc.selected].frequency;
                        hz = cur < 8000 ? cur * 2.0 : cur * 0.5;
                    }
                    if (AddFilter(std::clamp(hz, kGraphLow, kGraphHigh), 0)) CurveEdited(true);
                    break;
                }
                case IDC_EQ_P_DEL:
                    if (g_eqc.selected >= 0 && g_eqc.selected < g.eq.filterCount) {
                        DeleteFilter(g_eqc.selected);
                        CurveEdited(true);
                    }
                    break;
                case IDC_EQ_P_ON:
                    if (!g_eqc.syncing && g_eqc.selected >= 0 && g_eqc.selected < g.eq.filterCount) {
                        g.eq.filters[g_eqc.selected].enabled = Button_GetCheck(g_eqc.pOn) == BST_CHECKED;
                        CurveEdited(true);
                    }
                    break;
                case IDC_EQ_P_TYPE:
                    if (HIWORD(wp) == CBN_SELCHANGE && !g_eqc.syncing && g_eqc.selected >= 0 && g_eqc.selected < g.eq.filterCount) {
                        int sel = (int)SendMessageW(g_eqc.pType, CB_GETCURSEL, 0, 0);
                        if (sel >= 0 && sel <= 2) {
                            g.eq.filters[g_eqc.selected].type = (EqFilterType)sel;
                            CurveEdited(true);
                        }
                    }
                    break;
                case IDC_EQ_P_FREQ_EDIT:
                case IDC_EQ_P_GAIN_EDIT:
                case IDC_EQ_P_Q_EDIT:
                    if (!g_eqc.syncing && g_eqc.selected >= 0 && g_eqc.selected < g.eq.filterCount) {
                        if (HIWORD(wp) == EN_CHANGE) {
                            double v = 0;
                            if (ParseEditFloat(src, v)) {
                                EqFilter& f = g.eq.filters[g_eqc.selected];
                                bool ok = false;
                                if (LOWORD(wp) == IDC_EQ_P_FREQ_EDIT && v >= 1 && v <= 96000) { f.frequency = (float)v; ok = true; }
                                else if (LOWORD(wp) == IDC_EQ_P_GAIN_EDIT && v >= -40 && v <= 40) { f.gain = (float)v; ok = true; }
                                else if (LOWORD(wp) == IDC_EQ_P_Q_EDIT && v >= 0.05 && v <= 100) { f.q = (float)v; ok = true; }
                                if (ok) {
                                    g.eq.enabled = true;
                                    g.engine.SetEq(g.eq);
                                    Button_SetCheck(g_eqc.enable, BST_CHECKED);
                                    SyncParametricControls(src);
                                    UpdateEqHint();
                                    if (g_eqc.graph) InvalidateRect(g_eqc.graph, nullptr, FALSE);
                                }
                            }
                        } else if (HIWORD(wp) == EN_KILLFOCUS) {
                            CurveEdited(true);
                        }
                    }
                    break;
            }
            return 0;
        }
        case WM_NOTIFY: {
            auto* hdr = reinterpret_cast<NMHDR*>(lp);
            if (hdr->code == NM_CUSTOMDRAW) return DrawTrackbar(reinterpret_cast<NMCUSTOMDRAW*>(lp));
            return 0;
        }
        case WM_KEYDOWN:
            if (wp == VK_ESCAPE) DestroyWindow(h);
            return 0;
        case WM_CLOSE:
            DestroyWindow(h);
            return 0;
        case WM_DESTROY:
            SaveEq();
            g.eqWnd = nullptr;
            g_eqc.graph = nullptr;
            return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

void ThemeEqControls() {
    for (HWND c : {g_eqc.enable, g_eqc.savePreset, g_eqc.reset, g_eqc.autoPreamp, g_eqc.parametric, g_eqc.crossfeed, g_eqc.import,
                  g_eqc.apply, g_eqc.text, g_eqc.cordinalPage, g_eqc.headphonePage,
                  g_eqc.pOn, g_eqc.pAdd, g_eqc.pDel, g_eqc.pFreqEdit, g_eqc.pGainEdit, g_eqc.pQEdit})
        if (c) ApplyControlTheme(c, g.dark);
    for (HWND c : {g_eqc.preset, g_eqc.pFilter, g_eqc.pType})
        if (c) SetWindowTheme(c, g.dark ? L"DarkMode_CFD" : L"Explorer", nullptr);
    if (g_eqc.graph) InvalidateRect(g_eqc.graph, nullptr, FALSE);
}

// Creates the equalizer window if it does not exist (single instance via g.eqWnd), centered over the
// main window; otherwise brings an existing one forward.
void ShowEqualizer() {
    if (g.eqWnd) {
        SetForegroundWindow(g.eqWnd);
        return;
    }
    RECT r{0, 0, S(740), S(640)};
    AdjustWindowRectExForDpi(&r, WS_CAPTION | WS_SYSMENU, FALSE, WS_EX_TOOLWINDOW, g.dpi);
    RECT owner;
    GetWindowRect(g.hwnd, &owner);
    int w = r.right - r.left, h = r.bottom - r.top;
    MONITORINFO monitor{sizeof(monitor)};
    GetMonitorInfoW(MonitorFromWindow(g.hwnd, MONITOR_DEFAULTTONEAREST), &monitor);
    int x = std::max((int)monitor.rcWork.left, std::min((int)(owner.left + (owner.right - owner.left - w) / 2),
                                                     (int)monitor.rcWork.right - w));
    int y = std::max((int)monitor.rcWork.top, std::min((int)owner.top + S(60), (int)monitor.rcWork.bottom - h));
    g.eqWnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_CONTROLPARENT, kEqClass, L"Equalizer",
                              WS_CAPTION | WS_SYSMENU | WS_POPUP | WS_CLIPCHILDREN,
                              x, y, w, h, g.hwnd, nullptr,
                              g.inst, nullptr);
    ShowWindow(g.eqWnd, SW_SHOW);
    EqDeviceSync(false);
}

}  // namespace app
