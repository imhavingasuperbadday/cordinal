// Windows and online integration: the system media controls (media keys, the volume flyout,
// lock screen, headset buttons), transport commands ("cordinal --next"), Explorer's folder
// verbs ("Play with cordinal"), the now-playing file for Linux media controls, ListenBrainz
// scrobbling and its window, the Discord status, crash reports, Steam soundtrack folders and the game-music loop
// setting.
#include "app.h"
#include "album_editions.h"
#include "backup.h"
#include "crashdump.h"
#include "customcover.h"
#include "coverupload.h"
#include "discord.h"
#include "listenbrainz.h"
#include "memory_report.h"
#include "peaks.h"
#include "smtc.h"
#include "steam.h"

#include <utility>

namespace app {

namespace {

bool g_smtc = false;       // the system media controls work; otherwise media keys are hotkeys
bool g_smtcTried = false;  // the controls are started with the first track (EnsureMediaControls)
// The media-key hotkeys and the ids the window's WM_HOTKEY handler switches on (app_window.cpp).
constexpr std::pair<int, UINT> kMediaKeys[] = {{1, VK_MEDIA_PLAY_PAUSE}, {2, VK_MEDIA_NEXT_TRACK},
                                               {3, VK_MEDIA_PREV_TRACK}, {4, VK_MEDIA_STOP}};
TrackId g_smtcTrack = kNone;
unsigned long long g_scrobbleToken = 0;
uint32_t g_scrobbleStarted = 0;
smtc::State g_smtcState = smtc::State::Closed;
ULONGLONG g_smtcTimeline = 0;
std::thread g_steamWorker;
std::atomic<bool> g_steamCancel{false};  // shared only with the discovery worker
bool g_steamAdding = false;            // UI thread: a manual request can adopt an offer in flight

void StartSteamDiscovery(bool offer) {
    if (g.closing) return;
    if (!offer) g_steamAdding = true;
    if (g_steamWorker.joinable()) return;
    g_steamAdding = !offer;
    g_steamCancel = false;
    const HWND hwnd = g.hwnd;
    auto known = offer ? std::vector<SteamSong>() : SnapshotSteamSongs(g_lib);
    const bool soundEffects = g.steamSoundEffects;
    g_steamWorker = std::thread([hwnd, offer, soundEffects, known = std::move(known)]() mutable {
        auto result = std::make_unique<SteamImport>();
        WPARAM state = offer ? 1 : 0;
        try {
            result->folders = FindSteamMusicFolders(&g_steamCancel, soundEffects);
            if (!offer && !PrepareSteamImport(*result, std::move(known), &g_steamCancel)) state |= 2;
        } catch (...) {
            state |= 2;
        }
        if (PostMessageW(hwnd, WM_APP_STEAM, state, (LPARAM)result.get())) result.release();
    });
}

// On Linux (Wine) the launcher sets CORDINAL_NOWPLAYING: what is playing is written there for its
// MPRIS bridge (media keys, playerctl, the bar's media widget), with the cover as <file>.cover.
std::wstring g_nowPlayingFile;
std::string g_nowPlaying;  // the last text written, without the position
TrackId g_nowPlayingTrack = kNone;
double g_nowPlayingPosition = 0;
ULONGLONG g_nowPlayingAt = 0;  // when that position was written

const wchar_t* const kTransportCommands[] = {L"--play-pause", L"--play", L"--pause", L"--stop", L"--next", L"--previous", L"--web"};

// A string-pool handle as UTF-8, which is what the network submission needs.
std::string Utf8(StringPool::Handle h) { return std::string(g_lib.View(h)); }

// The cover as encoded bytes, for the media flyout: a cover chosen in cordinal, the embedded art,
// else an image next to the file.
std::string CoverBytes(TrackId id) {
    std::wstring path = g_lib.Path(id), file;
    std::string image;
    if (std::wstring custom = customcover::ImageFor(path); !custom.empty() && backup::ReadBytes(custom, image, 8u << 20))
        return image;
    image.clear();
    int index = 0;
    if (SplitSubtrack(path, file, index)) path = file;
    if (ReadEmbeddedArt(path, image) && !image.empty()) return image;
    std::wstring dir = DirectoryOf(path);
    for (const wchar_t* name : {L"cover.jpg", L"folder.jpg", L"front.jpg", L"cover.png", L"folder.png", L"front.png"}) {
        HANDLE f = CreateFileW((dir + L"\\" + name).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        if (f == INVALID_HANDLE_VALUE) continue;
        LARGE_INTEGER size{};
        if (GetFileSizeEx(f, &size) && size.QuadPart > 0 && size.QuadPart < 8 * 1024 * 1024) {
            image.resize((size_t)size.QuadPart);
            DWORD read = 0;
            if (!ReadFile(f, image.data(), (DWORD)image.size(), &read, nullptr) || read != image.size()) image.clear();
        }
        CloseHandle(f);
        if (!image.empty()) return image;
    }
    return {};
}

void WriteFileReplacing(const std::wstring& path, const std::string& bytes) {
    std::wstring temp = path + L".tmp";
    HANDLE f = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    bool ok = WriteFile(f, bytes.data(), (DWORD)bytes.size(), &written, nullptr) && written == bytes.size();
    CloseHandle(f);
    if (!ok || !MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) DeleteFileW(temp.c_str());
}

std::string OneLine(std::string s) {
    std::replace(s.begin(), s.end(), '\n', ' ');
    std::replace(s.begin(), s.end(), '\r', ' ');
    return s;
}

// Rewritten when the track or play state changes, or the position strays from where playing
// would have put it (a seek); the bridge counts the position on from the file's time.
void WriteNowPlaying() {
    if (g_nowPlayingFile.empty()) return;
    bool playing = (g.playing != kNone || RadioPlaying()) && !g.engine.Paused();
    double position = g.playing == kNone && !RadioPlaying() ? 0 : g.engine.Position();
    std::string text = "status=Stopped\n";
    if (RadioPlaying()) {
        if (g_nowPlayingTrack != kNone - 1) DeleteFileW((g_nowPlayingFile + L".cover").c_str());
        g_nowPlayingTrack = kNone - 1;
        std::wstring song = RadioSongTitle();
        text = std::string("status=") + (playing ? "Playing" : "Paused") + "\nid=radio\ntitle=" +
            OneLine(ToUtf8(song.empty() ? RadioStationName() : song)) + "\nartist=" +
            OneLine(ToUtf8(song.empty() ? L"" : RadioStationName())) + "\nlength=0\n";
    } else if (g.playing != kNone) {
        const Track& t = g_lib[g.playing];
        if (g.playing != g_nowPlayingTrack) {
            std::string cover = CoverBytes(g.playing);
            if (cover.empty()) DeleteFileW((g_nowPlayingFile + L".cover").c_str());
            else WriteFileReplacing(g_nowPlayingFile + L".cover", cover);
            g_nowPlayingTrack = g.playing;
        }
        text = std::string("status=") + (playing ? "Playing" : "Paused") + "\nid=" + std::to_string(g.playing) +
               "\ntitle=" + OneLine(t.title ? Utf8(t.title) : ToUtf8(StemOf(g_lib.Str(t.file)))) +
               "\nartist=" + OneLine(Utf8(t.artist ? t.artist : t.albumArtist)) + "\nalbum=" + OneLine(Utf8(t.album)) +
               "\nalbumartist=" + OneLine(Utf8(t.albumArtist)) + "\nlength=" + std::to_string(CurrentDuration()) + "\n";
    }
    ULONGLONG now = GetTickCount64();
    double expected = g_nowPlayingPosition + (playing ? (now - g_nowPlayingAt) / 1000.0 : 0);
    if (text == g_nowPlaying && std::abs(position - expected) < 1.5) return;
    g_nowPlaying = text;
    g_nowPlayingPosition = position;
    g_nowPlayingAt = now;
    WriteFileReplacing(g_nowPlayingFile, text + "position=" + std::to_string(position) + "\n");
}

listenbrainz::Listen MakeListen(TrackId id) {
    const Track& t = g_lib[id];
    listenbrainz::Listen l;
    l.artist = Utf8(t.artist ? t.artist : t.albumArtist);
    l.title = Utf8(t.title);
    l.release = Utf8(t.album);
    l.releaseArtist = Utf8(t.albumArtist);
    l.durationMs = t.durationMs;
    l.trackNumber = t.trackNo;
    return l;
}

// ---------------------------------------------------------------------------
// ListenBrainz window

// One setup window serves every service; credentials are committed after server validation.
struct BackfillResult {
    bool ok = false;
    std::vector<migration::Statistics> stats;
    std::wstring error;
};
constexpr UINT kBackfillProgressMsg = WM_APP + 21;
constexpr UINT kBackfillDoneMsg = WM_APP + 22;

#ifndef CORDINAL_NO_SCROBBLE
bool PromptUsername(HWND owner, const wchar_t* title, const wchar_t* label, std::wstring& out) {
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
                make(WC_STATICW, (const wchar_t*)GetPropW(h, L"PromptLabel"), SS_LEFT, 0, 12, 12, 296, 20);
                s->edit = make(WC_EDITW, L"", ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, 100, 12, 36, 296, 26);
                make(WC_BUTTONW, L"OK", BS_DEFPUSHBUTTON | WS_TABSTOP, IDOK, 134, 74, 84, 28);
                make(WC_BUTTONW, L"Cancel", BS_PUSHBUTTON | WS_TABSTOP, IDCANCEL, 224, 74, 84, 28);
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
                    wchar_t buf[256]{};
                    GetWindowTextW(s->edit, buf, (int)std::size(buf));
                    *s->out = buf;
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
    RegisterAppClass(L"CordinalPromptUser", proc);
    RECT r{0, 0, S(320), S(114)};
    AdjustWindowRectExForDpi(&r, WS_CAPTION | WS_SYSMENU, FALSE, WS_EX_DLGMODALFRAME, g.dpi);
    RECT own{};
    GetWindowRect(owner, &own);
    int w = r.right - r.left, hgt = r.bottom - r.top;
    HWND dlg = CreateWindowExW(WS_EX_DLGMODALFRAME | WS_EX_CONTROLPARENT, L"CordinalPromptUser", title,
                               WS_CAPTION | WS_SYSMENU, own.left + (own.right - own.left - w) / 2,
                               own.top + (own.bottom - own.top - hgt) / 2, w, hgt, owner, nullptr, g.inst, &st);
    SetPropW(dlg, L"PromptLabel", (HANDLE)label);
    SendMessageW(dlg, WM_NULL, 0, 0);
    // Set the label text before showing (WM_CREATE already ran; update static child if needed).
    if (HWND lbl = GetWindow(dlg, GW_CHILD)) SetWindowTextW(lbl, label);
    EnableWindow(owner, FALSE);
    ShowWindow(dlg, SW_SHOW);
    SetFocus(st.edit);
    MSG msg;
    while (IsWindow(dlg) && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(dlg, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    EnableWindow(owner, TRUE);
    SetForegroundWindow(owner);
    return st.ok && !out.empty();
}

struct LbWindow {
    HWND hwnd = nullptr, service = nullptr, intro = nullptr, token = nullptr, key = nullptr, secret = nullptr,
         keyLabel = nullptr, secretLabel = nullptr, status = nullptr, connect = nullptr, disconnect = nullptr,
         account = nullptr, importBtn = nullptr, close = nullptr;
    listenbrainz::Service selected = listenbrainz::Service::ListenBrainz;
    std::wstring pendingToken, authKey, authSecret, authToken, message;
    bool checking = false, backfilling = false;
} lb;
std::thread g_backfillWorker;
std::atomic<bool> g_backfillCancel{false};

void LbStatus() {
    if (!lb.hwnd) return;
    auto s = listenbrainz::GetStatus(lb.selected);
    std::wstring text = lb.checking ? L"Contacting the service..." : lb.message;
    if (text.empty()) {
        text = listenbrainz::Enabled(lb.selected) ? (s.user.empty() ? L"Connected." : L"Connected as " + s.user + L".") :
               L"Not connected. Scrobbling is off.";
        if (listenbrainz::Paused()) text += L" Scrobbling is paused in Preferences.";
        if (s.queued) text += L" " + std::to_wstring(s.queued) + L" listens waiting.";
        if (!s.lastError.empty()) text += L" " + s.lastError + L".";
    }
    SetWindowTextW(lb.status, text.c_str());
    SetWindowTextW(lb.connect, lb.authToken.empty() ? L"&Connect" : L"&Finish sign-in");
    SetWindowTextW(lb.importBtn, lb.backfilling ? L"Cancel &import" : L"Import &history...");
    for (HWND c : {lb.connect, lb.token, lb.key, lb.secret, lb.service}) EnableWindow(c, !lb.checking && !lb.backfilling);
    EnableWindow(lb.disconnect, !lb.backfilling && (listenbrainz::Enabled(lb.selected) || lb.checking || !lb.authToken.empty()));
    EnableWindow(lb.importBtn, !lb.checking);
}
void LbService() {
    bool brainz = lb.selected == listenbrainz::Service::ListenBrainz;
    SetWindowTextW(lb.intro, brainz ?
        L"ListenBrainz keeps your listening history online. Paste your user token from its settings. "
        L"Songs are sent after half their duration or four minutes of listening." :
        L"Enter this service's application API key and secret, then Connect. Approve cordinal in your browser "
        L"and return here to Finish sign-in. Tracks must be longer than 30 seconds.");
    for (HWND c : {lb.key, lb.secret, lb.keyLabel, lb.secretLabel}) ShowWindow(c, brainz ? SW_HIDE : SW_SHOW);
    ShowWindow(lb.token, brainz ? SW_SHOW : SW_HIDE);
    SetWindowTextW(lb.account, brainz ? L"&Get user token" : L"&Get API key");
    LbStatus();
}
std::wstring LbText(HWND field) {
    wchar_t text[1024]{}; GetWindowTextW(field, text, (int)std::size(text));
    return text;
}
LRESULT CALLBACK LbProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE: {
            lb.hwnd = h;
            auto make = [&](const wchar_t* cls, const wchar_t* text, DWORD style, int id, int x, int y, int w, int ht) {
                HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style,
                    S(x), S(y), S(w), S(ht), h, (HMENU)(INT_PTR)id, g.inst, nullptr);
                SendMessageW(c, WM_SETFONT, (WPARAM)g.font, TRUE);
                ApplyControlTheme(c, g.dark);
                return c;
            };
            make(WC_STATICW, L"&Service", SS_LEFT, 0, 14, 18, 74, 22);
            lb.service = make(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, 102, 92, 14, 374, 160);
            for (auto name : {L"ListenBrainz", L"Last.fm", L"Libre.fm"}) SendMessageW(lb.service, CB_ADDSTRING, 0, (LPARAM)name);
            SendMessageW(lb.service, CB_SETCURSEL, 0, 0);
            lb.intro = make(WC_STATICW, L"", SS_LEFT | SS_NOPREFIX, 0, 14, 52, 452, 64);
            lb.token = make(WC_EDITW, L"", ES_AUTOHSCROLL | ES_PASSWORD | WS_BORDER | WS_TABSTOP, 100, 14, 124, 452, 26);
            lb.keyLabel = make(WC_STATICW, L"API &key", SS_LEFT, 0, 14, 126, 86, 22);
            lb.key = make(WC_EDITW, L"", ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, 103, 104, 122, 362, 26);
            lb.secretLabel = make(WC_STATICW, L"API &secret", SS_LEFT, 0, 14, 160, 86, 22);
            lb.secret = make(WC_EDITW, L"", ES_AUTOHSCROLL | ES_PASSWORD | WS_BORDER | WS_TABSTOP, 104, 104, 156, 362, 26);
            lb.account = make(WC_BUTTONW, L"", BS_PUSHBUTTON | WS_TABSTOP, 105, 14, 194, 132, 26);
            lb.importBtn = make(WC_BUTTONW, L"Import &history...", BS_PUSHBUTTON | WS_TABSTOP, 106, 154, 194, 142, 26);
            lb.status = make(WC_STATICW, L"", SS_LEFT | SS_NOPREFIX, 0, 14, 234, 452, 64);
            lb.connect = make(WC_BUTTONW, L"&Connect", BS_DEFPUSHBUTTON | WS_TABSTOP, IDOK, 14, 310, 124, 28);
            lb.disconnect = make(WC_BUTTONW, L"&Disconnect", BS_PUSHBUTTON | WS_TABSTOP, 101, 146, 310, 116, 28);
            lb.close = make(WC_BUTTONW, L"Close", BS_PUSHBUTTON | WS_TABSTOP, IDCANCEL, 376, 310, 90, 28);
            ApplyWindowTheme(h, P()); LbService(); return 0;
        }
        case WM_ERASEBKGND: {
            RECT rc; GetClientRect(h, &rc); FillRect((HDC)wp, &rc, g.surfaceBrush); return 1;
        }
        case WM_CTLCOLORSTATIC: return SurfaceControlColor((HDC)wp, (HWND)lp == lb.status ? SubColor() : TextColor());
        case WM_CTLCOLOREDIT: return FieldControlColor((HDC)wp);
        case WM_COMMAND:
            if (LOWORD(wp) == 102 && HIWORD(wp) == CBN_SELCHANGE) {
                listenbrainz::CancelAuthorization(lb.selected);
                lb.selected = (listenbrainz::Service)SendMessageW(lb.service, CB_GETCURSEL, 0, 0);
                lb.checking = false; lb.pendingToken.clear(); lb.authKey.clear(); lb.authSecret.clear();
                lb.authToken.clear(); lb.message.clear();
                for (HWND c : {lb.token, lb.key, lb.secret}) SetWindowTextW(c, L"");
                LbService();
            } else if (LOWORD(wp) == IDOK && !lb.checking) {
                lb.message.clear();
                if (lb.selected == listenbrainz::Service::ListenBrainz) {
                    lb.pendingToken = LbText(lb.token);
                    if (lb.pendingToken.empty()) { SetFocus(lb.token); return 0; }
                    lb.checking = true; listenbrainz::Validate(lb.pendingToken);
                } else {
                    if (lb.authToken.empty()) { lb.authKey = LbText(lb.key); lb.authSecret = LbText(lb.secret); }
                    if (lb.authKey.empty() || lb.authSecret.empty()) {
                        lb.message = L"Enter the API key and secret from this service first."; LbStatus(); return 0;
                    }
                    lb.checking = true;
                    listenbrainz::Authorize(lb.selected, lb.authKey, lb.authSecret, lb.authToken);
                }
                LbStatus();
            } else if (LOWORD(wp) == 101) {
                listenbrainz::CancelAuthorization(lb.selected);
                bool saved = listenbrainz::SetToken(L"", lb.selected);
                lb.checking = false; lb.pendingToken.clear(); lb.authToken.clear(); lb.authKey.clear(); lb.authSecret.clear();
                for (HWND c : {lb.token, lb.key, lb.secret}) SetWindowTextW(c, L"");
                lb.message = saved ? L"Disconnected. Scrobbling is off." : L"Could not remove the saved connection.";
                LbStatus();
            } else if (LOWORD(wp) == 105) {
                const wchar_t* url = lb.selected == listenbrainz::Service::ListenBrainz ? L"https://listenbrainz.org/settings/" :
                    lb.selected == listenbrainz::Service::LastFm ? L"https://www.last.fm/api/account/create" : L"https://libre.fm/api-keys.php";
                ShellExecuteW(h, L"open", url, nullptr, nullptr, SW_SHOWNORMAL);
            } else if (LOWORD(wp) == 106) {
                if (lb.backfilling) {
                    g_backfillCancel = true;
                    lb.message = L"Cancelling history import...";
                    LbStatus();
                    return 0;
                }
                auto st = listenbrainz::GetStatus(lb.selected);
                std::wstring user = st.user;
                std::wstring apiKey = lb.selected == listenbrainz::Service::ListenBrainz ? L"" : listenbrainz::StoredApiKey(lb.selected);
                if (apiKey.empty() && lb.selected != listenbrainz::Service::ListenBrainz) apiKey = LbText(lb.key);
                if (lb.selected != listenbrainz::Service::ListenBrainz && apiKey.empty()) {
                    lb.message = L"Connect this service or enter its API key first.";
                    LbStatus();
                    return 0;
                }
                if (user.empty() && !PromptUsername(h, L"Import listening history", L"Username to import from:", user))
                    return 0;
                if (g_backfillWorker.joinable()) g_backfillWorker.join();
                g_backfillCancel = false;
                lb.backfilling = true;
                lb.message = L"Fetching listening history...";
                LbStatus();
                listenbrainz::Service svc = lb.selected;
                HWND dlg = h;
                g_backfillWorker = std::thread([dlg, svc, user, apiKey] {
                    auto* res = new BackfillResult{};
                    res->ok = listenbrainz::FetchHistory(
                        svc, user, apiKey, g_backfillCancel, res->stats, res->error,
                        [dlg](size_t pages, size_t listens) {
                            PostMessageW(dlg, kBackfillProgressMsg, (WPARAM)pages, (LPARAM)listens);
                        });
                    if (!PostMessageW(dlg, kBackfillDoneMsg, 0, (LPARAM)res)) delete res;
                });
            } else if (LOWORD(wp) == IDCANCEL) DestroyWindow(h);
            return 0;
        case kBackfillProgressMsg:
            if (lb.backfilling) {
                lb.message = L"Fetched " + std::to_wstring((size_t)lp) + L" listens (page " +
                             std::to_wstring((size_t)wp) + L")...";
                LbStatus();
            }
            return 0;
        case kBackfillDoneMsg: {
            std::unique_ptr<BackfillResult> res((BackfillResult*)lp);
            if (g_backfillWorker.joinable()) g_backfillWorker.join();
            lb.backfilling = false;
            if (!res->ok) {
                lb.message = res->error;
                LbStatus();
                return 0;
            }
            if (res->stats.empty()) {
                lb.message = L"No listening history found for that account.";
                LbStatus();
                return 0;
            }
            migration::ImportBundle bundle;
            bundle.statistics = std::move(res->stats);
            DestroyWindow(h);
            PreviewImportedStatistics(L"Listening history", std::move(bundle));
            return 0;
        }
        case WM_CLOSE: DestroyWindow(h); return 0;
        case WM_NCDESTROY:
            g_backfillCancel = true;
            if (g_backfillWorker.joinable()) g_backfillWorker.join();
            listenbrainz::CancelAuthorization(lb.selected); lb = LbWindow{}; return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}
#endif  // !CORDINAL_NO_SCROBBLE

}  // namespace

// Falls back to the data directory when the known folder is unavailable. CoTaskMemFree is required
// even when the call fails.
// even when the call fails.
std::wstring LocalCacheDir(const wchar_t* name) {
    PWSTR local = nullptr;
    std::wstring dir = g.dataDir + L"\\" + name;
    if (GetEnvironmentVariableW(L"CORDINAL_DATA", nullptr, 0)) return dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local))) dir = std::wstring(local) + L"\\cordinal\\" + name;
    CoTaskMemFree(local);
    return dir;
}

