// The Linux front end's public surface, the half main.cpp drives (ui.h): the state one window shares,
// the theme and title, covers and waveform requests, and the messages workers post. The parts live in
// ui_layout.cpp, ui_model.cpp, ui_menus.cpp, ui_dialogs.cpp, ui_draw.cpp, ui_input.cpp, ui_files.cpp and
// ui_checks.cpp; ui_internal.h holds the types, state and declarations they share. The window looks like
// the Windows build's normal window in every theme (docs/ui-reference/windows holds its screenshots;
// ui_spec.h its measurements, shared with Windows):
//
//   menu bar: File  Edit  Playback  Playlist  Library  View  Help
//   handle | prev play next  shuffle repeat resume | elapsed | seek bar | remaining | speaker volume
//   cover  title / artist  •  album  •  year
//   tabs (Library, Now Playing, playlists...)                                         | search
//   view row (Library tab): Tracks, Albums & Tracks, Albums, Artists | Browser
//   the column browser (Library tab, when shown)
//   column headers, then the track list with album headers over each album's tracks (or a view, libview_canvas.cpp)
//   status: message or playback | work in progress | track count and length
//
// Everything is drawn with the SDL renderer, laid out in pixels from the display scale. Where Windows
// uses native controls (menus, the search box, the scroll bar) this draws their Windows 11 look.
// Seek and volume tracks and handles stay centred together, using ui_spec.h's slider measurements.
// Features the Linux build doesn't have are left out of the menus rather than shown disabled.
#include "alternate_ui.h"
#include "ui.h"
#include "ui_internal.h"

#include "app.h"
#include "archive.h"
#include "cue.h"
#include "draw.h"
#include "libview.h"
#include "panels.h"
#include "qr.h"
#include "peaks.h"
#include "points.h"
#include "radio_ui.h"
#include "steam.h"

#include "text.h"
#include "titleformat.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cwctype>
#include <map>
#include <numeric>
#include <unordered_map>
#include <unordered_set>

