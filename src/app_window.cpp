// Route native window messages to the application features.
#include "app.h"
#include "app_keys.h"
#include "app_apollo.h"
#include "app_packs.h"
#include "app_shelf.h"
#include "app_search_online.h"
#include "app_web.h"
#include "app_editions.h"
#include "app_helpers.h"
#include "app_discover.h"
#include "app_foobar.h"
#include "app_spotify.h"
#include "app_mystery.h"
#include "memory_report.h"

namespace app {

namespace {
struct PlayerView {
    HWND frame, content, focus;
    int minW, minH;
    bool panel;
    PlayerView* previous;
};
PlayerView* currentView = nullptr;

void SizeView(PlayerView& v) {
    RECT r{};
    GetClientRect(g.hwnd, &r);
    const int w = v.panel ? std::min<int>(r.right, S(v.minW + 20)) : r.right;
    SetWindowPos(v.frame, nullptr, r.right - w, 0, w, r.bottom, SWP_NOACTIVATE | SWP_NOZORDER);
    if (!v.content) return;
    // Keep fixed-size editors reachable in compact windows and at high display scales.
    int header = S(34);
    for (int pass = 0; pass < 2; ++pass) {
        GetClientRect(v.frame, &r);
        SCROLLINFO si{sizeof(si), SIF_PAGE | SIF_RANGE, 0, S(v.minW) - 1, (UINT)r.right};
        SetScrollInfo(v.frame, SB_HORZ, &si, TRUE);
        si.nMax = S(v.minH) - 1;
        si.nPage = (UINT)std::max<int>(1, r.bottom - header);
        SetScrollInfo(v.frame, SB_VERT, &si, TRUE);
    }
    MoveWindow(v.content, -GetScrollPos(v.frame, SB_HORZ), header - GetScrollPos(v.frame, SB_VERT),
               std::max<int>(S(v.minW), r.right), std::max<int>(S(v.minH), r.bottom - header), TRUE);
    MoveWindow(GetDlgItem(v.frame, 1), 0, 0, r.right, header, TRUE);
}

LRESULT CALLBACK ViewProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    auto v = reinterpret_cast<PlayerView*>(GetWindowLongPtrW(h, GWLP_USERDATA));
    if (!v) return DefWindowProcW(h, msg, wp, lp);
    switch (msg) {
        case WM_DRAWITEM: {
            auto di = reinterpret_cast<DRAWITEMSTRUCT*>(lp);
            RECT r = di->rcItem;
            FillSolid(di->hDC, r, Ref(di->itemState & ODS_SELECTED ? P().hover : P().surface));
            FillSolid(di->hDC, {0, r.bottom - 1, r.right, r.bottom}, Ref(P().border));
            SetBkMode(di->hDC, TRANSPARENT);
            SetTextColor(di->hDC, Ref(P().accent));
            auto font = SelectObject(di->hDC, g.font);
            r.left = S(16);
            DrawTextW(di->hDC, L"\x2039  Back", -1, &r, DT_LEFT | DT_SINGLELINE | DT_VCENTER);
            r.left = S(92);
            r.right -= S(16);
            SetTextColor(di->hDC, TextColor());
            SelectObject(di->hDC, g.fontBold);
            DrawTextW(di->hDC, WindowText(h).c_str(), -1, &r, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
            SelectObject(di->hDC, font);
            return TRUE;
        }
        case WM_COMMAND:
            if (LOWORD(wp) != 1) break;
            [[fallthrough]];
        case WM_CLOSE:
            if (v->content) SendMessageW(v->content, WM_CLOSE, 0, 0);
            return 0;
        case WM_HSCROLL:
        case WM_VSCROLL: {
            int bar = msg == WM_VSCROLL ? SB_VERT : SB_HORZ;
            SCROLLINFO si{sizeof(si), SIF_ALL};
            GetScrollInfo(h, bar, &si);
            int step = LOWORD(wp) < SB_PAGEUP ? S(28) : (int)si.nPage;
            if (LOWORD(wp) <= SB_PAGEDOWN) si.nPos += (wp & 1) ? step : -step;
            else if (LOWORD(wp) == SB_THUMBTRACK) si.nPos = si.nTrackPos;
            SetScrollPos(h, bar, si.nPos, TRUE);
            SizeView(*v);
            return 0;
        }
        case WM_PARENTNOTIFY:
            if (LOWORD(wp) == WM_DESTROY && (HWND)lp == v->content) {
                v->content = nullptr;
                ShowWindow(h, SW_HIDE);
                PostMessageW(h, WM_APP + 1, 0, 0);
                if (v == currentView && IsWindowVisible(v->focus)) SetFocus(v->focus);
            }
            return 0;
        case WM_APP + 1:
            DestroyWindow(h);
            return 0;
        case WM_NCDESTROY: {
            for (auto link = &currentView; *link; link = &(*link)->previous) {
                if (*link != v) continue;
                *link = v->previous;
                break;
            }
            delete v;
            break;
        }
    }
    return DefWindowProcW(h, msg, wp, lp);
}
}  // namespace

// Existing controls such as the seek bar repaint on timers even while covered.
void RaisePlayerLayer(HWND layer) {
    BringWindowToTop(layer);
    for (HWND h = GetWindow(layer, GW_HWNDNEXT); h; h = GetWindow(h, GW_HWNDNEXT)) {
        LONG_PTR style = GetWindowLongPtrW(h, GWL_STYLE);
        if (!(style & WS_CLIPSIBLINGS)) SetWindowLongPtrW(h, GWL_STYLE, style | WS_CLIPSIBLINGS);
    }
}

void FocusPlayerView(HWND content) {
    HWND frame = GetParent(content);
    if (!frame || GetParent(frame) != g.hwnd) return;
    auto v = reinterpret_cast<PlayerView*>(GetWindowLongPtrW(frame, GWLP_USERDATA));
    if (!v || v->content != content) return;
    if (v != currentView) {
        for (auto link = &currentView; *link; link = &(*link)->previous) {
            if (*link != v) continue;
            for (auto above = currentView; above != v; above = above->previous)
                if (IsChild(frame, above->focus)) above->focus = v->focus;
            *link = v->previous;
            v->previous = currentView;
            currentView = v;
            v->focus = GetFocus();
            break;
        }
    }
    RaisePlayerLayer(frame);
    SetFocus(content);
}

HWND OpenPlayerView(const wchar_t* cls, const wchar_t* title, int minW, int minH, bool panel, void* summary) {
    RegisterAppClass(L"CordinalView", ViewProc);
    HWND frame = CreateWindowExW(0, L"CordinalView", title, WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
                                 0, 0, 0, 0, g.hwnd, nullptr, g.inst, nullptr);
    if (!frame) return nullptr;
    auto v = new PlayerView{frame, nullptr, GetFocus(), minW, minH, panel, currentView};
    currentView = v;
    SetWindowLongPtrW(frame, GWLP_USERDATA, (LONG_PTR)v);
    SizeView(*v);
    HWND back = CreateWindowExW(0, WC_BUTTONW, L"Back", WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
                                0, 0, 0, 0, frame, (HMENU)1, g.inst, nullptr);
    v->content = CreateWindowExW(WS_EX_CONTROLPARENT, cls, title, WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
                                 0, S(34), S(minW), S(minH), frame, nullptr, g.inst, summary);
    if (!v->content) { DestroyWindow(frame); return nullptr; }
    SetWindowPos(back, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    SizeView(*v);
    ShowWindow(frame, SW_SHOWNA);
    ShowWindow(v->content, SW_SHOWNA);
    if (summary) RaisePlayerLayer(frame);
    else FocusPlayerView(v->content);
    return v->content;
}

void SizePlayerViews() {
    for (auto v = currentView; v; v = v->previous)
        if (v->content) SizeView(*v);
    SizeLeanPanel();
}

bool PlayerViewKey(MSG* msg) {
    if (msg->message != WM_KEYDOWN || msg->wParam != VK_ESCAPE) return false;
    if ((msg->hwnd == UpNextPanel() || msg->hwnd == GetDlgItem(g.hwnd, IDC_LYRICS)) && !GetCapture())
        return LeanPanelCommand(IDCANCEL);
    for (auto v = currentView; v; v = v->previous) {
        if (v->content && (msg->hwnd == v->content || IsChild(v->frame, msg->hwnd))) {
            if (SendMessageW(msg->hwnd, WM_GETDLGCODE, VK_ESCAPE, (LPARAM)msg) & DLGC_WANTALLKEYS)
                return false;
            SendMessageW(v->frame, WM_CLOSE, 0, 0);
            return true;
        }
    }
    return false;
}

// WM_DPICHANGED: rebuild fonts, rescale the stored column widths by the DPI ratio and
// adopt the rect Windows suggests. Art is reloaded because its pixel size is DPI-based.
void MainDpiChanged(HWND hwnd, WPARAM wp, LPARAM lp) {
    EndRename(true);
    g.dpi = HIWORD(wp);
    CreateFonts();
    ApplyFonts();
    FitListColumns();  // the saved widths are at 96 DPI
    auto* r = reinterpret_cast<RECT*>(lp);
    SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
    g.artFor = kNone;
    LoadArtFor(g.playing);
    LibViewDpiChanged();
    TaskbarDpiChanged();
    TrayDpiChanged();
    Layout();
}

// WM_NOTIFY dispatch by source control; returns the handler's result, or 0 if none.
LRESULT MainNotify(LPARAM lp) {
    auto* hdr = reinterpret_cast<NMHDR*>(lp);
    if (hdr->hwndFrom == g.list) return OnListNotify(hdr);
    for (int i = 0; i < 3; ++i)
        if (hdr->hwndFrom == g.panes[i].list) return OnBrowserNotify(i, hdr);
    if (hdr->hwndFrom == g.tabs && hdr->code == TCN_SELCHANGE) ActivatePlaylist(PlaylistOfTab(TabCtrl_GetCurSel(g.tabs)));
    if ((hdr->hwndFrom == g.seek || hdr->hwndFrom == g.volume) && hdr->code == NM_CUSTOMDRAW)
        return DrawTrackbar(reinterpret_cast<NMCUSTOMDRAW*>(lp));
    return 0;
}

// WM_HSCROLL for the seek and volume trackbars. Seek positions are in per-mille of the
// current track, so seconds = pos/1000 * duration. A thumb drag previews the time and
// seeks once on TB_ENDTRACK; a channel click seeks immediately.
void MainScroll(WPARAM wp, LPARAM lp) {
    HWND src = (HWND)lp;
    int code = LOWORD(wp);
    if (src == g.volume) {
        SetVolumePercent((int)SendMessageW(g.volume, TBM_GETPOS, 0, 0));
    } else if (src == g.seek) {
        int pos = (int)SendMessageW(g.seek, TBM_GETPOS, 0, 0);
        double target = pos / 1000.0 * CurrentDuration();
        if (code == TB_THUMBTRACK) {
            g.seeking = true;
            ShowPlaybackTime(target, CurrentDuration());
        } else if (code == TB_ENDTRACK) {
            if (g.seeking) RequestSeek(target);  // the drag is over: the one seek it causes
            g.seeking = false;
        } else {
            RequestSeek(target);
        }
    }
}

// WM_DRAWITEM for the owner-drawn controls: library view buttons, toolbar buttons and
// the three status-bar parts (part 1 may hold the clickable status chips).
bool DrawMainItem(LPARAM lp) {
    auto* di = reinterpret_cast<DRAWITEMSTRUCT*>(lp);
    if (di->hwndItem == RadioTab()) { DrawRadioTab(di); return TRUE; }
    if (di->hwndItem == OnlineBrowseTab()) { DrawOnlineBrowseTab(di); return TRUE; }
    if (di->hwndItem == ShelfTab()) { DrawShelfTab(di); return TRUE; }
    if (di->CtlType == ODT_BUTTON && di->CtlID >= IDC_VIEW0 && di->CtlID < IDC_VIEW0 + kViewButtons) {
        DrawViewButton(di);
        return TRUE;
    }
    if (di->CtlType == ODT_BUTTON) {
        DrawToolbarButton(di);
        return TRUE;
    }
    if (di->hwndItem == g.status && ApolloMode()) {
        ApolloDrawStatusPart(di);
        return TRUE;
    }
    if (di->hwndItem == g.status) {
        int part = (int)di->itemData;
        FillSolid(di->hDC, di->rcItem, SurfaceColor());
        // Hairline separator between parts.
        if (part > 0)
            FillSolid(di->hDC, {di->rcItem.left, di->rcItem.top + S(3), di->rcItem.left + 1, di->rcItem.bottom - S(3)},
                      Ref(P().border));
        SetBkMode(di->hDC, TRANSPARENT);
        // Same regular font in both themes so status length/layout never
        // shifts when toggling dark mode; only the color differs.
        bool primary = part == 0;
        SetTextColor(di->hDC, FoobarMode() ? Ref(0xC0C0C0) : primary ? TextColor() : SubColor());
        RECT r = di->rcItem;
        r.left += S(6);
        r.right -= S(4);
        const std::wstring& text = StatusPartText(part, di->hDC, r.right - r.left);
        if (part == 1 && !g.statusItems.empty()) {
            DrawStatusItems(di->hDC, r);
            return TRUE;
        }
        DrawTextW(di->hDC, text.c_str(), (int)text.size(), &r, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        return TRUE;
    }
    return false;
}

// What a right-click in the normal window opens the layout menu on: the player, the now playing
// line, the status bar and the window's own background.
bool IsPlayerPart(HWND h) {
    for (HWND b : g.buttons)
        if (h == b) return true;
    for (HWND p : {g.hwnd, g.seek, g.volume, g.speaker, g.time, g.elapsed, g.npTitle, g.npSub, g.pointsChip, g.status})
        if (h == p) return true;
    return false;
}

// Whether a right-click on `h` opens the menu bar's menus, which only the normal window has as a bar.
// The big views' strip (seek bar, volume, buttons, times) counts as well as the panels, or a
// right-click in the middle of Big mode plus opened nothing.
bool OpensPlayerMenu(HWND h) {
    return g.size != ViewSize::Normal && (IsPlayerPart(h) || h == NowPlayingPanel() || h == UpNextPanel());
}

// WM_CONTEXTMENU routing: browser headers first, then the list header / list / tabs,
// then the compact and big-mode menus (only the normal window has a menu bar). Returns
// false to let the default menu handling run.
bool MainContextMenu(WPARAM wp, LPARAM lp) {
    POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    for (int i = 0; i < 3; ++i)
        if ((HWND)wp == ListView_GetHeader(g.panes[i].list)) {
            ShowBrowserFieldMenu(i, pt);
            return true;
        }
    if ((HWND)wp == g.header) ShowColumnMenu(pt);
    else if ((HWND)wp == g.list || (HWND)wp == g.libView) ShowListContextMenu(pt);
    else if ((HWND)wp == g.tabs) ShowTabContextMenu(pt);
    else if ((HWND)wp == g.buttons[5] && g.resumeOn) ShowSpots();  // right-click Resume: the remembered songs
    else if (ApolloContextMenu((HWND)wp, pt)) return true;  // the rebar: Apollo's options
    // The seek bar's section menu while a track plays. A mouse right-click is sent here rather than
    // posted, so the message loop's RegionMouse never sees it.
    else if ((HWND)wp == g.seek && ShowRegionMenu(pt)) return true;
    else if (CoverContextMenu((HWND)wp, pt)) return true;
    else if (OpensPlayerMenu((HWND)wp))
        ShowCompactMenu(pt);
    else if (g.size == ViewSize::Normal && IsPlayerPart((HWND)wp))
        ShowLayoutMenu(pt);  // the normal window's player and now playing line: customize them
    else return false;
    return true;
}

// The parent window's own surface around and under the child controls: background, cover art,
// theme chrome and layout strips. Callers buffer it when painting on screen.
void PaintMain(HDC dc) {
    // Resume can change the album palette between erase and paint. Refresh the exposed
    // strips around the controls with the same palette as the controls themselves.
    RECT client;
    GetClientRect(g.hwnd, &client);
    FillSolid(dc, client, SurfaceColor());
    FillRect(dc, &g.playerRect, PlayerBrush());
    if (g.size == ViewSize::Big) PaintBig(dc);
    else if (!IsRectEmpty(&g.artRect) && RectVisible(dc, &g.artRect)) PaintArt(dc);
    if (FoobarMode()) PaintFoobarChrome(dc);  // the toolbar's visualization boxes
    else if (ApolloMode()) PaintApolloChrome(dc);  // the rebar
    else if (SpotifyMode()) PaintSpotifyChrome(dc);  // left rail, top bar, bottom bar chrome
    if (g.size == ViewSize::Normal) PaintLayoutChrome(dc);  // top bars, dividers and the player's handle
}

// The main window procedure. Cross-cutting hooks (dark menu bar, taskbar/tray/platform,
// big-mode mouse) run before the switch; unmapped messages reach DefWindowProcW.
LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    constexpr UINT_PTR splitTimer = 0xF0A4;
    static bool splitPending = false;
    auto queueSplit = [&] {
        if (splitPending) return;
        splitPending = SetTimer(hwnd, splitTimer, 16, nullptr) != 0;
        if (!splitPending) Layout(true);
    };
    auto flushSplit = [&] {
        if (!splitPending) return;
        KillTimer(hwnd, splitTimer);
        splitPending = false;
        Layout(true);
    };
    LRESULT menuResult = 0;
    if (HandleDarkMenuBar(hwnd, msg, wp, lp, menuResult)) return menuResult;
    if (OnTaskbarMessage(msg) || OnTrayMessage(msg, wp, lp) || OnPlatformMessage(msg, wp, lp)) return 0;
    if (g.size == ViewSize::Big) {  // big mode's tabs and splitters (app_big.cpp)
        if (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST && msg != WM_MOUSEWHEEL && BigMouse(msg, wp, lp)) return 0;
        if (msg == WM_MOUSELEAVE || msg == WM_CAPTURECHANGED) {
            BigMouse(msg, wp, lp);
            if (msg == WM_MOUSELEAVE) LayoutMouse(msg, lp);
        }
    }
    switch (msg) {
        case WM_CREATE: CreateMainWindow(hwnd); return 0;  // builds the whole UI, once
        case WM_CHANGEUISTATE:
            if (!g.showFocusBoxes && LOWORD(wp) == UIS_CLEAR && (HIWORD(wp) & UISF_HIDEFOCUS)) {
                UINT flags = HIWORD(wp) & ~UISF_HIDEFOCUS;
                if (!flags) return 0;
                wp = MAKEWPARAM(UIS_CLEAR, flags);
            }
            break;
        case WM_SHOWWINDOW:
            if (!wp) {
                ReleaseGroupArt();
                OnlineBrowseUnloadVisuals();
                ShelfUnloadVisuals();
                SpotifyUnloadVisuals();
            } else {
                // Showing again after the tick stopped rebuilding a hidden window: catch up first,
                // so the first frame the user sees is already the new view.
                if (g.viewRevision != g_lib.Revision() && Active().IsView()) RefreshViewKeepingSelection();
                LightweightWindowShown();
            }
            break;
        case WM_SIZE:
            if (wp == SIZE_MINIMIZED && !g.closing) {
                TrimMemory();
                GiveMemoryBackSoon();
                return 0;
            }
            Layout();
            ResizeMysteryOverlay();
            // The other way back to a window the tick stopped rebuilding: restored from minimize.
            if (g.viewRevision != g_lib.Revision() && Active().IsView()) RefreshViewKeepingSelection();
            return 0;
        case WM_GETMINMAXINFO: {
            // Minimum track size, indexed by the current ViewSize.
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lp);
            const POINT mins[] = {{S(360), S(320)}, {S(640), S(360)}, {S(560), S(480)}, {S(800), S(600)}};
            mmi->ptMinTrackSize = mins[(int)g.size];
            return 0;
        }
        case WM_DPICHANGED: MainDpiChanged(hwnd, wp, lp); return 0;
        case WM_SETTINGCHANGE:
            // ImmersiveColorSet is broadcast when the OS light/dark setting changes.
            if (lp && wcscmp(reinterpret_cast<const wchar_t*>(lp), L"ImmersiveColorSet") == 0) {
                if (g.themeMode == ThemeMode::System) ApplyTheme();
                TrayThemeChanged();  // the taskbar may have switched light or dark
            }
            break;
        case WM_ERASEBKGND:
            return 1;  // WM_PAINT draws the invalid area in one buffered blit
        case WM_PRINTCLIENT:
            // PrintWindow can supply a DC without creating a normal update region.
            PaintMain((HDC)wp);
            GdiFlush();
            return 0;
        case WM_PAINT:
            if (wp) {
                PaintMain((HDC)wp);
                GdiFlush();
                return 0;
            }
            DoubleBufferedPaint(hwnd, [](HDC dc, RECT) { PaintMain(dc); });
            return 0;
        // An owner-drawn button erases with WM_CTLCOLORBTN's brush before its WM_DRAWITEM. Left to
        // DefWindowProc that is the system button face, which showed as white boxes in the view row
        // while startup kept the UI thread busy.
        case WM_CTLCOLORBTN:
        case WM_CTLCOLORSTATIC: {
            HDC dc = (HDC)wp;
            HWND ctl = (HWND)lp;
            COLORREF bg = ControlBg(ctl);
            SetBkColor(dc, bg);
            SetTextColor(dc, ctl == g.npSub || ctl == g.time || ctl == g.elapsed || ctl == g.speaker ? SubColor() : TextColor());
            return (LRESULT)(bg == SurfaceColor() ? g.surfaceBrush : PlayerBrush());
        }
        case WM_CTLCOLOREDIT:
            if ((HWND)lp == g.rename) {
                if (!FoobarMode()) return SurfaceControlColor((HDC)wp, TextColor());
                HDC dc = (HDC)wp;
                COLORREF bg = Ref(P().border);
                SetTextColor(dc, Ref(kFoobarChromeText));
                SetBkColor(dc, bg);
                SetDCBrushColor(dc, bg);
                return (LRESULT)GetStockObject(DC_BRUSH);
            }
            return FieldControlColor((HDC)wp);
        case WM_CTLCOLORLISTBOX:
            return FieldControlColor((HDC)wp);
        case WM_DRAWITEM:
            if (DrawMainItem(lp)) return TRUE;
            break;
        case WM_COMMAND:
            OnCommand(LOWORD(wp), HIWORD(wp), (HWND)lp);
            return 0;
        case WM_NOTIFY: return MainNotify(lp);
        case WM_CONTEXTMENU:
            if (MainContextMenu(wp, lp)) return 0;
            break;
        case WM_INITMENUPOPUP:
            RefreshLayoutPopup((HMENU)wp);
            UpdateMainMenu((HMENU)wp);
            return 0;
        case WM_SYSCOMMAND:
            // Alt on its own, with the normal window's menu bar hidden: its menus as a popup instead.
            if ((wp & 0xFFF0) == SC_KEYMENU && lp == 0 && g.size == ViewSize::Normal && !GetMenu(hwnd)) {
                POINT pt{0, 0};
                ClientToScreen(hwnd, &pt);
                ShowCompactMenu(pt);
                return 0;
            }
            break;
        case WM_HSCROLL: MainScroll(wp, lp); return 0;
        case WM_TIMER:
            if (wp == splitTimer) { flushSplit(); return 0; }
            if (wp == kWebTimer) { WebTick(); return 0; }
            if (HelperTimer(wp) || ArtFadeTimer(wp) || FeelTimer(wp) || CoverDiscTimer(wp)) return 0;
            if (wp == kSearchTimer) { FlushSearch(); return 0; }
            if (wp == kOnlineSearchTimer) { OnlineSearchTimer(); return 0; }
            if (wp == kSpotifySearchTimer) { SpotifySearchTimer(); return 0; }
            if (wp == kUiTimer) MainTick();
            else if (wp == kBusyTimer) BusyTick();
            else if (wp == kStripTimer) StripHoverTick();
            else if (wp == kPrefsTimer) FlushPendingPreferences();
            return 0;
        case WM_ENGINE:
            OnEngineEvent((EngineEvent)wp, (unsigned long long)lp);
            return 0;
        case WM_POWERBROADCAST:
            if (wp == PBT_APMSUSPEND) {
                g.engine.OnPowerEvent(true);
            } else if (wp == PBT_APMRESUMEAUTOMATIC || wp == PBT_APMRESUMESUSPEND) {
                g.engine.OnPowerEvent(false);
                if ((g.playing != kNone || RadioPlaying()) && !g.engine.Paused())
                    ShowMessage(L"Resumed audio output after sleep.");
            }
            return TRUE;
        case WM_APP_STARTUP: FinishStartup(hwnd); return 0;
        case WM_APP_KEYS: NumpadKeyPressed((int)wp, lp != 0); return 0;
        case WM_APP_BACKUP: OnBackupMessage(lp); return 0;
        case WM_APP_COLLECTION: OnCollectionMessage(wp, lp); return 0;
        case WM_APP_HELPER: OnHelperMessage(wp, lp); return 0;
        case WM_APP_STEAM: OnSteamDiscovery(wp, lp); return 0;
        case WM_APP_SPEAKERS: OnSpeakersFound(lp); return 0;
        case WM_APP_DISCOVER: OnDiscoverMessage(wp, lp); return 0;
        case WM_APP_ONLINE_SEARCH: OnOnlineSearchMessage(wp, lp); return 0;
        case WM_APP_ONLINE_RESOLVE: OnOnlineResolveMessage(wp, lp); return 0;
        case WM_APP_ARTIST_PLAY: OnArtistPlayMessage(wp, lp); return 0;
        case WM_APP_UNINSTALLED_GAMES: AskRemoveUninstalledGames(); return 0;
        case WM_APP_CHAPTERS_ONLINE: OnOnlineChaptersMessage(lp); return 0;
        case WM_APP_WEB: if (wp == 1) OpenWebPlayer(); else WebTick(); return 0;
        case WM_APP_IMPORT: OnImportResult(lp); return 0;
        case WM_APP_ART: OnArtResult(lp); return 0;
        case WM_APP_META: {
            auto* batch = reinterpret_cast<std::vector<TagResult>*>(lp);
            AcceptTagBatch(batch);
            RequestAlbumGrouping();
            g.dirty = true;
            g.statsDirty = true;
            // A scan's tag batches arrive every few milliseconds; a full rebuild per batch would
            // re-sort the whole library far faster than the one-second cadence the tick keeps, so
            // bulk work waits for the tick. A batch with nothing more pending (a single read, the
            // last batch of a scan) still refreshes at once.
            if (!g.filter.empty() && g.tagPending.empty() && !ScanInProgress()) RebuildView(true);
            RefreshGains();
            InvalidateRect(g.list, nullptr, FALSE);
            if (g.playing != kNone) UpdateNowPlaying();
            return 0;
        }
        case WM_APP_ORGANIZE:
            OnOrganizeDone(lp);
            return 0;
        case WM_APP_RIP:
            OnRipMessage(wp, lp);
            return 0;
        case WM_APP_CONVERT:
            OnConvertMessage(wp, lp);
            return 0;
        case WM_APP_COPY:
            OnCopyMessage(wp, lp);
            return 0;
        case WM_APP_SEND:
            OnSendToPhoneMessage(wp, lp);
            return 0;
        case WM_APP_SHELF_ART:
            OnShelfArtMessage();
            return 0;
        case WM_APP_SPOTIFY:
            OnSpotifyMessage(wp, lp);
            return 0;
        case WM_APP_IPOD:
            OnIpodMessage(wp, lp);
            return 0;
        case WM_APP_COVERFETCH:
            OnCoverFetchMessage(wp, lp);
            return 0;
        case WM_APP_GROUP_ART:
            OnGroupArt();
            return 0;
        case WM_APP_TAGWRITE:
            OnTagWriteMessage(wp, lp);
            return 0;
        case WM_APP_BROWSE: {
            MSG pending;  // one rebuild for a burst of selection changes
            while (PeekMessageW(&pending, hwnd, WM_APP_BROWSE, WM_APP_BROWSE, PM_REMOVE)) {}
            OnBrowserSelection();
            return 0;
        }
        case WM_SETCURSOR:
            if ((HWND)wp == hwnd && LOWORD(lp) == HTCLIENT && g.size == ViewSize::Big && BigSetCursor()) return TRUE;
            if ((HWND)wp == hwnd && LOWORD(lp) == HTCLIENT) {
                POINT pt;
                GetCursorPos(&pt);
                ScreenToClient(hwnd, &pt);
                if (PtInRect(&g.splitRect, pt)) {
                    SetCursor(LoadCursorW(nullptr, IDC_SIZENS));
                    return TRUE;
                }
                if (PtInRect(&g.sideSplitRect, pt)) {
                    SetCursor(LoadCursorW(nullptr, IDC_SIZEWE));
                    return TRUE;
                }
                if (CoverDiscSetCursor(pt)) return TRUE;
                if (SpotifyChromeSetCursor(pt)) return TRUE;
                if (LayoutSetCursor(pt)) return TRUE;
            }
            break;
        case WM_LBUTTONDOWN: {
            if (LayoutMouse(msg, lp)) return 0;  // the player's handle and top bars (app_custom.cpp)
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            if (CoverDiscMouse(msg, pt)) return 0;
            if (SpotifyChromeMouse(msg, pt)) return 0;
            if (PtInRect(&g.artRect, pt)) {
                if (!Resume()) {
                    if (SpotifyMode()) SpotifyOpenPlayingAlbum();
                    else RevealPlayingTrack();
                }
                return 0;
            }
            if (PtInRect(&g.sideSplitRect, pt)) {
                g.sideSplitting = true;
                static int sideSplitStartX = 0, sideSplitStartW = 300;
                (void)sideSplitStartX;
                (void)sideSplitStartW;
                SetPropW(hwnd, L"CordinalSideSplitX", (HANDLE)(INT_PTR)pt.x);
                SetPropW(hwnd, L"CordinalSideSplitW", (HANDLE)(INT_PTR)g.layout.sideWidth);
                SetCapture(hwnd);
                return 0;
            }
            if (PtInRect(&g.splitRect, pt)) {
                g.splitting = true;
                SetCapture(hwnd);
            }
            return 0;
        }
        case WM_RBUTTONDOWN:
            if (LayoutMouse(msg, lp)) return 0;
            break;
        case WM_XBUTTONDOWN:
            if (SpotifyMode()) {
                if (HIWORD(wp) == XBUTTON1 && SpotifyHandleKey(VK_LEFT, true)) return TRUE;
                if (HIWORD(wp) == XBUTTON2 && SpotifyHandleKey(VK_RIGHT, true)) return TRUE;
            }
            break;
        case WM_MOUSEMOVE:
            if (LayoutMouse(msg, lp)) return 0;
            if (CoverDiscMouse(msg, {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)})) return 0;
            SpotifyChromeMouse(msg, {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
            if (g.sideSplitting) {
                const int startX = (int)(INT_PTR)GetPropW(hwnd, L"CordinalSideSplitX");
                const int startW = (int)(INT_PTR)GetPropW(hwnd, L"CordinalSideSplitW");
                int dx = GET_X_LPARAM(lp) - startX;
                if (!g.layout.panelsLeft) dx = -dx;
                int nextW = std::clamp(startW + MulDiv(dx, 96, (int)g.dpi), 180, 480);
                if (nextW != g.layout.sideWidth) {
                    g.layout.sideWidth = nextW;
                    queueSplit();
                }
            } else if (g.splitting) {
                RECT pane;
                GetWindowRect(g.panes[0].list, &pane);
                MapWindowPoints(nullptr, hwnd, reinterpret_cast<POINT*>(&pane), 2);
                int height = std::max(60, MulDiv(GET_Y_LPARAM(lp) - pane.top, 96, (int)g.dpi));
                if (height != g.browserHeight) {
                    g.browserHeight = height;
                    queueSplit();
                }
            }
            return 0;
        case WM_LBUTTONUP:
        case WM_CAPTURECHANGED:
            if (LayoutMouse(msg, lp)) return 0;
            if (CoverDiscMouse(msg, {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)})) return 0;
            if (g.sideSplitting) {
                flushSplit();
                g.sideSplitting = false;
                RemovePropW(hwnd, L"CordinalSideSplitX");
                RemovePropW(hwnd, L"CordinalSideSplitW");
                g.defaultLayout.sideWidth = g.layout.sideWidth;
                SaveMainLayout();
                if (msg == WM_LBUTTONUP) ReleaseCapture();
            }
            if (g.splitting) {
                flushSplit();
                g.splitting = false;
                g.defaultBrowserHeight = g.browserHeight;
                SaveBrowserSettings();
                if (msg == WM_LBUTTONUP) ReleaseCapture();
            }
            return 0;
        case WM_APP_SCAN:
            OnScanResult(reinterpret_cast<ScanResult*>(lp), wp == 1);
            return 0;
        case WM_APP_RG: FinishReplayGain(wp, lp); return 0;
        case WM_DROPFILES: {
            HDROP drop = (HDROP)wp;
            UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
            std::vector<std::wstring> paths;
            for (UINT i = 0; i < count; ++i) {
                UINT len = DragQueryFileW(drop, i, nullptr, 0);
                std::wstring p(len + 1, L'\0');
                DragQueryFileW(drop, i, p.data(), len + 1);
                p.resize(len);
                paths.push_back(p);
            }
            // One picture dropped on its own is a cover for the album it lands on, not music to add.
            POINT at{};
            DragQueryPoint(drop, &at);
            if (ShelfActive() && ShelfDropFiles(drop, at)) {
                DragFinish(drop);
                return 0;
            }
            DragFinish(drop);
            if (paths.size() == 1 && IsCoverImageFile(paths[0])) {
                DropCover(paths[0], at);
                return 0;
            }
            PlaySfx(Sfx::Drop, (int)paths.size());
            AddPaths(paths, false);
            return 0;
        }
        // Paths pushed here by a second launch (see ForwardToRunningInstance). Validate
        // the tag, a whole-wchar payload and a sane 16 MB cap before trusting it.
        case WM_COPYDATA: {
            auto* cds = reinterpret_cast<COPYDATASTRUCT*>(lp);
            if (cds && cds->dwData == kCopyDataCommand && cds->lpData && cds->cbData % sizeof(wchar_t) == 0 &&
                cds->cbData <= 64 * sizeof(wchar_t)) {
                RunTransportCommand({static_cast<const wchar_t*>(cds->lpData), cds->cbData / sizeof(wchar_t)});
                return TRUE;
            }
            // A memory report for a measurement tool: a new .txt file at the given path, never
            // replacing an existing one, so the request cannot be used to overwrite anything.
            if (cds && cds->dwData == kCopyDataMemoryReport && cds->lpData && cds->cbData % sizeof(wchar_t) == 0 &&
                cds->cbData <= 32767 * sizeof(wchar_t)) {
                const std::wstring path(static_cast<const wchar_t*>(cds->lpData), cds->cbData / sizeof(wchar_t));
                const bool text = path.size() > 4 && !_wcsicmp(path.c_str() + path.size() - 4, L".txt");
                return text && path.find(L'\0') == std::wstring::npos && WriteMemoryReport(path);
            }
            if (!cds || (cds->dwData != kCopyDataPaths && cds->dwData != kCopyDataAddPaths) || !cds->lpData ||
                cds->cbData % sizeof(wchar_t) || cds->cbData > (16u << 20)) return FALSE;
            std::wstring all(static_cast<const wchar_t*>(cds->lpData), cds->cbData / sizeof(wchar_t));
            std::vector<std::wstring> paths;
            for (size_t start = 0; start < all.size();) {
                size_t end = all.find(L'\n', start);
                if (end == std::wstring::npos) end = all.size();
                if (end > start) paths.push_back(all.substr(start, end - start));
                start = end + 1;
            }
            AddPaths(paths, cds->dwData == kCopyDataPaths);
            return TRUE;
        }
        // Registered global hotkeys: 1 play/pause, 2 next, 3 previous, 4 stop.
        case WM_HOTKEY:
            switch (wp) {
                case 1: TogglePause(); break;
                case 2: Next(); break;
                case 3: Previous(); break;
                case 4: Stop(); break;
                default:
                    if (!GlobalKeyHotkey((int)wp)) PackHotkey((int)wp);  // yours, else a pack's (keys.ini)
                    break;
            }
            return 0;
        // Media keys delivered by the shell / keyboards (APPCOMMAND_*).
        case WM_APPCOMMAND:
            switch (GET_APPCOMMAND_LPARAM(lp)) {
                case APPCOMMAND_MEDIA_PLAY_PAUSE: TogglePause(); return TRUE;
                case APPCOMMAND_MEDIA_PLAY: PlayButton(); return TRUE;
                case APPCOMMAND_MEDIA_PAUSE: if (!g.engine.Paused()) TogglePause(); return TRUE;
                case APPCOMMAND_MEDIA_NEXTTRACK: Next(); return TRUE;
                case APPCOMMAND_MEDIA_PREVIOUSTRACK: Previous(); return TRUE;
                case APPCOMMAND_MEDIA_STOP: Stop(); return TRUE;
            }
            break;
        case WM_QUERYENDSESSION:
            // Windows logoff/restart does not send WM_CLOSE. Save while the controls,
            // placement and playback position are still available, even if logoff is cancelled.
            FlushSearch();
            SaveState();
            return TRUE;
        case WM_ENDSESSION:
            if (wp) {
                FinishListening(true);  // the listen in progress counts before the process goes
                StopAppWorkers(hwnd);
                // Release the engine's files before writing tag edits that waited for a playing
                // track. Stop() first records the resume position the saved session should keep.
                if (g.playing != kNone || g.playingToken || g.decodingToken || g.resumeToken) Stop();
                g.engine.Shutdown();
                std::wstring ignored;
                FlushDeferredTagWrites(ignored);
                SyncFinish();  // publishes this PC's changes before the last save
                SaveState();
                if (g.dirty) KeepUnsavedLibrary();  // no time to ask: the next start restores it
            }
            return 0;
        case WM_CLOSE: {
            // Shutdown order matters: end text edits, apply pending folder-window changes
            // (destroying it commits them), stop workers, then release the engine and write any
            // tag edit that waited for a playing file. Only then save, so the saved state
            // reflects the settled library and files. A failed save is kept or asked about
            // before the window goes. Credits the listen in progress before the engine stops.
            if (HWND lean = LeanBackWindow()) DestroyWindow(lean);
            LeaveLightweight(false);  // the size it chose goes back, so it is not saved as the startup size
            CloseMysteryOverlay();
            EndRename(true);
            FlushSearch();
            if (g.foldersWnd) DestroyWindow(g.foldersWnd);  // applies pending folder changes first
            FinishListening(true);
            StopAppWorkers(hwnd);
            if (g.playing != kNone || g.playingToken || g.decodingToken || g.resumeToken) Stop();
            g.engine.Shutdown();
            std::wstring tagError;
            FlushDeferredTagWrites(tagError);
            SyncFinish();  // publishes this PC's changes before the last save
            SaveBeforeClose();
            if (!tagError.empty()) {
                const std::wstring text =
                    L"Some tag edits for files that were playing couldn't be saved before closing:\n\n" + tagError;
                MessageBoxW(g.hwnd, text.c_str(), kAppName, MB_OK | MB_ICONWARNING);
            }
            if (g.eqWnd) DestroyWindow(g.eqWnd);
            DestroyWindow(hwnd);
            return 0;
        }
        case WM_DESTROY: DestroyMainWindow(hwnd); return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace app