#ifndef CORDINAL_NO_SCROBBLE
bool ListenBrainzDialogMessage(MSG* msg) { return lb.hwnd && IsDialogMessageW(lb.hwnd, msg); }

void ShowListenBrainz() {
    if (lb.hwnd) {
        SetForegroundWindow(lb.hwnd);
        return;
    }
    RegisterAppClass(L"CordinalListenBrainz", LbProc);
    RECT r{0, 0, S(480), S(352)};
    AdjustWindowRectExForDpi(&r, WS_CAPTION | WS_SYSMENU, FALSE, WS_EX_DLGMODALFRAME, g.dpi);
    RECT owner;
    GetWindowRect(g.hwnd, &owner);
    int w = r.right - r.left, hgt = r.bottom - r.top;
    CreateWindowExW(WS_EX_DLGMODALFRAME | WS_EX_CONTROLPARENT, L"CordinalListenBrainz", L"Scrobbling",
                    WS_CAPTION | WS_SYSMENU, owner.left + (owner.right - owner.left - w) / 2, owner.top + S(100), w, hgt, g.hwnd,
                    nullptr, g.inst, nullptr);
    ShowWindow(lb.hwnd, SW_SHOW);
    SetFocus(lb.token);
}
#else
bool ListenBrainzDialogMessage(MSG*) { return false; }
void ShowListenBrainz() {}
#endif