namespace lx {

// --- geometry ------------------------------------------------------------------------------------
Layout L;

// What the mouse is doing.
uint64_t g_lastInput = 0;  // when the last key or mouse event arrived (preferences_ui.cpp waits for quiet)
Drag g_drag = Drag::None;
int g_dragColumn = -1;
float g_dragStart = 0, g_dragStartValue = 0;
double g_seekPreview = -1;  // while dragging the seek bar
float g_mouseX = -1, g_mouseY = -1;
uint64_t g_lastClick = 0;
int g_lastClickLine = -1;
bool g_altAlone = false;  // Alt went down with nothing else: its release opens the menu bar
float g_muteVolume = 0;   // the volume before Mute, 0 while not muted
TrackId g_sectionMenuTrack = kNone;
double g_sectionMenuPos = 0;
TrackDrag g_trackDrag;
// An input method's composing text in the focused field, and its cursor's byte range in it.
std::string g_preedit;
int g_preeditCursor = 0, g_preeditLen = 0;

// --- album groups ------------------------------------------------------------------------------------
// Consecutive tracks of one album (two or more) under a two-row header, as on Windows
// (app_groups.cpp). A display line is a track row (`row` >= 0) or a header's half (`row` < 0).
std::vector<Group> g_groups;
std::vector<Line> g_lines;
std::vector<int> g_lineOfRow;
uint64_t folderSelIdentity = 0;
std::unordered_set<int> folderSel;
int folderAnchor = -1;
FolderDragState g_folderDrag;

// Album covers (the list's album headers and the views), by the album, its first track's folder and
// the size asked for. The views can ask for thousands, so the least recently drawn are let go past
// kThumbsKept.
uint64_t g_frame = 0;
std::unordered_map<uint64_t, Thumb> g_thumbs;
size_t g_thumbBytes = 0;
std::unordered_map<TrackId, uint64_t> g_thumbFor;  // requests in flight
int g_thumbsPending = 0;

// Popup menus: the menu bar's, the list's and the header's. A stack: [0] is the menu, and each
// open submenu follows it.
std::function<void(int)> g_choicePick;  // the choice a panel's OpenChoice menu is for
std::vector<Popup> g_popups;
int g_barOpen = -1;  // the menu bar's open menu, or -1

std::deque<ClosedPlaylist> g_closedPlaylists;
int g_renameIndex = -1;
std::wstring g_renameText;
bool g_renameSelected = false;
size_t g_renameCaret = 0;
uint64_t g_nextPlaylistIdentity = 1;

std::thread g_playlistFileWorker;
std::thread g_steamOfferWorker;
bool g_playlistFileBusy = false, g_playlistFileStopping = false;
bool g_checkingDead = false, g_checkingSteam = false;
std::atomic<bool> g_playlistFileCancel{false};
std::atomic<bool> g_steamOfferCancel{false};
std::unique_ptr<PlaylistFile> g_playlistImport;

// The library folders dialog.
Folders g_folders;
ExcludeConfirm g_exclude;
RecentPanel g_recent;
bool g_aboutOpen = false;
bool g_dataCachesOpen = false;
bool g_relocateOpen = false;
// The Web server window (File > Web server): its controls are 0 the port, 1 Start/Stop, 2 Start with cordinal,
// 3 Pair device, 4 Remove all, 5 Close, 6 Open web player, 7 Copy phone address, 8 Copy code, 9 Listen away
// from home, 10 Check again, 11 Copy internet address, 12 the fixed code and 13 Use this code.
WebPanel g_web;

// The seek bar's waveform (app_waveform.cpp): the playing track's peaks, computed in the background
// the first time it plays and cached; its columns fill as the worker decodes an uncached track.
Wave g_wave;

SDL_Texture* g_cover = nullptr;
SDL_Texture* g_disc = nullptr;  // the cover's disc art, when its album has some
TrackId g_coverFor = kNone, g_coverWanted = kNone;
std::string g_coverFile;  // g_coverFor's encoded image, saved for MPRIS
double g_coverHue = -1;  // the cover's hue (CoverHue), which the player's background takes on
atmosphere::ArtProfile g_artProfile{};
int g_coverWidth = 0, g_coverHeight = 0;
uint32_t g_lastRebuild = 0;
size_t g_sourceCount = 0;  // active tab's tracks before the search
std::unordered_map<uint64_t, std::string> g_cells;  // formatted cells by track and column
uint32_t g_cellsRevision = 0;
AudioVisuals g_visuals;
uint64_t g_visualAt = 0;

// Help > About cordinal, as the Windows box says it (app_dialogs.cpp): the cardinal, which sings when
// clicked (with sound effects on or off), what cordinal is, and what it is using now.
AboutBox g_about;

std::map<std::pair<std::string, int>, SDL_Texture*> g_radioArt;  // radio icons by URL and pixel size

// --- public ------------------------------------------------------------------------------------------------
namespace {
std::vector<MenuItem> g_paletteItems;  // the items MenuCommands listed, for RunMenuCommand

void FlattenMenu(const std::vector<MenuItem>& items, const std::string& path, std::vector<PaletteCommand>& out,
                 bool trim = false, bool listed = true) {
    for (const MenuItem& item : items) {
        if (item.separator) continue;
        const bool show = listed && (!trim || item.action == kUndo || item.action == kRedo ||
                          item.label.starts_with("Cancel ") || ui::EssentialMenuItem(item.label.c_str()));
        if (!item.sub.empty()) {
            // These groups shorten the menus. Keep saved shortcuts, pins and packs on their original paths.
            bool group = (path == "Edit" && (item.label == "Clean up playlist" ||
                                 item.label == "Tag tools")) ||
                         (path == "Playback" && (item.label == "History and resume" ||
                                 item.label == "Speed and pitch" ||
                                 item.label == "Sound effects")) ||
                         (path == "Playlist" && (item.label == "Auto-playlists" ||
                                 item.label == "Playlist tabs" ||
                                 item.label == "Now playing")) ||
                         (path == "View" && (item.label == "Extensions" ||
                                 item.label == "Online music")) ||
                         (path == "File" && item.label == "Collection and backups") ||
                         (path == "Library" && (item.label == "Online music" ||
                                 item.label == "File tools" ||
                                 item.label == "Copy and sync"));
            FlattenMenu(item.sub, group ? path : path.empty() ? item.label : path + " \xE2\x80\xBA " + item.label, out, false, show);
        } else if (item.action != kNoAction && item.action != kPalette) {
            out.push_back({item.label, path, item.shortcut, item.enabled, item.checked, item.action, show});
            g_paletteItems.push_back(item);
        }
    }
}
}  // namespace

std::vector<PaletteCommand> MenuCommands() {
    std::vector<PaletteCommand> out;
    g_paletteItems.clear();
    // Every command, whatever Essentials menus leave in the bar.
    for (int m : BarMenus())
        FlattenMenu(FullBarMenu(m), Plain(ui::kMenuBar[m]), out, g.settings.essentialMenus && m != ui::kLayoutMenu);
    // The commands only keys and the palette reach, under the menu they belong to, as on Windows
    // (app_keys.cpp, ExtraCommands).
    std::vector<MenuItem> extras(5);
    const std::pair<const char*, int> names[] = {{"Play a song...", kPickSong}, {"Volume up", kVolumeUp},
                                                 {"Volume down", kVolumeDown}, {"Seek back 10 seconds", kSeekBack},
                                                 {"Seek forward 10 seconds", kSeekForward}};
    for (size_t i = 0; i < extras.size(); ++i) extras[i].label = names[i].first, extras[i].action = names[i].second;
    FlattenMenu(extras, "Playback", out);
    return out;
}

void RunMenuCommand(size_t index) {
    if (index < g_paletteItems.size()) RunAction(g_paletteItems[index]);
}

uint64_t LastInputTicks() { return g_lastInput; }

SDL_Texture* MiniCover() {
    TrackId shown = g.playing != kNone ? g.playing : g.settings.resumeOn ? g.resumeTrack : kNone;
    return g_lib.Contains(shown) && CoverVisibleFor(shown) ? g_cover : nullptr;
}

std::wstring FormatForTrack(const std::wstring& pattern, TrackId id, bool withPlayback) {
    return FormatTitle(pattern, Lookup(id, withPlayback));
}

// The window title follows the playing track (the pattern has no time fields, so it changes only with it).
void UpdateWindowTitle() {
    static TrackId shown = kNone - 1;
    static uint32_t revision = 0;
    static std::wstring pattern;
    static std::string title;
    if (!g.window) return;
    if (RadioPlaying()) {
        shown = kNone - 1;
        std::string next = InternetRadio().playing.name + " - cordinal";
        if (next != title) SDL_SetWindowTitle(g.window, (title = next).c_str());
        return;
    }
    if (shown == g.playing && revision == g_lib.Revision() && pattern == EffectiveFormat(kPackWindow, g.settings.fmtWindow)) return;
    shown = g.playing;
    revision = g_lib.Revision();
    pattern = EffectiveFormat(kPackWindow, g.settings.fmtWindow);
    std::string next = "cordinal";
    if (g.playing != kNone && g_lib.Contains(g.playing)) {
        std::string text = Utf8(FormatTitle(pattern, Lookup(g.playing, true)));
        if (!text.empty()) next = text;
    }
    if (next != title) SDL_SetWindowTitle(g.window, (title = next).c_str());
}

namespace {
const Palette& ThemeBase() {
    if (g.settings.theme == ThemeMode::System) return CustomPalette(SDL_GetSystemTheme() == SDL_SYSTEM_THEME_DARK);
    return ThemePalette(g.settings.theme);
}
}  // namespace

// With Album colours on the whole interface, the theme's palette turned toward the shown album's cover
// (AlbumPalette), and with Track feel active, graded for the playing track's atmosphere (FeelPalette),
// worked out again only when the theme, hue, feel or strengths change.
const Palette& CurrentPalette() {
    const Palette& base = ThemeBase();
    const TrackId shown = g.playing != kNone ? g.playing : g.settings.resumeOn ? g.resumeTrack : kNone;
    const bool wantAlbum = AlbumColourConfig().mode == AlbumColours::Interface;
    const double hue = wantAlbum && g_lib.Contains(shown) && g_coverFor == shown && !RadioPlaying() ? g_coverHue : -1;
    const int feelStrength = atmosphere::TrackFeelConfig().EffectiveStrength();
    const atmosphere::TrackFeel feel = feelStrength > 0 ? TargetTrackFeel() : atmosphere::TrackFeel{};
    if (hue < 0 && !feel.Active()) return base;
    static Palette turned;
    static const Palette* lastBase = nullptr;
    static double lastHue = -1;
    static int lastAlbumStrength = -1;
    static atmosphere::TrackFeel lastFeel{};
    static int lastFeelStrength = -1;
    static bool turnedOk = false;
    if (&base != lastBase || hue != lastHue || AlbumColourConfig().strength != lastAlbumStrength ||
        feel != lastFeel || feelStrength != lastFeelStrength) {
        lastBase = &base;
        lastHue = hue;
        lastAlbumStrength = AlbumColourConfig().strength;
        lastFeel = feel;
        lastFeelStrength = feelStrength;
        const Palette* cur = &base;
        Palette album{};
        if (hue >= 0 && AlbumPalette(*cur, hue, album)) cur = &album;
        if (feel.Active() && feelStrength > 0 && atmosphere::FeelPalette(*cur, feel, feelStrength, turned)) cur = &turned;
        else if (cur == &album) turned = album;
        turnedOk = cur != &base;
    }
    return turnedOk ? turned : base;
}

void ApplyTheme() {
    InitText(g.renderer, g.scale, ThemeInfo(g.settings.theme));
    SyncQueueForTheme(g.settings.theme == ThemeMode::Spotify);
    AlternateThemeChanged();
    g.engine.SetScope(false);
    g_visuals = {};
    g.redraw = true;
}

bool UiAnimating() {
    return ((LiveWaveformShown() || LiveFountainShown() || SeekGlowPulsing()) && (g.playing != kNone || RadioPlaying()) &&
            !IsPaused() && L.seek.w > 0) || PauseFading() ||
           (MiniActive() && g.playing != kNone && !IsPaused()) || PointsChipAnimating() || LyricsAnimating() ||
           (FountainStyleShown() && FountainAppearance().motion && g.playing != kNone && !IsPaused()) ||
           GamesAnimating() || PongAnimating() || CoverFading() || FeelAnimating() || ((g.settings.theme == ThemeMode::Foobar || g.settings.theme == ThemeMode::Apollo) &&
           (g.playing != kNone ? !IsPaused() : g_visuals.Moving()));
}

// True when the live seek bar is the only thing moving and the software renderer keeps its backbuffer
// between presents. A full frame then costs one rectangle instead of the whole window; overlays and
// every other animation still force a full frame, so nothing is drawn over.
bool SeekAnimationOnly() {
    if (g.settings.gpuDrawing) return false;
    if (!((LiveWaveformShown() || LiveFountainShown() || SeekGlowPulsing()) && (g.playing != kNone || RadioPlaying()) &&
          !IsPaused() && L.seek.w > 0)) return false;
    if (g_drag != Drag::None || g.searchFocused || !g_popups.empty() || g_folders.open || g_aboutOpen ||
        g_dataCachesOpen || g_relocateOpen ||
        g_web.open || g_exclude.open || PanelOpen() || StartupReviewOpen() || MiniActive()) return false;
    if (PointsChipAnimating() || LyricsAnimating() || GamesAnimating() || PongAnimating() || CoverFading() || FeelAnimating()) return false;
    if (FountainStyleShown() && FountainAppearance().motion && g.playing != kNone && !IsPaused()) return false;
    return !((g.settings.theme == ThemeMode::Foobar || g.settings.theme == ThemeMode::Apollo) &&
             (g.playing != kNone ? !IsPaused() : g_visuals.Moving()));
}

void ShowMessage(const std::wstring& text) {
    g.message = text;
    g.messageUntil = SDL_GetTicks() + 6000;
    g.redraw = true;
    MessageBlip();
}

bool Confirm(const std::string& question, const char* title) {
    SDL_MessageBoxButtonData buttons[] = {{SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, "OK"},
                                          {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "Cancel"}};
    SDL_MessageBoxData dialog{SDL_MESSAGEBOX_INFORMATION, g.window, title, question.c_str(), 2, buttons, nullptr};
    int answer = 0;
    SDL_ShowMessageBox(&dialog, &answer);
    return answer == 1;
}

void InitUi() { UpdateInboxTab(); RebuildRows(); }

void ShutdownUi() {
    ReleaseIconTextures();
    for (auto& [key, texture] : g_radioArt) if (texture) SDL_DestroyTexture(texture);
    g_radioArt.clear();
    if (g_cover) SDL_DestroyTexture(g_cover);
    if (g_disc) SDL_DestroyTexture(g_disc);
    g_cover = g_disc = nullptr;
    ReleaseCoverFade();
    ReleaseCoverAura();
    for (auto& [key, t] : g_thumbs)
        if (t.texture) SDL_DestroyTexture(t.texture);
    g_thumbs.clear();
    g_thumbBytes = 0;
}

// Release renderer-owned caches before replacing the renderer. CPU copies retain open editors and
// games across the switch, and worker results upload against the current renderer on the UI thread.
bool SetGpuDrawing(bool enabled) {
    const bool previous = g.settings.gpuDrawing;
    ShutdownText();
    ResetPanelRenderer(false);
    ShutdownUi();
    ReleaseFountainTexture();
    ReleaseAlternateTextures();
    if (g_about.texture) SDL_DestroyTexture(g_about.texture);
    g_about.texture = nullptr;
    g_about.textureSize = 0;
    g_coverWanted = g_coverFor = kNone;
    g_thumbFor.clear();
    g_thumbsPending = 0;
    SDL_DestroyRenderer(g.renderer);
    g.renderer = SDL_CreateRenderer(g.window, enabled ? nullptr : SDL_SOFTWARE_RENDERER);
    bool applied = g.renderer && (!enabled || std::string_view(SDL_GetRendererName(g.renderer)) != SDL_SOFTWARE_RENDERER);
    if (!applied) {
        if (g.renderer) SDL_DestroyRenderer(g.renderer);
        g.renderer = SDL_CreateRenderer(g.window, previous ? nullptr : SDL_SOFTWARE_RENDERER);
        if (!g.renderer) g.renderer = SDL_CreateRenderer(g.window, SDL_SOFTWARE_RENDERER);
    }
    if (!g.renderer) {
        // The display was lost; let normal shutdown preserve the library and settings.
        g.quit = true;
        return false;
    }
    SDL_SetRenderVSync(g.renderer, 1);
    SDL_SetRenderDrawBlendMode(g.renderer, SDL_BLENDMODE_BLEND);
    g.settings.gpuDrawing = std::string_view(SDL_GetRendererName(g.renderer)) != SDL_SOFTWARE_RENDERER;
    if (!InitText(g.renderer, g.scale, ThemeInfo(g.settings.theme))) {
        g.quit = true;
        return false;
    }
    ResetPanelRenderer(true);
    g.redraw = true;
    if (!applied) ShowMessage(L"The graphics renderer is unavailable; kept the working drawing mode.");
    return applied;
}

void OnScaleChanged() {
    g.scale = SDL_GetWindowDisplayScale(g.window);
    if (g.scale <= 0) g.scale = 1;
    // Icons are keyed by pixel size: the ones from the old scale would stay in memory unused.
    ReleaseIconTextures();
    ApplyTheme();
}

void RefreshTrackArt(TrackId id) {
    if (g_coverWanted == id) g_coverWanted = kNone;
    if (g_wave.track == id) g_wave.track = kNone;
    g.redraw = true;
}

void SetCover(CoverImage* image) {
    std::unique_ptr<CoverImage> owned(image);
    if (image->id != g_coverWanted) return;
    if (g_cover) SDL_DestroyTexture(g_cover);
    if (g_disc) SDL_DestroyTexture(g_disc);
    g_cover = g_disc = nullptr;
    g_coverFor = image->id;
    g_coverFile = image->file;
    if (image->width > 0 && atmosphere::TrackFeelConfig().EffectiveStrength() > 0) {
        g_artProfile = atmosphere::AnalyzeArt(image->rgba.data(), (size_t)image->width * image->height, false);
        g_coverHue = g_artProfile.hue;
    } else {
        g_artProfile = {};
        g_coverHue = image->width > 0 ? CoverHue(image->rgba.data(), (size_t)image->width * image->height, false) : -1;
    }
    MprisSetArt(image->id, image->file);
    g_coverWidth = g_coverHeight = 0;
    if (image->width > 0) {
        // ARGB, so the cover's change to the next one can read the pixels back (CoverPixels)
        // instead of keeping a second copy of them.
        g_cover = SDL_CreateTexture(g.renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, image->width, image->height);
        void* pixels = nullptr;
        int pitch = 0;
        if (g_cover && SDL_LockTexture(g_cover, nullptr, &pixels, &pitch)) {
            auto* d = (uint32_t*)pixels;
            const size_t n = (size_t)image->width * image->height;
            for (size_t i = 0; i < n; ++i) {
                const uint8_t* s = &image->rgba[i * 4];
                d[i] = (uint32_t)s[3] << 24 | (uint32_t)s[0] << 16 | (uint32_t)s[1] << 8 | s[2];
            }
            SDL_UnlockTexture(g_cover);
            SDL_SetTextureScaleMode(g_cover, SDL_SCALEMODE_LINEAR);
            g_coverWidth = image->width;
            g_coverHeight = image->height;
        } else if (g_cover) {
            SDL_DestroyTexture(g_cover);
            g_cover = nullptr;
        }
    }
    if (image->discWidth > 0) {
        g_disc = SDL_CreateTexture(g.renderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, image->discWidth, image->discHeight);
        if (g_disc) {
            SDL_UpdateTexture(g_disc, nullptr, image->discRgba.data(), image->discWidth * 4);
            SDL_SetTextureScaleMode(g_disc, SDL_SCALEMODE_LINEAR);
            SDL_SetTextureBlendMode(g_disc, SDL_BLENDMODE_BLEND);
        }
    }
    g.redraw = true;
    if (!g_cover) AutoCoverMaybe();
}

const uint32_t* CoverPixels() {
    void* pixels = nullptr;
    int pitch = 0;
    if (!g_cover || !g_coverWidth || !SDL_LockTexture(g_cover, nullptr, &pixels, &pitch)) return nullptr;
    SDL_UnlockTexture(g_cover);  // a software texture: the words stay where they are
    return (const uint32_t*)pixels;
}

std::string CoverFileFor(TrackId id) { return id != kNone && id == g_coverFor ? g_coverFile : std::string(); }

void ForgetCoverArt() {
    // Covers still on their way keep their slots; SetThumb fills them as usual.
    for (auto it = g_thumbs.begin(); it != g_thumbs.end();) {
        if (!it->second.done) { ++it; continue; }
        if (it->second.texture) SDL_DestroyTexture(it->second.texture);
        g_thumbBytes -= it->second.bytes;
        it = g_thumbs.erase(it);
    }
    g_coverWanted = kNone;  // the next frame asks for the now-playing cover again
    g.redraw = true;
}

void SetThumb(CoverImage* image) {
    std::unique_ptr<CoverImage> owned(image);
    auto f = g_thumbFor.find(image->id);
    if (f == g_thumbFor.end()) return;
    uint64_t key = f->second;
    g_thumbFor.erase(f);
    --g_thumbsPending;
    auto it = g_thumbs.find(key);
    if (it == g_thumbs.end()) return;
    it->second.done = true;
    if (image->width > 0) {
        SDL_Texture* t = SDL_CreateTexture(g.renderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, image->width, image->height);
        if (t) {
            SDL_UpdateTexture(t, nullptr, image->rgba.data(), image->width * 4);
            SDL_SetTextureScaleMode(t, SDL_SCALEMODE_LINEAR);
            it->second.texture = t;
            it->second.bytes = (size_t)image->width * image->height * 4;
            g_thumbBytes += it->second.bytes;
            it->second.hue = CoverHue(image->rgba.data(), (size_t)image->width * image->height, false);
        }
    }
    g.redraw = true;
}

void OnFileChosen(int purpose, std::wstring* path) {
    std::unique_ptr<std::wstring> owned(path);
    PanelFileChosen(purpose, *path);
}

void OnFoldersChosen(std::vector<std::wstring>* folders) {
    std::unique_ptr<std::vector<std::wstring>> owned(folders);
    for (auto& f : *folders) AddFolder(f);
    g.redraw = true;
}

void Render() {
    Draw();
    SDL_RenderPresent(g.renderer);
    g.redraw = false;
}

namespace {

enum PartSlot { kPartBand, kPartStatus, kPartRow };

bool Overlaps(const Rect& a, const Rect& b) {
    return a.w > 0 && a.h > 0 && b.w > 0 && b.h > 0 && a.x < b.R() && b.x < a.R() && a.y < b.B() && b.y < a.B();
}

// Whether the clock's parts are all that changes: nothing else animates or shows the time, no
// dialog, menu or drag is up, and nothing drawn after the band or the status bar overlaps them.
bool ClockPartsOnly() {
    if (g.settings.gpuDrawing || MiniActive() || LightweightHidesWindow() || AlternateMode() || L.player.w <= 0) return false;
    if (g.settings.theme == ThemeMode::Foobar || g.settings.theme == ThemeMode::Apollo) return false;
    if (g_drag != Drag::None || g.searchFocused || !g_popups.empty() || g_folders.open || g_recent.open || g_aboutOpen ||
        g_dataCachesOpen || g_relocateOpen ||
        g_web.open || g_exclude.open || PanelOpen() || StartupReviewOpen())
        return false;
    if (PointsChipAnimating() || LyricsShown() || GamesAnimating() || PongAnimating() || CoverFading() || PauseFading() ||
        (FountainStyleShown() && FountainAppearance().motion) || g_timeFieldShown)
        return false;
    if (UiAnimating() && !SeekAnimationOnly()) return false;
    if (!g.message.empty() && SDL_GetTicks() < g.messageUntil + 300) return false;
    if (g.chapterTrack == g.playing && !g.chapters.empty()) return false;  // the subtitle names the chapter
    for (const Rect& r : {L.menuBar, L.quickBar, L.layoutBar, L.visuals[0], L.visuals[1], L.status})
        if (Overlaps(L.player, r)) return false;
    for (const Rect& r : {L.menuBar, L.quickBar, L.layoutBar})
        if (Overlaps(L.status, r)) return false;
    if (g.settings.layout.points && (Overlaps(L.player, L.chip) || Overlaps(L.status, L.chip))) return false;
    return true;
}

// Draws `r` as part `slot` of the window. `draw` must cover all of it: what was there isn't kept.
template <typename Draw> bool DrawPart(int slot, const Rect& r, Draw&& draw) {
    // Fill's pixels: the floor at the origin and the ceiling at the far edge.
    const int x0 = (int)std::floor(r.x), y0 = (int)std::floor(r.y);
    SDL_Rect want{x0, y0, (int)std::ceil(r.R()) - x0, (int)std::ceil(r.B()) - y0}, part;
    if (want.w <= 0 || want.h <= 0 || !SDL_BeginWindowPart(g.window, slot, &want, &part)) return false;
    SDL_SetRenderClipRect(g.renderer, &part);
    draw();
    SDL_SetRenderClipRect(g.renderer, nullptr);
    SDL_UpdateWindowSurfaceRects(g.window, &part, 1);
    return true;
}

bool RenderParts(bool clock) {
    if (!ClockPartsOnly()) return false;
    const Palette p = CurrentPalette();
    if (!DrawPart(kPartBand, L.player, [&] { DrawBand(p); })) return false;
    if (!clock) return true;  // the seek bar's frame between the clock's
    if (L.status.h > 0 && !DrawPart(kPartStatus, L.status, [&] { DrawStatus(p); })) return false;
    PlayingStrip& s = g_playingStrip;
    if (s.valid && g.playing != kNone) {
        const int played = ui::PlayedWidth((int)s.row.w, g.engine.Position(), TrackDuration());
        if (played < s.drawn) return false;  // went back: only a whole frame takes the old underline away
        if (played > s.drawn) {
            // The underline is an opaque fill from the row's left edge, so the part is all of it.
            Rect line{s.row.x, s.row.B() - S(2), (float)played, S(2)};
            const float cx0 = (float)s.clip.x, cy0 = (float)s.clip.y;
            const float x0 = std::max(line.x, cx0), y0 = std::max(line.y, cy0);
            const float x1 = std::min(line.R(), cx0 + (float)s.clip.w), y1 = std::min(line.B(), cy0 + (float)s.clip.h);
            if (x1 > x0 && y1 > y0) {
                const Rect shown{x0, y0, x1 - x0, y1 - y0};
                if (!DrawPart(kPartRow, shown, [&] { Fill(shown, p.playing); })) return false;
            }
            s.drawn = played;
        }
    }
    return true;
}

}  // namespace

bool g_clockDue = false;

bool RenderClock() { return RenderParts(true); }

// The live seek bar's 60 Hz frame: the rest of the software backbuffer is still the last full frame,
// so copy just this rectangle to the window instead of letting SDL update all of it. Where the window
// can draw parts on their own, the band is one, and the window's pixels can go back meanwhile.
void RenderSeek() {
    if (RenderParts(false)) return;
    if (!SDL_WindowFrameKept(g.window)) {  // the window's pixels were given back: the whole frame, once
        Render();
        return;
    }
    SDL_SetRenderClipRect(g.renderer, nullptr);
    DrawLiveSeek(CurrentPalette());
#if SDL_VERSION_ATLEAST(3, 1, 3)
    SDL_Rect rect{(int)std::floor(L.seek.x), (int)std::floor(L.seek.y),
                  (int)std::ceil(L.seek.w), (int)std::ceil(L.seek.h)};
    int width = 0, height = 0;
    SDL_GetWindowSizeInPixels(g.window, &width, &height);
    if (rect.x < 0) rect.w += rect.x, rect.x = 0;
    if (rect.y < 0) rect.h += rect.y, rect.y = 0;
    rect.w = std::min(rect.w, width - rect.x);
    rect.h = std::min(rect.h, height - rect.y);
    if (rect.w > 0 && rect.h > 0 && SDL_FlushRenderer(g.renderer) &&
        SDL_UpdateWindowSurfaceRects(g.window, &rect, 1)) return;
#endif
    SDL_RenderPresent(g.renderer);
}

void HandleEvent(const SDL_Event& e) {
    switch (e.type) {
        case SDL_EVENT_MOUSE_BUTTON_DOWN: case SDL_EVENT_MOUSE_BUTTON_UP: case SDL_EVENT_MOUSE_WHEEL:
        case SDL_EVENT_KEY_DOWN: case SDL_EVENT_KEY_UP: g_lastInput = SDL_GetTicks(); break;
        default: break;
    }
    if (e.type == SDL_EVENT_KEY_DOWN && LightweightKey(e.key)) return;  // the numpad as a remote
    if (MiniActive() && MiniEvent(e)) return;
    switch (e.type) {
        case SDL_EVENT_MOUSE_BUTTON_DOWN: MouseDown(e.button); break;
        case SDL_EVENT_MOUSE_BUTTON_UP: MouseUp(e.button); break;
        case SDL_EVENT_MOUSE_MOTION: MouseMove(e.motion); break;
        case SDL_EVENT_MOUSE_WHEEL: Wheel(e.wheel); break;
        case SDL_EVENT_KEY_DOWN: Key(e.key); break;
        case SDL_EVENT_KEY_UP: KeyUp(e.key); break;
        case SDL_EVENT_TEXT_INPUT: TextInput(e.text); break;
        case SDL_EVENT_TEXT_EDITING: TextEditing(e.editing); break;
        case SDL_EVENT_WINDOW_MOUSE_LEAVE:
            g_mouseX = g_mouseY = -1;
            SetListAtmospherePointer(0, 0, false);
            g.redraw = true;
            break;
        case SDL_EVENT_WINDOW_FOCUS_LOST:
            CloseMenus();
            GiveMemoryBackSoon();  // put away for another program; Wayland doesn't say when it's minimized
            break;
        case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED: OnScaleChanged(); break;
        case SDL_EVENT_WINDOW_RESIZED:
        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
        case SDL_EVENT_WINDOW_EXPOSED:
        case SDL_EVENT_SYSTEM_THEME_CHANGED: g.redraw = true; break;
        case SDL_EVENT_DROP_TEXT:
            CoverPanelDrop(e.drop.data, false);
            break;
        case SDL_EVENT_DROP_FILE:
            if (CoverPanelDrop(e.drop.data, true)) break;  // the cover picker takes it as an image
            // The web save panel takes an export or a CSV as an import while it is open.
            if (WebFetchPanelDrop(compat::Widen(e.drop.data))) break;
            // One picture dropped on its own is a cover for the album it lands on, not music to add.
            if (DropCover(e.drop.data, e.drop.x * Density(), e.drop.y * Density())) break;
            if (e.drop.data) {
                static uint64_t lastDrop = 0;  // a drop of many files arrives as many events: one plop
                if (SDL_GetTicks() - lastDrop > 500) PlaySfx(Sfx::Drop, 1);
                lastDrop = SDL_GetTicks();
                ExpandPaths({compat::Widen(e.drop.data)}, Opening::Drop);
            }
            break;
        default: break;
    }
}

// --- the parity checks ---------------------------------------------------------------------------------------------

bool UiBusy() { return g_thumbsPending > 0 || (g_wave.track != kNone && g_wave.request); }

void PrepareWaveform(TrackId id) {
    // With Lightweight mode's window hidden nothing draws it; the first draw after asks again.
    if (!g.settings.waveform || g.settings.liveWaveform || LightweightHidesWindow()) return;
    Peaks peaks{};
    uint32_t request = 0;
    RequestPeaks(id, peaks, request);
}

void PrefetchWaveform(TrackId id) {
    if (!g.settings.waveform || id == kNone || g.settings.liveWaveform) { CancelPeakPrefetch(); return; }
    std::wstring path;
    double start, end;
    if (!PeakSource(id, path, start, end)) return;
    const Track& t = g_lib[id];
    PrefetchPeaks(path, t.fileSize, t.fileTime, start, end);
}

void OnPeaksReady(uint32_t request) {
    if (!request) {  // a Mood column track (peaks.h ListPeaks)
        g.redraw = true;
        return;
    }
    if (!g.settings.waveform || g_wave.track == kNone || !request || request != g_wave.request) return;
    g_wave.ready = RequestPeaks(g_wave.track, g_wave.peaks, g_wave.request);
    g_clockDue = true;  // the waveform is in the seek bar: the band redraws, as for the clock
    if (g_wave.ready) MemoryWorkDone();  // decoding the whole song brought in code and its file
}

void OpenTrackMenu(float x, float y) { OpenRowMenu(x, y); }
void RateTracks(const std::vector<TrackId>& ids, uint8_t rating) { SetRating(ids, rating); }

}  // namespace lx