// ---------------------------------------------------------------------------
// Explorer folder menu

namespace {

// Right-clicking a folder is how Apollo played one, and it is still the shortest path from a
// folder to sound. The verbs live under HKCU\Software\Classes: per user, no elevation, and
// Explorer honours them exactly like machine-wide ones.
constexpr wchar_t kPlayVerb[] = L"Directory\\shell\\Cordinal.Play";
constexpr wchar_t kAddVerb[] = L"Directory\\shell\\Cordinal.Add";
constexpr wchar_t kBackgroundVerb[] = L"Directory\\Background\\shell\\Cordinal.Play";
constexpr wchar_t kPlayLabel[] = L"Play with cordinal";
constexpr wchar_t kAddLabel[] = L"Add to cordinal";

// This executable's own path: the verbs must start the same build the user is running, even
// though cordinal is portable and moves.
std::wstring ExePath() {
    std::wstring exe(32768, L'\0');
    DWORD n = GetModuleFileNameW(nullptr, exe.data(), (DWORD)exe.size());
    exe.resize(n && n < exe.size() ? n : 0);
    return exe;
}

std::wstring QuotedExe() { return L"\"" + ExePath() + L"\""; }

bool WriteValue(HKEY key, const wchar_t* name, const std::wstring& value) {
    return RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
                          (DWORD)((value.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
}

// One verb: its label, the icon Explorer shows and the command it runs.
bool WriteVerb(const wchar_t* base, const wchar_t* subkey, const wchar_t* label, const std::wstring& command) {
    const std::wstring path = std::wstring(base) + L"\\" + subkey;
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) !=
        ERROR_SUCCESS)
        return false;
    const bool labelled = WriteValue(key, nullptr, label) && WriteValue(key, L"Icon", QuotedExe() + L",0");
    RegCloseKey(key);
    if (!labelled) return false;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, (path + L"\\command").c_str(), 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key,
                        nullptr) != ERROR_SUCCESS)
        return false;
    const bool written = WriteValue(key, nullptr, command);
    RegCloseKey(key);
    return written;
}

// A verb's command line, or empty when the key or value is missing.
std::wstring ReadCommand(const wchar_t* base, const wchar_t* subkey) {
    const std::wstring path = std::wstring(base) + L"\\" + subkey + L"\\command";
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) return {};
    wchar_t value[2048]{};
    DWORD size = sizeof(value), type = 0;
    const LSTATUS status = RegQueryValueExW(key, nullptr, nullptr, &type, reinterpret_cast<BYTE*>(value), &size);
    RegCloseKey(key);
    return status == ERROR_SUCCESS && type == REG_SZ ? std::wstring(value) : std::wstring();
}

// Removes a verb and everything under it. A key that is already gone counts as removed.
bool DeleteVerb(const wchar_t* base, const wchar_t* subkey) {
    const std::wstring path = std::wstring(base) + L"\\" + subkey;
    const LSTATUS status = RegDeleteTreeW(HKEY_CURRENT_USER, path.c_str());
    return status == ERROR_SUCCESS || status == ERROR_FILE_NOT_FOUND;
}

std::wstring BackgroundCommand() { return QuotedExe() + L" \"%V\""; }

// The first quoted token of a verb command is the program it starts.
bool CommandRunsThisExe(const std::wstring& command) {
    if (command.size() < 2 || command[0] != L'\"') return false;
    const size_t end = command.find(L'\"', 1);
    if (end == std::wstring::npos) return false;
    return _wcsicmp(command.substr(1, end - 1).c_str(), ExePath().c_str()) == 0;
}

}  // namespace

std::wstring ExplorerPlayCommand() { return QuotedExe() + L" \"%1\""; }
std::wstring ExplorerAddCommand() { return QuotedExe() + L" --add \"%1\""; }

bool InstallExplorerMenu(const wchar_t* base) {
    return WriteVerb(base, kPlayVerb, kPlayLabel, ExplorerPlayCommand()) &&
           WriteVerb(base, kAddVerb, kAddLabel, ExplorerAddCommand()) &&
           WriteVerb(base, kBackgroundVerb, kPlayLabel, BackgroundCommand());
}

bool RemoveExplorerMenu(const wchar_t* base) {
    const bool play = DeleteVerb(base, kPlayVerb), add = DeleteVerb(base, kAddVerb),
               background = DeleteVerb(base, kBackgroundVerb);
    return play && add && background;
}

bool ExplorerMenuInstalled(const wchar_t* base) {
    return ReadCommand(base, kPlayVerb) == ExplorerPlayCommand() &&
           ReadCommand(base, kAddVerb) == ExplorerAddCommand() &&
           ReadCommand(base, kBackgroundVerb) == BackgroundCommand();
}

// A live change from Preferences: the value already says what the user wants.
void ApplyExplorerMenu() {
    if (g.explorerMenu) InstallExplorerMenu();
    else RemoveExplorerMenu();
}

// Startup. Re-registering is what keeps the verbs pointing at this build after the folder is
// moved, and a disabled menu is only cleaned up when it is ours: another portable copy may have
// registered its own path.
void EnsureExplorerMenu() {
    if (g.explorerMenu) {
        if (!ExplorerMenuInstalled()) InstallExplorerMenu();
    } else if (CommandRunsThisExe(ReadCommand(kExplorerBase, kPlayVerb))) {
        RemoveExplorerMenu();
    }
}

// ---------------------------------------------------------------------------

// Crash dumps go in the local cache: they are machine-specific, not part of the user's data.
void InstallCrashReports() { InstallCrashHandler(LocalCacheDir(L"crashes")); }

// The system media controls (the flyout, the lock screen and the media keys routed through them)
// activate Windows' WinRT media stack, which holds about 0.4 MB of private pages and heap in every
// session whether or not anything plays (docs/memory.md, "Media controls started with the first
// track"). They start with the first track that has something to report. Until then the media-key
// hotkeys registered at startup handle the same keys, and WM_APPCOMMAND still does when the window
// has the focus, so nothing is lost: before the first track the flyout had nothing to show.
void EnsureMediaControls() {
    if (g_smtcTried) return;
    g_smtcTried = true;
    g_smtc = smtc::Init(g.hwnd, WM_APP_SMTC);
    ReportMediaControls(g_smtc);
    if (!g_smtc) return;  // older systems keep the hotkeys, as before
    for (const auto& key : kMediaKeys) UnregisterHotKey(g.hwnd, key.first);
}

// Startup: media keys (the controls themselves start with the first track), scrobbling, peaks and
// the repeat count, then the one-time crash notice and Steam soundtrack offer.
void InitPlatform(HWND hwnd) {
    for (const auto& key : kMediaKeys) RegisterHotKey(hwnd, key.first, MOD_NOREPEAT, key.second);
    ReportMediaControls(false);
    EnsureExplorerMenu();  // the folder verbs follow the preference and this build's path
    wchar_t nowPlaying[MAX_PATH * 4];
    DWORD n = GetEnvironmentVariableW(L"CORDINAL_NOWPLAYING", nowPlaying, (DWORD)std::size(nowPlaying));
    if (n && n < std::size(nowPlaying)) g_nowPlayingFile = nowPlaying;
    listenbrainz::Start(g.dataDir, hwnd, WM_APP_LISTENBRAINZ);
    StartPeaks(hwnd, WM_APP_PEAKS, LocalCacheDir(L"peaks"));
    std::wstring dump;
    if (TakeNewCrashDump(dump)) {
        ShowMessage(L"cordinal closed unexpectedly last time. A crash report was saved in " + DirectoryOf(dump) + L".");
    } else if (!IniInt(L"Library", L"SteamOffered", 0)) {
        // Once: point out bought soundtracks that Steam keeps outside the music folder.
        StartSteamDiscovery(true);
    }
}

// Mirrors InitPlatform: stops each subsystem in the reverse order it was set up.
void ShutdownPlatform() {
    if (g_smtc) smtc::Shutdown();
    g_smtc = false;
    for (const auto& key : kMediaKeys) UnregisterHotKey(g.hwnd, key.first);
    if (!g_nowPlayingFile.empty()) {  // tells the bridge cordinal has closed
        DeleteFileW(g_nowPlayingFile.c_str());
        DeleteFileW((g_nowPlayingFile + L".cover").c_str());
    }
    listenbrainz::Stop();
    StopPeaks();
}

#ifndef CORDINAL_NO_SCROBBLE
// Library > Add Steam soundtracks: appends every uncovered Steam soundtrack folder, then rescans.
void AddSteamSoundtracks() {
    StartSteamDiscovery(false);
    if (!g.closing) ShowMessage(L"Looking for Steam soundtracks...");
}

bool SteamDiscoveryRunning() { return g_steamWorker.joinable(); }

void CancelSteamDiscovery() {
    if (!SteamDiscoveryRunning()) return;
    g_steamCancel = true;
    ShowMessage(L"Cancelling the soundtrack search...");
}

// Apply the result on the UI thread, comparing with the current watched folders in case the
// user edited them while discovery was running. A cancelled search never saves partial roots.
void OnSteamDiscovery(WPARAM state, LPARAM lp) {
    std::unique_ptr<SteamImport> result(reinterpret_cast<SteamImport*>(lp));
    if (g_steamWorker.joinable()) g_steamWorker.join();
    const bool adding = g_steamAdding;
    g_steamAdding = false;
    if (!result || g.closing) return;
    if (g_steamCancel || (state & 2)) {
        if (adding) ShowMessage(g_steamCancel ? L"Soundtrack search cancelled." : L"Couldn't search for Steam soundtracks.");
        return;
    }
    if (adding && (state & 1)) { StartSteamDiscovery(false); return; }
    auto folders = result->folders;
    std::erase_if(folders, [](const std::wstring& f) {
        return std::any_of(g.libraryFolders.begin(), g.libraryFolders.end(), [&](const std::wstring& l) {
            return PathIsUnder(f, l) || _wcsicmp(f.c_str(), l.c_str()) == 0;
        });
    });
    if (!adding) {
        if (!folders.empty()) {
            ShowMessage(L"Found Steam soundtracks: Library \x25B8 Add Steam soundtracks adds them to your library.");
            IniWrite(L"Library", L"SteamOffered", L"1");
        }
        return;
    }
    int formats = IDNO;
    if (result->multipleFormats) {
        formats = MessageBoxW(g.hwnd,
            L"Steam soundtracks include more than one audio format.\n\n"
            L"Keep a copy of each song in every format?\n\n"
            L"Yes keeps each format. No keeps one copy, preferring songs already in your Library.\n"
            L"Cancel leaves the Library unchanged.", L"Add Steam soundtracks",
            MB_YESNOCANCEL | MB_ICONQUESTION | MB_DEFBUTTON2);
        if (formats != IDYES && formats != IDNO) return;
    }
    const size_t skipped = SkipSteamDuplicates(g_lib, *result, formats == IDYES);
    g.dirty = true;
    g.compactPending = true;
    RebuildView(true);
    int added = 0;
    for (const std::wstring& f : folders) {
        g.libraryFolders.push_back(f);
        ++added;
    }
    IniWrite(L"Library", L"SteamOffered", L"1");
    if (!added) {
        StartScanner();
        ShowMessage(skipped ? L"Skipped " + std::to_wstring(skipped) + L" duplicate Steam tracks."
                            : L"No Steam soundtracks found that aren't in the library already.");
        return;
    }
    SaveLibrarySettings();
    StartScanner();
    ShowMessage(L"Added " + std::to_wstring(added) + (added == 1 ? L" Steam soundtrack folder" : L" Steam soundtrack folders") +
                L" to the library. Skipped " + std::to_wstring(skipped) + L" duplicate tracks.");
}

void StopSteamDiscovery() {
    g_steamCancel = true;
    if (g_steamWorker.joinable()) g_steamWorker.join();
    g_steamAdding = false;
    MSG pending;
    while (PeekMessageW(&pending, g.hwnd, WM_APP_STEAM, WM_APP_STEAM, PM_REMOVE))
        delete reinterpret_cast<SteamImport*>(pending.lParam);
}
#else
void AddSteamSoundtracks() {}
bool SteamDiscoveryRunning() { return false; }
void CancelSteamDiscovery() {}
void OnSteamDiscovery(WPARAM, LPARAM) {}
void StopSteamDiscovery() {}
#endif

// Player > Loop: 0-3 repeats of the current track, applied with an 8 s crossfade.
void SetLoops(int count) {
    g.loops = std::clamp(count, 0, 3);
    g.engine.SetLoops(g.loops, 8.0);
    IniWrite(L"Player", L"Loops", std::to_wstring(g.loops));
}

// The playing track changed (or its tags): the flyout and "playing now" follow.
void PlatformTrackChanged() {
    if (RadioPlaying()) {
        static std::wstring station, title;
        std::wstring currentStation = RadioStationName(), currentTitle = RadioSongTitle();
        if (g_smtcTrack != kNone - 1 || station != currentStation || title != currentTitle) {
            station = std::move(currentStation); title = std::move(currentTitle);
            EnsureMediaControls();
            if (g_smtc) smtc::SetMetadata(title.empty() ? station : title, title.empty() ? L"" : station, L"", {});
        }
        g_smtcTrack = kNone - 1;
        return;
    }
    if (g.playing == g_smtcTrack && g.playingToken == g_scrobbleToken) return;
    g_scrobbleToken = g.playingToken;
    g_scrobbleStarted = g.playing == kNone ? 0 : UnixNow();
    g_smtcTrack = g.playing;
    if (g.playing == kNone) return;
    const Track& t = g_lib[g.playing];
    // The cover is the now-playing pane's decoded copy, re-encoded small by the art worker. Until it
    // arrives the flyout shows none, and PlatformArtChanged adds it.
    EnsureMediaControls();
    if (g_smtc)
        smtc::SetMetadata(t.title ? g_lib.Str(t.title) : StemOf(g_lib.Str(t.file)), g_lib.Str(t.artist ? t.artist : t.albumArtist),
                          g_lib.Str(t.album), g.artFor == g.playing ? g.artJpeg : std::string());
    listenbrainz::PlayingNow(MakeListen(g.playing));
}

void PlatformArtChanged() {
    if (g_smtc && !RadioPlaying() && g.playing != kNone && g.artFor == g.playing) smtc::SetCover(g.artJpeg);
}

// The Discord status follows a new track or a pause at once, and checks for a seek once a second. Off, it costs
// one comparison.
void DiscordTick() {
#ifndef CORDINAL_NO_SCROBBLE
    static unsigned long long token = 0;
    static bool paused = false;
    static ULONGLONG checked = 0;
    if (!discord::Available() || discord::Mode() == discord::Show::Off) return;
    discord::NowPlaying now;
    now.radio = RadioPlaying();
    now.active = now.radio || g.playing != kNone;
    now.paused = now.active && g.engine.Paused();
    ULONGLONG tick = GetTickCount64();
    if (token == g.playingToken && paused == now.paused && tick - checked < 1000) return;
    token = g.playingToken;
    paused = now.paused;
    checked = tick;
    if (now.radio) {
        now.title = ToUtf8(RadioSongTitle());
        now.artist = ToUtf8(RadioStationName());
    } else if (now.active) {
        const Track& t = g_lib[g.playing];
        now.title = t.title ? Utf8(t.title) : ToUtf8(StemOf(g_lib.Str(t.file)));
        now.artist = Utf8(t.artist ? t.artist : t.albumArtist);
        now.album = Utf8(t.album);
        now.albumArtist = Utf8(t.albumArtist);
        if (const AlbumEdition* edition = AlbumEditionForTrack(g.playing)) now.release = edition->musicBrainzRelease;
        now.path = g_lib.Path(g.playing);  // the track's custom cover, when it has one
        // The cover the pane shows, re-encoded small by the art worker: only copied when it may be uploaded.
        if (coverupload::HostEnabled() && g.artFor == g.playing) now.cover = g.artJpeg;
        now.position = g.engine.Position();
        now.duration = CurrentDuration();
        now.rate = g.speed * g.tempo;
        discord::SetChapter(now, PlayingChapters());
    }
    discord::Update(now);
#endif
}

// With every status update: play state at once, the timeline once a second.
void PlatformTick() {
    WriteNowPlaying();
    DiscordTick();
    if (!g_smtc) return;
    smtc::State s = g.playing == kNone && !RadioPlaying() ? smtc::State::Stopped : g.engine.Paused() ? smtc::State::Paused : smtc::State::Playing;
    if (s != g_smtcState) {
        g_smtcState = s;
        smtc::SetState(s);
        g_smtcTimeline = 0;
    }
    ULONGLONG now = GetTickCount64();
    if (g.playing != kNone && now - g_smtcTimeline >= 1000) {
        g_smtcTimeline = now;
        smtc::SetTimeline(g.engine.Position(), CurrentDuration());
    }
}

// A counted play carries its start time; a paired browser supplies its own credited interval.
void PlatformCountedPlay(TrackId id, uint32_t when, double seconds, bool local) {
    if (id >= g_lib.Count()) return;
    listenbrainz::Listen l = MakeListen(id);
    l.listenedAt = local && g_smtcTrack == id && g_scrobbleStarted ? g_scrobbleStarted :
        when > seconds ? when - (uint32_t)seconds : 1;
    listenbrainz::Submit(l);
}

// `--add` is Explorer's "Add to cordinal": the paths that follow join the active playlist and
// playback stays where it is. Removed here so no later reader treats it as a path.
bool TakeAddSwitch(std::vector<std::wstring>& args) {
    const size_t before = args.size();
    std::erase(args, L"--add");
    return args.size() != before;
}

bool TakeSafeModeSwitch(std::vector<std::wstring>& args) {
    return std::erase_if(args, [](const std::wstring& a) {
        return !_wcsicmp(a.c_str(), L"--safe") || !_wcsicmp(a.c_str(), L"--safe-mode");
    }) > 0;
}

// "cordinal --next" and the like control a running cordinal (Linux media keys use them); with
// none running they do nothing. Anything else on the command line is not a transport command.
std::optional<int> ForwardTransportCommand(const std::vector<std::wstring>& args) {
    if (args.size() != 1 || std::find(std::begin(kTransportCommands), std::end(kTransportCommands), args[0]) == std::end(kTransportCommands))
        return std::nullopt;
    HWND other = FindWindowW(kClassName, nullptr);
    if (!other) return args[0] == L"--web" ? std::nullopt : std::optional<int>(1);
    COPYDATASTRUCT cds{kCopyDataCommand, (DWORD)(args[0].size() * sizeof(wchar_t)), (void*)args[0].data()};
    DWORD_PTR result = 0;
    return SendMessageTimeoutW(other, WM_COPYDATA, 0, (LPARAM)&cds, SMTO_ABORTIFHUNG, 5000, &result) && result ? 0 : 1;
}

void RunTransportCommand(std::wstring_view command) {
    bool playing = (g.playing != kNone || RadioPlaying()) && !g.engine.Paused();
    if (command == L"--play-pause" || (command == L"--play" && !playing) || (command == L"--pause" && playing)) TogglePause();
    else if (command == L"--stop") Stop();
    else if (command == L"--next") Next();
    else if (command == L"--previous") Previous();
    else if (command == L"--web") OpenWebPlayer();
}

// Routes the platform's window messages; returns true when consumed.
bool OnPlatformMessage(UINT msg, WPARAM wp, LPARAM lp) {
#ifdef CORDINAL_NO_SCROBBLE
    (void)lp;
#endif
    if (msg == WM_APP_SMTC) {
        switch ((smtc::Button)wp) {
            case smtc::Button::Play: if ((g.playing == kNone && !RadioPlaying()) || g.engine.Paused()) TogglePause(); break;
            case smtc::Button::Pause: if ((g.playing != kNone || RadioPlaying()) && !g.engine.Paused()) TogglePause(); break;
            case smtc::Button::Stop: Stop(); break;
            case smtc::Button::Next: Next(); break;
            case smtc::Button::Previous: Previous(); break;
        }
        return true;
    }
#ifndef CORDINAL_NO_SCROBBLE
    if (msg == WM_APP_LISTENBRAINZ) {
        auto service = (listenbrainz::Service)((wp >> 4) & 3);
        unsigned result = (unsigned)wp % 16;
        std::unique_ptr<std::wstring> value(reinterpret_cast<std::wstring*>(lp));
        if (result == listenbrainz::kStatusChanged && lb.selected == service) lb.message.clear();
        if (listenbrainz::CurrentResult(wp) && lb.hwnd && lb.selected == service && result != listenbrainz::kStatusChanged && lb.checking) {
            lb.checking = false;
            if (result == 4 && value) {
                lb.authToken = *value;
                auto url = listenbrainz::AuthorizationUrl(service, lb.authKey, lb.authToken);
                ShellExecuteW(lb.hwnd, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                lb.message = L"Approve access in your browser, then choose Finish sign-in.";
            } else if ((result == 1 || result == 5) && value) {
                bool saved = listenbrainz::SetToken(result == 1 ? lb.pendingToken : *value, service);
                lb.message = saved ? L"Connected. Scrobbling is on." : L"Could not save the connection.";
                if (saved) {
                    for (HWND c : {lb.token, lb.key, lb.secret}) SetWindowTextW(c, L"");
                    lb.authToken.clear(); lb.authKey.clear(); lb.authSecret.clear(); lb.pendingToken.clear();
                }
            } else {
                lb.message = result == 2 ? L"Couldn't reach the service. Check your connection and try again." :
                    L"Sign-in wasn't accepted. Check the credentials and browser approval, then retry.";
            }
        }
        LbStatus();
        return true;
    }
#endif
    if (msg == WM_APP_PEAKS) {
        if (wp) OnPeaksReady((uint32_t)wp);
        else OnListPeaksReady();  // request 0: a Mood column track (peaks.h ListPeaks)
        return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Data & caches readout + cleanup (Help > Data & caches..., Preferences > Startup).

DirUsage MeasureDirectory(const std::wstring& dir) {
    DirUsage out;
    if (dir.empty()) return out;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            auto sub = MeasureDirectory(dir + L"\\" + fd.cFileName);
            out.bytes += sub.bytes;
            out.files += sub.files;
        } else {
            out.bytes += ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
            ++out.files;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return out;
}

uint64_t ClearDirectoryFiles(const std::wstring& dir) {
    uint64_t freed = 0;
    if (dir.empty()) return 0;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        std::wstring path = dir + L"\\" + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            freed += ClearDirectoryFiles(path);
            RemoveDirectoryW(path.c_str());
        } else {
            uint64_t sz = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
            if (DeleteFileW(path.c_str())) freed += sz;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return freed;
}

#ifndef CORDINAL_LITE
namespace {

constexpr UINT WM_DC_MEASURED = WM_APP + 1;

enum {
    IDC_DC_TEXT = 501,
    IDC_DC_OPEN_DATA,
    IDC_DC_OPEN_CACHE,
    IDC_DC_CLEAR,
    IDC_DC_CLOSE,
};

struct DataCachesSnapshot {
    uint64_t gen = 0;
    uint64_t dbBytes = 0;
    bool dbExists = false;
    std::wstring dataDir, dbPath, cacheRoot;
    std::wstring thumbsDir, peaksDir, crashesDir;
    DirUsage thumbs, peaks, crashes;
};

struct DataCachesState {
    HWND text = nullptr, openData = nullptr, openCache = nullptr, clearBtn = nullptr, closeBtn = nullptr;
    std::thread worker;
    std::atomic<uint64_t> gen{0};
    bool sameRoot = true;
} g_dc;

std::wstring FormatSizeBytes(uint64_t b) {
    wchar_t buf[64];
    if (b >= 1024ull * 1024 * 1024) swprintf_s(buf, L"%.2f GB", b / (1024.0 * 1024.0 * 1024.0));
    else if (b >= 1024ull * 1024) swprintf_s(buf, L"%.1f MB", b / (1024.0 * 1024.0));
    else if (b >= 1024ull) swprintf_s(buf, L"%.1f KB", b / 1024.0);
    else swprintf_s(buf, L"%llu B", (unsigned long long)b);
    return buf;
}

std::wstring CacheRootDir() {
    std::wstring t = LocalCacheDir(L"thumbs");
    size_t slash = t.find_last_of(L"\\/");
    return slash != std::wstring::npos ? t.substr(0, slash) : g.dataDir;
}

void StartDataCachesMeasure(HWND h) {
    if (g_dc.worker.joinable()) g_dc.worker.join();
    uint64_t myGen = ++g_dc.gen;
    std::wstring dataDir = g.dataDir;
    std::wstring dbPath = g.libraryPath;
    std::wstring cacheRoot = CacheRootDir();
    std::wstring thumbsDir = LocalCacheDir(L"thumbs");
    std::wstring peaksDir = LocalCacheDir(L"peaks");
    std::wstring crashesDir = LocalCacheDir(L"crashes");
    g_dc.sameRoot = CompareStringOrdinal(dataDir.c_str(), -1, cacheRoot.c_str(), -1, TRUE) == CSTR_EQUAL;
    if (g_dc.openCache) ShowWindow(g_dc.openCache, g_dc.sameRoot ? SW_HIDE : SW_SHOW);
    SetWindowTextW(g_dc.text, L"Measuring data and cache folders...");
    g_dc.worker = std::thread([h, myGen, dataDir, dbPath, cacheRoot, thumbsDir, peaksDir, crashesDir] {
        auto* snap = new DataCachesSnapshot();
        snap->gen = myGen;
        snap->dataDir = dataDir;
        snap->dbPath = dbPath;
        snap->cacheRoot = cacheRoot;
        snap->thumbsDir = thumbsDir;
        snap->peaksDir = peaksDir;
        snap->crashesDir = crashesDir;
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        if (GetFileAttributesExW(dbPath.c_str(), GetFileExInfoStandard, &fad)) {
            snap->dbExists = true;
            snap->dbBytes = ((uint64_t)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
        }
        snap->thumbs = MeasureDirectory(thumbsDir);
        snap->peaks = MeasureDirectory(peaksDir);
        snap->crashes = MeasureDirectory(crashesDir);
        if (!PostMessageW(h, WM_DC_MEASURED, 0, reinterpret_cast<LPARAM>(snap))) delete snap;
    });
}

void DataCachesLayout(HWND h) {
    RECT rc;
    GetClientRect(h, &rc);
    int pad = S(14), gap = S(8), btnH = S(28);
    int bottomY = rc.bottom - pad - btnH;
    MoveWindow(g_dc.text, pad, pad, rc.right - 2 * pad, std::max(S(60), bottomY - pad - gap), TRUE);
    int x = pad;
    int wData = S(124), wCache = S(128), wClear = S(104), wClose = S(78);
    MoveWindow(g_dc.openData, x, bottomY, wData, btnH, TRUE);
    x += wData + gap;
    if (!g_dc.sameRoot) {
        MoveWindow(g_dc.openCache, x, bottomY, wCache, btnH, TRUE);
        x += wCache + gap;
    }
    MoveWindow(g_dc.clearBtn, x, bottomY, wClear, btnH, TRUE);
    MoveWindow(g_dc.closeBtn, rc.right - pad - wClose, bottomY, wClose, btnH, TRUE);
}

LRESULT CALLBACK DataCachesProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE: {
            auto make = [&](DWORD ex, const wchar_t* cls, const wchar_t* text, DWORD style, int id) {
                HWND c = CreateWindowExW(ex, cls, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, h,
                                         (HMENU)(INT_PTR)id, g.inst, nullptr);
                SendMessageW(c, WM_SETFONT, (WPARAM)g.font, TRUE);
                return c;
            };
            g_dc.text = make(WS_EX_CLIENTEDGE, WC_EDITW, L"",
                             ES_MULTILINE | ES_READONLY | WS_VSCROLL | ES_AUTOVSCROLL | WS_TABSTOP, IDC_DC_TEXT);
            g_dc.openData = make(0, WC_BUTTONW, L"Open &data folder", BS_PUSHBUTTON | WS_TABSTOP, IDC_DC_OPEN_DATA);
            g_dc.openCache = make(0, WC_BUTTONW, L"Open &cache folder", BS_PUSHBUTTON | WS_TABSTOP, IDC_DC_OPEN_CACHE);
            g_dc.clearBtn = make(0, WC_BUTTONW, L"C&lear caches", BS_PUSHBUTTON | WS_TABSTOP, IDC_DC_CLEAR);
            g_dc.closeBtn = make(0, WC_BUTTONW, L"Close", BS_DEFPUSHBUTTON | WS_TABSTOP, IDC_DC_CLOSE);
            for (HWND c : {g_dc.text, g_dc.openData, g_dc.openCache, g_dc.clearBtn, g_dc.closeBtn})
                ApplyControlTheme(c, g.dark);
            ApplyWindowTheme(h, P());
            StartDataCachesMeasure(h);
            return 0;
        }
        case WM_SIZE:
            DataCachesLayout(h);
            return 0;
        case WM_ERASEBKGND: {
            RECT rc;
            GetClientRect(h, &rc);
            FillRect((HDC)wp, &rc, g.surfaceBrush);
            return 1;
        }
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN:
            return SurfaceControlColor((HDC)wp, TextColor());
        case WM_CTLCOLOREDIT:
            return FieldControlColor((HDC)wp);
        case WM_DC_MEASURED: {
            std::unique_ptr<DataCachesSnapshot> snap(reinterpret_cast<DataCachesSnapshot*>(lp));
            if (!snap || snap->gen != g_dc.gen.load()) return 0;
            uint64_t totalCache = snap->thumbs.bytes + snap->peaks.bytes + snap->crashes.bytes;
            size_t totalFiles = snap->thumbs.files + snap->peaks.files + snap->crashes.files;
            auto line = [](const wchar_t* label, const DirUsage& u, const std::wstring& path) {
                return std::wstring(label) + L": " + FormatSizeBytes(u.bytes) + L" (" + std::to_wstring(u.files) +
                       (u.files == 1 ? L" file)\r\n  " : L" files)\r\n  ") + path + L"\r\n\r\n";
            };
            std::wstring out;
            out += L"Library database (library.cdb): " +
                   (snap->dbExists ? FormatSizeBytes(snap->dbBytes) : L"not saved yet") + L"\r\n  " + snap->dbPath +
                   L"\r\n\r\n";
            out += line(L"Thumbnails cache", snap->thumbs, snap->thumbsDir);
            out += line(L"Waveform peaks cache", snap->peaks, snap->peaksDir);
            out += line(L"Crash dumps", snap->crashes, snap->crashesDir);
            out += L"Total caches: " + FormatSizeBytes(totalCache) + L" (" + std::to_wstring(totalFiles) +
                   (totalFiles == 1 ? L" file)" : L" files)") +
                   L"\r\nClearing caches removes thumbnails, waveform peaks, and crash dumps. Your library, ratings, "
                   L"playlists, and music files are untouched.";
            SetWindowTextW(g_dc.text, out.c_str());
            EnableWindow(g_dc.clearBtn, totalFiles > 0 ? TRUE : FALSE);
            DataCachesLayout(h);
            return 0;
        }
        case WM_COMMAND:
            switch (LOWORD(wp)) {
                case IDC_DC_OPEN_DATA:
                    CreateDirectoryW(g.dataDir.c_str(), nullptr);
                    ShellExecuteW(h, L"open", g.dataDir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                    break;
                case IDC_DC_OPEN_CACHE: {
                    std::wstring root = CacheRootDir();
                    CreateDirectoryW(root.c_str(), nullptr);
                    ShellExecuteW(h, L"open", root.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                    break;
                }
                case IDC_DC_CLEAR: {
                    ClearPeaksCache();
                    TrimGroupArt();
                    LibViewTrimMemory();
                    uint64_t freed = 0;
                    freed += ClearDirectoryFiles(LocalCacheDir(L"thumbs"));
                    freed += ClearDirectoryFiles(LocalCacheDir(L"peaks"));
                    freed += ClearDirectoryFiles(LocalCacheDir(L"crashes"));
                    WaveformTrackChanged(true);
                    if (g.hwnd) InvalidateRect(g.hwnd, nullptr, FALSE);
                    ShowMessage(L"Cleared " + FormatSizeBytes(freed) + L" of cached thumbnails, peaks, and crash dumps.");
                    StartDataCachesMeasure(h);
                    break;
                }
                case IDC_DC_CLOSE:
                    DestroyWindow(h);
                    break;
            }
            return 0;
        case WM_KEYDOWN:
            if (wp == VK_ESCAPE) DestroyWindow(h);
            return 0;
        case WM_DESTROY:
            ++g_dc.gen;
            if (g_dc.worker.joinable()) g_dc.worker.join();
            g.dataCachesWnd = nullptr;
            return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

}  // namespace

void ShowDataCaches() {
    if (g.dataCachesWnd) {
        SetForegroundWindow(g.dataCachesWnd);
        return;
    }
    RegisterAppClass(kDataCachesClass, DataCachesProc);
    RECT r{0, 0, S(560), S(320)};
    AdjustWindowRectExForDpi(&r, WS_CAPTION | WS_SYSMENU | WS_THICKFRAME, FALSE, WS_EX_DLGMODALFRAME, g.dpi);
    RECT owner;
    GetWindowRect(g.hwnd, &owner);
    int w = r.right - r.left, hgt = r.bottom - r.top;
    g.dataCachesWnd = CreateWindowExW(WS_EX_DLGMODALFRAME | WS_EX_CONTROLPARENT, kDataCachesClass, L"Data and caches",
                                      WS_CAPTION | WS_SYSMENU | WS_THICKFRAME | WS_POPUP | WS_CLIPCHILDREN,
                                      owner.left + (owner.right - owner.left - w) / 2, owner.top + S(100), w, hgt,
                                      g.hwnd, nullptr, g.inst, nullptr);
    ShowWindow(g.dataCachesWnd, SW_SHOW);
}
#else
void ShowDataCaches() {}
#endif

}  // namespace app
