// Where cordinal keeps things on Linux, and its settings file.
//   $XDG_DATA_HOME/cordinal/library.cdb      the library (the same format as on Windows)
//   $XDG_CONFIG_HOME/cordinal/settings.ini   settings, as key=value lines
#include "alternate_ui.h"
#include "big_ui.h"
#include "headphones_ui.h"
#include "app.h"
#include "atmosphere.h"
#include "coverupload.h"
#include "discord.h"
#include "listenbrainz.h"
#include "metadata_fetch.h"
#include "backup.h"
#include "ini_doc.h"
#include "mystery_door.h"
#include "peaks.h"
#include "radio_ui.h"
#include "points.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fcntl.h>
#include <map>
#include <unistd.h>

namespace lx {

namespace {

std::wstring EnvDir(const char* xdg, const char* fallback) {
    const char* v = getenv(xdg);
    if (v && *v == '/') return compat::Widen(v);
    const char* home = getenv("HOME");
    return compat::Widen(home ? home : "/tmp") + L"/" + compat::Widen(fallback);
}

}  // namespace

std::string MusicFolder() {
    if (const char* music = SDL_GetUserFolder(SDL_FOLDER_MUSIC); music && *music) return music;
    const char* home = getenv("HOME");
    return std::string(home ? home : "/") + "/Music";
}

namespace {

// Lossless INI store for Linux settings.ini: keeps comments, unknown keys, and external edits
// intact across saves by diffing against the loaded baseline and merging onto disk if modified.
struct SettingsStore {
    std::wstring path;
    bool loaded = false;
    uint64_t fingerprint = 0;
    ini::Doc<char> doc;
    std::map<std::string, std::string> baseline;
} g_iniStore;

enum class IniReadStatus { Missing, Ok, Error };

std::wstring g_unreadLibrary;  // set when library.cdb exists, couldn't be read, and couldn't be moved aside

IniReadStatus ReadAllBytes(const std::wstring& path, std::string& bytes) {
    bytes.clear();
    if (path.empty()) return IniReadStatus::Missing;
    const std::string narrow = compat::Narrow(path.c_str());
    FILE* f = fopen(narrow.c_str(), "rb");
    if (!f) return errno == ENOENT || errno == ENOTDIR ? IniReadStatus::Missing : IniReadStatus::Error;
    char buf[8192];
    size_t n = 0;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) bytes.append(buf, n);
    const bool err = ferror(f) != 0;
    fclose(f);
    return err ? IniReadStatus::Error : IniReadStatus::Ok;
}

std::map<std::string, std::string> ParseKeyMap(std::string_view text) {
    std::map<std::string, std::string> values;
    size_t start = 0;
    while (start < text.size()) {
        size_t end = text.find('\n', start);
        if (end == std::string_view::npos) end = text.size();
        std::string_view line = text.substr(start, end - start);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        start = end + 1;
        size_t eq = line.find('=');
        if (line.empty() || line[0] == '#' || line[0] == ';' || eq == std::string_view::npos) continue;
        values[std::string(line.substr(0, eq))] = std::string(line.substr(eq + 1));
    }
    return values;
}

std::map<std::string, std::string> ReadIni(const std::wstring& path) {
    std::string bytes;
    const IniReadStatus status = ReadAllBytes(path, bytes);
    g_iniStore.path = path;
    g_iniStore.loaded = status != IniReadStatus::Error;
    g_iniStore.fingerprint = ini::Fingerprint(bytes);
    g_iniStore.doc.Parse(bytes, false);
    return ParseKeyMap(bytes);
}

std::string SerializeKnownSettings();

int ToInt(const std::map<std::string, std::string>& v, const std::string& key, int fallback) {
    auto it = v.find(key);
    return it == v.end() || it->second.empty() ? fallback : atoi(it->second.c_str());
}

float ToFloat(const std::map<std::string, std::string>& v, const std::string& key, float fallback, float lo, float hi) {
    auto it = v.find(key);
    if (it == v.end() || it->second.empty()) return fallback;
    float f = strtof(it->second.c_str(), nullptr);
    return std::isfinite(f) ? std::clamp(f, lo, hi) : fallback;
}

std::string FloatText(float f) {
    char buf[32];
    snprintf(buf, sizeof(buf), "%g", f);
    return buf;
}

// Parameterized by key prefix so both the active EQ ("eq_") and saved custom presets ("eq_preset_N_")
// share the exact same serialization format.
void LoadEqPrefixed(const std::map<std::string, std::string>& v, const std::string& pfx, EqSettings& eq) {
    eq = {};
    eq.enabled = ToInt(v, pfx + "enabled", 0) != 0;
    eq.preamp = ToFloat(v, pfx + "preamp", 0, -60, 24);
    if (auto it = v.find(pfx + "bands"); it != v.end()) {
        const char* p = it->second.c_str();
        for (int i = 0; i < kEqBands && *p; ++i) {
            char* end = nullptr;
            float gain = strtof(p, &end);
            if (end == p) break;
            eq.gains[i] = std::isfinite(gain) ? std::clamp(gain, -12.0f, 12.0f) : 0;
            p = *end == ',' ? end + 1 : end;
        }
    }
    int count = ToInt(v, pfx + "filter_count", 0);
    if (count > 0 && count <= kParametricBands) {
        std::string text = "Preamp: " + FloatText(eq.preamp) + " dB\n";
        for (int i = 0; i < count; ++i)
            if (auto it = v.find(pfx + "filter" + std::to_string(i + 1)); it != v.end()) text += it->second + "\n";
        EqSettings loaded = eq;
        std::wstring error;
        if (ParseAutoEq(text, loaded, error) && loaded.filterCount == count) {
            loaded.enabled = eq.enabled;
            loaded.parametric = ToInt(v, pfx + "parametric", 0) != 0;
            eq = loaded;
        }
    }
    eq.crossfeed = ToInt(v, pfx + "crossfeed", 0) != 0;
}

void LoadEq(const std::map<std::string, std::string>& v, EqSettings& eq) { LoadEqPrefixed(v, "eq_", eq); }

std::string EqTextPrefixed(const std::string& pfx, const EqSettings& eq) {
    std::string text = pfx + "enabled=" + std::to_string(eq.enabled) + "\n" + pfx + "preamp=" + FloatText(eq.preamp) +
                       "\n" + pfx + "bands=";
    for (int i = 0; i < kEqBands; ++i) text += (i ? "," : "") + FloatText(eq.gains[i]);
    text += "\n" + pfx + "parametric=" + std::to_string(eq.parametric) + "\n" + pfx + "crossfeed=" +
            std::to_string(eq.crossfeed) + "\n" + pfx + "filter_count=" + std::to_string(eq.filterCount) + "\n";
    // FormatAutoEq's first line is the preamp; each filter follows on a line of its own.
    std::string autoEq = FormatAutoEq(eq);
    size_t start = autoEq.find('\n');
    for (int i = 0; i < eq.filterCount && start != std::string::npos; ++i) {
        size_t end = autoEq.find('\n', ++start);
        std::string line = autoEq.substr(start, end == std::string::npos ? std::string::npos : end - start);
        while (!line.empty() && line.back() == '\r') line.pop_back();
        text += pfx + "filter" + std::to_string(i + 1) + "=" + line + "\n";
        start = end;
    }
    return text;
}

std::string EqText(const EqSettings& eq) { return EqTextPrefixed("eq_", eq); }

void EnsureSpecialPlaylists() {
    auto find = [](PlaylistKind kind) {
        for (size_t i = 0; i < g.playlists.size(); ++i)
            if (g.playlists[i].kind == kind) return (int)i;
        return -1;
    };
    if (find(PlaylistKind::Library) < 0) g.playlists.insert(g.playlists.begin(), Playlist{L"Library", {}, PlaylistKind::Library});
    if (find(PlaylistKind::NowPlaying) < 0) {
        int lib = find(PlaylistKind::Library);
        g.playlists.insert(g.playlists.begin() + lib + 1, Playlist{L"Now Playing", {}, PlaylistKind::NowPlaying});
    }
}

}  // namespace

void InitPaths() {
    g.dataDir = EnvDir("XDG_DATA_HOME", ".local/share") + L"/cordinal";
    g.configDir = EnvDir("XDG_CONFIG_HOME", ".config") + L"/cordinal";
    std::wstring error;
    if (!backup::Recover(g.dataDir,error)) { fprintf(stderr,"%s\n",ToUtf8(error).c_str()); exit(1); }
    SHCreateDirectoryExW(nullptr, g.dataDir.c_str(), nullptr);
    SHCreateDirectoryExW(nullptr, g.configDir.c_str(), nullptr);
    g.libraryPath = g.dataDir + L"/library.cdb";
    g.settingsPath = g.configDir + L"/settings.ini";
    // A restored profile carries its settings with it; the previous config file remains intact.
    if (GetFileAttributesW((g.dataDir+L"/settings.ini").c_str()) != INVALID_FILE_ATTRIBUTES)
        g.settingsPath = g.dataDir+L"/settings.ini";
}

void LoadSettings() {
    auto v = ReadIni(g.settingsPath);
    Settings& s = g.settings;
    LoadAlternateSettings(v);
    LoadBigLayout(v.contains("big_layout") ? v["big_layout"] : "");
    LoadCompactPlacement(v.contains("compact_placement") ? v["compact_placement"] : "");
    int port = ToInt(v, "web_port", 8787);
    s.webPort = port >= 1 && port <= 65535 ? (uint16_t)port : 8787;
    s.webStart = ToInt(v, "web_start", 0) != 0;
    s.webAway = ToInt(v, "web_away", 0) != 0;
    s.webAwayAgreed = ToInt(v, "web_away_agreed", 0) != 0;
    int awayPort = ToInt(v, "web_away_port", 443);
    s.webAwayPort = awayPort >= 1 && awayPort <= 65535 && awayPort != 80 ? (uint16_t)awayPort : 443;
    // A stored code that no longer passes the check (edited by hand) is ignored rather than trusted.
    s.webCode.clear();
    if (auto it = v.find("web_code"); it != v.end() && web::CheckFixedCode(it->second, s.webCode)) s.webCode.clear();
    if (auto it = v.find("web_hosts"); it != v.end()) s.webHosts = it->second;
    s.webShare = ToInt(v, "web_share", 0) != 0;
    s.webShareId.clear();
    if (auto it = v.find("web_share_id"); it != v.end() && it->second.starts_with("uuid:")) s.webShareId = it->second;
    if (auto it = v.find("output_device"); it != v.end()) s.outputDevice = it->second;
    s.lyricsPanel = ToInt(v, "lyrics_panel", 0) != 0;
    s.nttGuesses.clear();
    if (auto it = v.find("games_ntt_guesses"); it != v.end())
        for (const char* c = it->second.c_str(); *c;) {
            char* end = nullptr;
            long n = strtol(c, &end, 10);
            if (end == c) break;
            s.nttGuesses.push_back((int)std::max(0L, n));
            c = *end == ',' ? end + 1 : end;
        }
    s.nttStreak = ToInt(v, "games_ntt_streak", 0);
    s.nttBest = ToInt(v, "games_ntt_best", 0);
    s.wcfStreak = ToInt(v, "games_wcf_streak", 0);
    s.wcfBest = ToInt(v, "games_wcf_best", 0);
    s.pongCollision = ToInt(v, "pong_collision", 0) != 0;
    if (auto it = v.find("packs_on"); it != v.end()) s.packsOn = it->second;
    if (auto it = v.find("ui_theme_pack"); it != v.end()) s.packThemeKey = it->second;
    if (auto it = v.find("helpers_on"); it != v.end()) s.helpersOn = it->second;
    for (const auto& [key, value] : v)
        if (key.starts_with("helper_trust.")) s.helperTrust[key.substr(13)] = value;
    s.keyChanges.clear();
    for (const auto& [key, value] : v) {
        const bool window = key.starts_with("key_window."), global = key.starts_with("key_global.");
        keymap::Binding b;
        b.scope = global ? keymap::Scope::Global : keymap::Scope::Window;
        if (!(window || global) || !keymap::Parse(compat::Widen(key.substr(11).c_str()), b.key) ||
            !keymap::Allowed(b.scope, b.key))
            continue;
        b.command = compat::Widen(value.c_str());
        s.keyChanges.push_back(std::move(b));
    }
    s.defaultLayout.dock = std::clamp(ToInt(v, "layout_dock", 0), 0, 3);
    s.defaultLayout.waveSize = std::clamp(ToInt(v, "layout_wave_size", 0), 0, 2);
    s.defaultLayout.waveOwnRow = ToInt(v, "layout_wave_row", 0) != 0;
    s.defaultLayout.largeCover = ToInt(v, "layout_large_cover", 0) != 0;
    s.defaultLayout.upNext = ToInt(v, "layout_up_next", 0) != 0;
    s.defaultLayout.panelsLeft = ToInt(v, "layout_panels_left", 0) != 0;
    s.defaultLayout.menuBar = ToInt(v, "layout_menu_bar", 1) != 0;
    s.defaultLayout.tabCounts = ToInt(v, "layout_tab_counts", 0) != 0;
    // layout_revision 2 turned the audio details back on by default; older files show them once.
    s.defaultLayout.statusDetails = ToInt(v, "layout_revision", 0) < 2 || ToInt(v, "layout_status_details", 1) != 0;
    s.defaultLayout.hints = ToInt(v, "layout_hints", 0) != 0;
    s.defaultLayout.points = ToInt(v, "points_chip", 0) != 0;
    s.defaultLayout.sideWidth = std::clamp(ToInt(v, "layout_side_width", 300), 180, 480);
    s.defaultLayout.pad = std::clamp(ToInt(v, "layout_pad", ui::kPad), 0, 16);
    s.defaultSize = s.size = (ViewSize)std::clamp(ToInt(v, "view_size", 1), 0, 3);
    s.defaultLayout.hiddenParts = (unsigned)std::clamp(ToInt(v, "layout_hidden", 0), 0, 1023);
    s.layout = s.defaultLayout;
    s.layoutBar = ToInt(v, "layout_bar", 0) != 0;
    s.quickBar = ToInt(v, "quick_bar", 0) != 0;
    if (auto it = v.find("quick_bar_items"); it != v.end()) s.quickBarItems = it->second;
    s.albumSort = (ui::AlbumSort)std::clamp(ToInt(v, "album_sort", 0), 0, (int)ui::AlbumSort::Count - 1);
    s.quickFilters = ToInt(v, "quick_filters", 0) != 0;
    s.showLibraryPlaylists = ToInt(v, "show_library_playlists", 0) != 0;
    s.sideVerticalWave = ToInt(v, "side_vertical_wave", 0) != 0;
    s.sideDetails = ToInt(v, "side_details", 1) != 0;
    s.primaryPlay = ToInt(v, "primary_play", 1) != 0;
    s.calmMood = ToInt(v, "calm_mood", 1) != 0;
    s.titleSpill = ToInt(v, "title_spill", 1) != 0;
    s.favGutter = ToInt(v, "fav_gutter", 1) != 0;
    s.mixInfo = ToInt(v, "mix_info", 1) != 0;
    auto readHex = [&](const std::string& key) -> Rgb {
        auto it = v.find(key);
        if (it == v.end() || it->second.empty()) return kNoRgb;
        const char* p = it->second[0] == '#' ? it->second.c_str() + 1 : it->second.c_str();
        if (strlen(p) != 6) return kNoRgb;
        char* end = nullptr;
        unsigned long val = strtoul(p, &end, 16);
        return end && !*end ? (Rgb)(val & 0xFFFFFFu) : kNoRgb;
    };
    auto readCustom = [&](bool dark, const char* pfx) {
        ThemeCustomColors& c = CustomThemeColors(dark);
        c.accent = readHex(std::string(pfx) + "accent");
        c.bg = readHex(std::string(pfx) + "bg");
        c.surface = readHex(std::string(pfx) + "surface");
        c.surface2 = readHex(std::string(pfx) + "surface2");
        c.border = readHex(std::string(pfx) + "border");
        c.text = readHex(std::string(pfx) + "text");
        c.sub = readHex(std::string(pfx) + "sub");
        c.select = readHex(std::string(pfx) + "select");
        c.playing = readHex(std::string(pfx) + "playing");
    };
    readCustom(false, "theme_light_");
    readCustom(true, "theme_dark_");
    for (int i = 0; i < ui::kSavedLayouts; ++i) {
        auto it = v.find("layout_saved" + std::to_string(i + 1));
        s.savedLayouts[i] = it == v.end() ? std::string() : it->second;
    }
    s.timeRemaining = ToInt(v, "time_remaining", 1) != 0;
    s.waveform = ToInt(v, "waveform", 1) != 0;
    s.liveWaveform = ToInt(v, "live_waveform", 0) != 0;
    s.liveFountain = ToInt(v, "live_fountain", 0) != 0;
    s.fullLiveWaveform = ToInt(v, "full_live_waveform", 1) != 0;
    s.wave60Fps = ToInt(v, "wave_60fps", 0) != 0;
    s.bandWaveSize = std::clamp(ToInt(v, "band_wave_size", 0), 0, 5);
    s.seekStyle = std::clamp(ToInt(v, "seek_style", 0), 0, 2);
    s.moodColors = std::clamp(ToInt(v, "mood_colors", 0), 0, kMoodColorSchemes - 1);
    s.moodWaveColors = std::clamp(ToInt(v, "mood_wave_colors", 0), 0, (int)kMoodColorSchemes);
    s.waveColor = std::clamp(ToInt(v, "wave_color", 0), 0, kWaveColorChoices - 1);
    s.waveRestColor = std::clamp(ToInt(v, "wave_rest_color", 0), 0, kWaveRestChoices - 1);
    AlbumColourConfig().mode =
        (AlbumColours)std::clamp(ToInt(v, "album_colors", (int)AlbumColours::Player), 0, (int)AlbumColours::Interface);
    AlbumColourConfig().strength = std::clamp(ToInt(v, "album_color_strength", 1), 0, kAlbumStrengths - 1);
    atmosphere::TrackFeelConfig().enabled = ToInt(v, "track_feel", 0) != 0;
    atmosphere::TrackFeelConfig().strength = std::clamp(ToInt(v, "track_feel_strength", 1), 0, atmosphere::kStrengthChoices - 1);
    s.smoothSeek = ToInt(v, "smooth_seek", 0) != 0;
    s.smoothScroll = ToInt(v, "smooth_scroll", 0) != 0;
    s.waveReflection = ToInt(v, "wave_reflection", 1) != 0;
    s.waveFullHeight = ToInt(v, "wave_full_height", 1) != 0;
    s.seekGlow = ToInt(v, "seek_glow", 1) != 0;
    s.pauseFade = ToInt(v, "pause_fade", 1) != 0;
    s.coverFade = std::clamp(ToInt(v, "cover_fade", 0), 0, 2);
    s.alwaysOnTop = ToInt(v, "always_on_top", 0) != 0;
    s.gpuDrawing = ToInt(v, "gpu_drawing", 0) != 0;
    s.lightweightShows = std::clamp(ToInt(v, "lightweight_shows", 0), 0, 2);
    s.lightweightNumpad = std::clamp(ToInt(v, "lightweight_numpad", 1), 0, 2);
    s.lightweightPause = ToInt(v, "lightweight_pause_work", 1) != 0;
    s.lightweightTrim = ToInt(v, "lightweight_trim", 1) != 0;
    for (auto [key, target] : {std::pair{"format_title", &s.fmtTitle}, std::pair{"format_subtitle", &s.fmtSub},
                               std::pair{"format_status", &s.fmtStatus}, std::pair{"format_window", &s.fmtWindow}})
        if (auto it = v.find(key); it != v.end() && !it->second.empty()) *target = compat::Widen(it->second.c_str());
    s.soundEffects = ToInt(v, "sound_effects", 0) != 0;
    s.roboticSounds = ToInt(v, "robotic_sounds", 1) != 0;
    {
        const uint64_t t1 = (uint64_t)std::chrono::steady_clock::now().time_since_epoch().count();
        const uint64_t t2 = (uint64_t)std::chrono::system_clock::now().time_since_epoch().count();
        const uint32_t funSeed = (uint32_t)t1 ^ (uint32_t)(t1 >> 32) ^
                                 ((uint32_t)t2 * 0x9E3779B1u) ^ g.rng();
        mystery::LoadFun(ToInt(v, "fun", 0), funSeed);
    }
    bool folderKey = false;
    for (int i = 0;; ++i) {
        auto it = v.find("folder" + std::to_string(i));
        if (it == v.end()) break;
        folderKey = true;
        if (!it->second.empty()) s.folders.push_back(compat::Widen(it->second.c_str()));
    }
    // Watching the system Music folder is off by default. The earlier build marked the auto-added
    // folder as chosen; a profile whose only folder is that folder is returned to an empty list
    // once, leaving the tracks and files in place. New profiles start empty.
    const bool autoAdded = ToInt(v, "folders_chosen", 0) != 0;
    s.foldersChosen = autoAdded || folderKey;
    s.musicDefaultChecked = ToInt(v, "music_default_checked", 0) != 0;
    if (!s.musicDefaultChecked) {
        std::wstring music = compat::Widen(MusicFolder().c_str());
        while (music.size() > 1 && music.back() == L'/') music.pop_back();
        if (autoAdded && s.folders.size() == 1 && s.folders[0] == music) s.folders.clear();
        s.musicDefaultChecked = true;
    }
    s.inboxEnabled = ToInt(v, "inbox_enabled", 0) != 0;
    s.steamOffered = ToInt(v, "steam_offered", 0) != 0;
    s.volume = std::clamp(ToInt(v, "volume", 100), 0, 100) / 100.0f;
    // Playback rates (Playback > Speed and Tempo) come back as saved: the next start keeps them.
    s.speed = ToFloat(v, "speed", 1, 0.25f, 4);
    s.tempo = ToFloat(v, "tempo", 1, 0.25f, 4);
    s.tuningHz = ToFloat(v, "tuning_hz", 440, 220, 880);
    s.volumeCurve = std::clamp(ToInt(v, "volume_curve", 0), 0, kVolumeCurves - 1);
    s.softwareVolume = ToInt(v, "software_volume", 1) != 0;
    s.volumeWedge = ToInt(v, "volume_wedge", 0) != 0;
    s.batteryStatus = ToInt(v, "battery_status", 1) != 0;
    s.crossfade = std::clamp(ToInt(v, "crossfade", 0), 0, (int)std::size(kCrossfadeSeconds) - 1);
    s.crossfadeAlbums = ToInt(v, "crossfade_albums", 0) != 0;
    s.followUps = ToInt(v, "follow_ups", 1) != 0;
    s.coverGap = std::clamp(ToInt(v, "cover_gap", 16), 4, 48);
    s.shuffle = std::clamp(ToInt(v, "shuffle", 0), 0, kShuffleCount - 1);
    s.skipAwareShuffle = ToInt(v, "skip_aware_shuffle", 0) != 0;
    s.radio = ToInt(v, "radio", 0) != 0;
    s.taste = ToInt(v, "taste", 0) != 0;
    s.resumeOn = ToInt(v, "resume_on", 1) != 0;
    s.resumeInSong = ToInt(v, "resume_in_song", 0) != 0;
    s.resumePlay = ToInt(v, "resume_play", 0) != 0;
    if (auto it = v.find("resume_path"); it != v.end()) s.resumePath = compat::Widen(it->second.c_str());
    s.resumePosition = ToFloat(v, "resume_position", 0, 0, 1e9f);
    s.resumeIndex = ToInt(v, "resume_index", -1);
    // spot_N=place|path and rediscover_snoozed_N=last play|path, in order.
    auto pairs = [&](const char* prefix, auto& out) {
        for (int i = 0;; ++i) {
            auto it = v.find(prefix + std::to_string(i));
            if (it == v.end()) break;
            size_t bar = it->second.find('|');
            if (bar == std::string::npos) continue;
            out.emplace_back(compat::Widen(it->second.substr(bar + 1).c_str()), std::strtod(it->second.substr(0, bar).c_str(), nullptr));
        }
    };
    pairs("spot_", s.spots);
    pairs("rediscover_snoozed_", s.snoozed);
    for (const auto& [key, value] : v) {
        if (!key.starts_with("section_") || key.size() != 24 ||
            !std::all_of(key.begin() + 8, key.end(), [](unsigned char c) { return std::isxdigit(c) != 0; })) continue;
        size_t a = value.find(','), b = a == std::string::npos ? a : value.find(',', a + 1);
        if (b == std::string::npos) continue;
        auto integer = [](std::string_view text, int64_t& out) {
            auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), out);
            return error == std::errc{} && end == text.data() + text.size();
        };
        int64_t start = 0, end = 0;
        std::string_view text(value), on = text.substr(b + 1);
        if (!integer(text.substr(0, a), start) || !integer(text.substr(a + 1, b - a - 1), end) ||
            start < 0 || start > 1000000000000LL || end <= start || end > 1000000000000LL ||
            end - start <= 50 || (on != "0" && on != "1")) continue;
        s.sections[FromUtf8(key.substr(8))] = {start / 1000.0, end / 1000.0, on == "1"};
    }
    for (const auto& [key, value] : v) {
        if (!key.starts_with("chapters_") || value.empty()) continue;
        s.userChapters[FromUtf8(key.substr(9))] = FromUtf8(value);
    }
    s.exclusive = ToInt(v, "exclusive", 0) != 0;
    s.upmix = ToInt(v, "upmix", 0) != 0;
    s.repeat = (Repeat)std::clamp(ToInt(v, "repeat", 0), 0, 2);
    // ui_theme counts in the shared ThemeMode; the older theme key only knew four of them.
    static const ThemeMode kOldThemes[] = {ThemeMode::System, ThemeMode::Light, ThemeMode::Dark, ThemeMode::Foobar};
    s.theme = AvailableTheme(v.count("ui_theme") ? (ThemeMode)std::clamp(ToInt(v, "ui_theme", 0), 0, (int)ThemeMode::Count - 1)
                                                 : kOldThemes[std::clamp(ToInt(v, "theme", 0), 0, 3)]);
    s.groupAlbums = ToInt(v, "group_albums", 1) != 0;
    s.collapsedGroups.clear();
    if (auto it = v.find("collapsed_albums"); it != v.end()) {
        const char* p = it->second.c_str();
        while (*p && s.collapsedGroups.size() < 4096) {
            while (*p == ',' || *p == ' ') ++p;
            if (!*p) break;
            char* end = nullptr;
            uint64_t k = strtoull(p, &end, 16);
            if (end == p) break;
            if (k) s.collapsedGroups.insert(k);
            p = end;
        }
    }
    s.npAlbumOnly = ToInt(v, "now_playing_album", 1) != 0;
    s.groupAutoTabs = ToInt(v, "group_auto_tabs", 1) != 0;
    s.essentialMenus = ToInt(v, "essential_menus", 0) != 0;
    s.musicBrainzLookup = ToInt(v, "musicbrainz_lookup", 0) != 0;
    s.steamSoundEffects = ToInt(v, "steam_sound_effects", 0) != 0;
    s.askRemoveUninstalledGames = ToInt(v, "ask_uninstalled_games", 1) != 0;
    // Online sources keep the Windows names (Preferences > Online); every one is off by default.
    online::Settings& net = online::Config();
    net.covers[0] = ToInt(v, "online_covers_deezer", 0) != 0;
    net.covers[1] = ToInt(v, "online_covers_itunes", 0) != 0;
    net.covers[2] = ToInt(v, "online_covers_musicbrainz", 0) != 0;
    net.coverFirst = std::clamp(ToInt(v, "online_cover_first", 0), 0, online::kCoverSources - 1);
    net.coverSave = std::clamp(ToInt(v, "online_cover_save", 2), 0, 2);
    net.coverOverwrite = ToInt(v, "online_cover_overwrite", 0) != 0;
    net.autoCovers = ToInt(v, "online_auto_covers", 0) != 0;
    net.lyrics[0] = ToInt(v, "online_lyrics_lrclib", 0) != 0;
    net.lyrics[1] = ToInt(v, "online_lyrics_ovh", 0) != 0;
    net.artistInfo = ToInt(v, "online_artist_info", 0) != 0;
    net.albumTags = ToInt(v, "online_album_tags", 0) != 0;
    net.chapters = ToInt(v, "online_chapters", 0) != 0;
    net.accurateRip = ToInt(v, "online_accurate_rip", 0) != 0;
    net.saveMusic = ToInt(v, "online_save_music", 0) != 0;
    net.searchMusic = ToInt(v, "online_search_music", 0) != 0;
    net.searchSave = std::clamp(ToInt(v, "online_search_save", 0), 0, 1);
    net.releaseRadar = ToInt(v, "online_release_radar", 0) != 0;
    net.discoverRadio = ToInt(v, "online_discover_radio", 0) != 0;
    s.convertRecycle = ToInt(v, "convert_recycle", 1) != 0;
    s.convertShowOriginals = ToInt(v, "convert_show_originals", 0) != 0;
    s.convertMemory = (uint8_t)std::clamp(ToInt(v, "convert_undo_days", 3), 0, (int)std::size(kConvertMemoryDays) - 1);
    s.convertFormat = (uint8_t)std::clamp(ToInt(v, "convert_format", 1), 0, (int)CordExport::Count - 1);
    s.convertReplace = ToInt(v, "convert_replace", 0) != 0;
    s.convertIntoFolder = ToInt(v, "convert_into_folder", 0) != 0;
    if (auto it = v.find("convert_folder"); it != v.end()) s.convertFolder = compat::Widen(it->second.c_str());
    s.ripFlac = ToInt(v, "rip_format", 0) != 1;
    if (auto it = v.find("rip_folder"); it != v.end()) s.ripFolder = compat::Widen(it->second.c_str());
    if (auto it = v.find("sync_folder"); it != v.end()) s.syncFolder = compat::Widen(it->second.c_str());
    s.ripOffset = std::clamp(ToInt(v, "rip_offset", 0), -3000, 3000);  // cdrip::kMaxOffset
    if (auto it = v.find("organize_folder"); it != v.end()) s.organizeFolder = compat::Widen(it->second.c_str());
    if (auto it = v.find("organize_pattern"); it != v.end()) s.organizePattern = compat::Widen(it->second.c_str());
    if (auto it = v.find("copy_folder"); it != v.end()) s.copyFolder = compat::Widen(it->second.c_str());
    if (auto it = v.find("copy_pattern"); it != v.end()) s.copyPattern = compat::Widen(it->second.c_str());
    s.copyFormat = (uint8_t)std::clamp(ToInt(v, "copy_format", 0), 0, (int)CopyFormat::Count - 1);
    listenbrainz::SetPaused(ToInt(v, "scrobbling_paused", 0) != 0);
    listenbrainz::SetSendNowPlaying(ToInt(v, "scrobbling_now_playing", 1) != 0);
    discord::SetMode((discord::Show)std::clamp(ToInt(v, "discord_status", 0), 0, discord::kShowChoices - 1));
    coverupload::SetHostEnabled(ToInt(v, "discord_cover_host", 0) != 0);
    if (auto it = v.find("discord_cover_upload"); it != v.end())
        coverupload::SetCommand(compat::Widen(it->second.c_str()));  // a command line, so not a preference row
    s.libraryMode = (LibraryMode)std::clamp(ToInt(v, "library_view", (int)LibraryMode::Albums), 0, (int)LibraryMode::Count - 1);
    s.browserVisible = ToInt(v, "library_browser", 1) != 0;
    // What the file holds is how cordinal opens: the approved startup defaults (a profile from before
    // the choice existed keeps its saved presentation as them).
    s.defaultTheme = s.theme;
    s.defaultLibraryMode = s.libraryMode;
    s.defaultBrowserVisible = s.browserVisible;
    int saving = ToInt(v, "preference_saving", 0);
    s.preferenceSaving = saving >= 0 && saving < (int)PreferenceSaving::Count ? (PreferenceSaving)saving : PreferenceSaving::Ask;
    s.preferenceSavingChosen = ToInt(v, "preference_saving_chosen", 0) != 0;
    s.suggestionLastReview = (uint64_t)std::max(0, ToInt(v, "suggestion_last_review", 0));
    if (auto it = v.find("browser_fields"); it != v.end()) {
        int f[3] = {-1, -1, -1};
        sscanf(it->second.c_str(), "%d,%d,%d", &f[0], &f[1], &f[2]);
        for (int i = 0; i < 3; ++i)
            if (f[i] >= 0 && f[i] < (int)BrowseField::Count) s.browserFields[i] = (uint8_t)f[i];
    }
    s.browserHeight = s.defaultBrowserHeight = std::clamp(ToInt(v, "browser_height", 150), 60, 2000);
    s.coverSize = s.defaultCoverSize = std::clamp(ToInt(v, "cover_size", 160), 80, 300);
    s.windowW = std::max(480, ToInt(v, "window_width", s.windowW));
    s.windowH = std::max(320, ToInt(v, "window_height", s.windowH));
    s.maximized = ToInt(v, "maximized", 0) != 0;
    s.activeTab = ToInt(v, "active_tab", 0);
    s.rg.on = ToInt(v, "rg_enabled", 1) != 0;
    s.rg.mode = (ReplayGainMode)std::clamp(ToInt(v, "rg_mode", 0), 0, 2);
    s.rg.preamp = ToFloat(v, "rg_preamp", 0, -24, 24);
    s.rg.preampNoInfo = ToFloat(v, "rg_preamp_noinfo", 0, -24, 24);
    s.rg.keep = ToFloat(v, "rg_keep", 0.4f, 0, 0.9f);
    s.rgAutoScan = ToInt(v, "rg_autoscan", 1) != 0;
    s.rgEstimate = ToInt(v, "rg_estimate", 1) != 0;
    LoadEq(v, s.eq);
    s.customEqPresets.clear();
    int presetCount = std::clamp(ToInt(v, "eq_preset_count", 0), 0, 64);
    for (int i = 1; i <= presetCount; ++i) {
        std::string pfx = "eq_preset_" + std::to_string(i) + "_";
        auto it = v.find(pfx + "name");
        if (it == v.end() || it->second.empty()) continue;
        EqSettings peq;
        LoadEqPrefixed(v, pfx, peq);
        peq.enabled = true;
        s.customEqPresets.push_back({compat::Widen(it->second.c_str()), peq});
    }
    s.reverb.preset = (ReverbPreset)std::clamp(ToInt(v, "reverb", 0), 0, (int)ReverbPreset::Count - 1);
    s.reverb.mix = ToFloat(v, "reverb_amount", 0.4f, 0, 1);
    s.loudnessComp = ToInt(v, "loudness_compensation", 0) != 0;
    s.nightMode = ToInt(v, "night_mode", 0) != 0;
    s.bitcrush.enabled = ToInt(v, "bitcrush", 0) != 0;
    s.bitcrush.bits = std::clamp(ToInt(v, "bitcrush_bits", 8), kBitcrushMinBits, kBitcrushMaxBits);
    s.bitcrush.rate = kBitcrushRates[std::clamp(ToInt(v, "bitcrush_rate", kBitcrushDefaultRate), 0,
                                                (int)std::size(kBitcrushRates) - 1)];
    s.bitcrush.mix = ToFloat(v, "bitcrush_mix", 1, 0, 1);
    s.loops = std::clamp(ToInt(v, "loops", 2), 0, 3);
    // "column:width,column:width" in ui::kColumns ids (the older "columns" key used ids of its own,
    // so it is left for the defaults). Column 0, the playing mark, always comes first.
    if (auto it = v.find("list_columns"); it != v.end() && !it->second.empty()) {
        s.savedPackColumns = it->second;
        std::vector<int> columns{0};
        for (size_t i = 0; i < it->second.size();) {
            size_t j = it->second.find(',', i);
            if (j == std::string::npos) j = it->second.size();
            std::string part = it->second.substr(i, j - i);
            int c = part.starts_with("p") ? -1 : atoi(part.c_str()), w = 0;
            if (size_t colon = part.find(':'); colon != std::string::npos) w = atoi(part.c_str() + colon + 1);
            if (c >= 0 && c < ui::kColumnCount) {
                if (c && std::find(columns.begin(), columns.end(), c) == columns.end()) columns.push_back(c);
                s.widths[c] = std::clamp(w, 0, 2000);
            }
            i = j + 1;
        }
        if (columns.size() > 1) s.columns = columns;
    }
    g_iniStore.baseline = ParseKeyMap(SerializeKnownSettings());
}

namespace {

std::string SerializeKnownSettings() {
    const Settings& s = g.settings;
    std::string text;
    text += AlternateSettingsText();
    text += "big_layout=" + BigLayoutText() + "\ncompact_placement=" + CompactPlacementText() + "\n";
    text += "web_port=" + std::to_string(s.webPort) + "\nweb_start=" + std::to_string(s.webStart) + "\n";
    text += "web_away=" + std::to_string(s.webAway) + "\nweb_away_agreed=" + std::to_string(s.webAwayAgreed) +
            "\nweb_away_port=" + std::to_string(s.webAwayPort) + "\nweb_code=" + s.webCode + "\nweb_hosts=" + s.webHosts + "\n";
    text += "web_share=" + std::to_string(s.webShare) + "\nweb_share_id=" + s.webShareId + "\n";
    for (size_t i = 0; i < s.folders.size(); ++i)
        text += "folder" + std::to_string(i) + "=" + compat::Narrow(s.folders[i].c_str()) + "\n";
    text += "folders_chosen=" + std::to_string(s.foldersChosen ? 1 : 0) + "\n";
    text += "music_default_checked=" + std::to_string(s.musicDefaultChecked ? 1 : 0) + "\n";
    text += "inbox_enabled=" + std::to_string(s.inboxEnabled) + "\n";
    text += "steam_offered=" + std::to_string(s.steamOffered) + "\n";
    text += "volume=" + std::to_string((int)std::lround(s.volume * 100)) + "\n";
    text += "speed=" + FloatText((float)s.speed) + "\ntempo=" + FloatText((float)s.tempo) + "\ntuning_hz=" + FloatText((float)s.tuningHz) + "\n";
    text += "shuffle=" + std::to_string(s.shuffle) + "\nexclusive=" + std::to_string(s.exclusive) + "\n";
    text += "upmix=" + std::to_string(s.upmix) + "\n";
    text += "skip_aware_shuffle=" + std::to_string(s.skipAwareShuffle) + "\n";
    text += "radio=" + std::to_string(s.radio) + "\n";
    text += "taste=" + std::to_string(s.taste) + "\n";
    TrackId resume = s.resumeOn ? (g.playing != kNone ? g.playing : g.resumeTrack) : kNone;
    bool haveResume = g_lib.Contains(resume);
    double resumePosition = g.playing != kNone ? g.engine.Position() : g.resumePosition;
    int resumeIndex = g.playing != kNone ? g.queuePos : g.resumeIndex;
    text += "resume_on=" + std::to_string(s.resumeOn) + "\nresume_in_song=" + std::to_string(s.resumeInSong) +
            "\nresume_play=" + std::to_string(s.resumePlay) + "\nresume_path=" +
            (haveResume ? compat::Narrow(g_lib.Path(resume).c_str()) : std::string()) +
            "\nresume_position=" + FloatText(haveResume && std::isfinite(resumePosition) ? (float)std::max(0.0, resumePosition) : 0) +
            "\nresume_index=" + std::to_string(haveResume ? resumeIndex : -1) + "\n";
    // The playing song counts as left where it is, so it is offered next time too.
    auto spots = g.spots;
    if (s.resumeOn && g_lib.Contains(g.playing) && !RadioPlaying()) {
        std::erase_if(spots, [](const auto& spot) { return spot.first == g.playing; });
        double at = g.engine.Position(), duration = g_lib[g.playing].Duration();
        if (std::isfinite(at) && at >= 5 && (duration <= 0 || at < duration - 5)) spots.insert(spots.begin(), {g.playing, at});
    }
    for (size_t i = 0; s.resumeOn && i < spots.size() && i < 12; ++i)
        if (g_lib.Contains(spots[i].first))
            text += "spot_" + std::to_string(i) + "=" + FloatText((float)spots[i].second) + "|" +
                    compat::Narrow(g_lib.Path(spots[i].first).c_str()) + "\n";
    for (size_t i = 0; i < s.snoozed.size(); ++i)
        text += "rediscover_snoozed_" + std::to_string(i) + "=" + std::to_string(s.snoozed[i].second) + "|" +
                compat::Narrow(s.snoozed[i].first.c_str()) + "\n";
    for (const auto& [key, section] : s.sections)
        text += "section_" + ToUtf8(key) + "=" + std::to_string((int64_t)std::llround(section.start * 1000)) + "," +
                std::to_string((int64_t)std::llround(section.end * 1000)) + "," + std::to_string(section.on) + "\n";
    for (const auto& [key, encoded] : s.userChapters)
        if (!encoded.empty()) text += "chapters_" + ToUtf8(key) + "=" + ToUtf8(encoded) + "\n";
    text += "repeat=" + std::to_string((int)s.repeat) + "\nui_theme=" + std::to_string(PackThemeMode(s.defaultTheme) ? 0 : (int)s.defaultTheme) + "\n";
    text += "ui_theme_pack=" + PackThemeKey(s.defaultTheme) + "\n";
    text += "preference_saving=" + std::to_string((int)s.preferenceSaving) + "\npreference_saving_chosen=" + std::to_string(s.preferenceSavingChosen) +
            "\nsuggestion_last_review=" + std::to_string(s.suggestionLastReview) + "\n";
    text += "group_albums=" + std::to_string(s.groupAlbums) + "\n";
    if (!s.collapsedGroups.empty()) {
        std::vector<uint64_t> keys(s.collapsedGroups.begin(), s.collapsedGroups.end());
        std::sort(keys.begin(), keys.end());
        text += "collapsed_albums=";
        char buf[20];
        for (size_t i = 0; i < keys.size(); ++i) {
            if (i) text += ',';
            snprintf(buf, sizeof(buf), "%llx", (unsigned long long)keys[i]);
            text += buf;
        }
        text += "\n";
    }
    text += "now_playing_album=" + std::to_string(s.npAlbumOnly) + "\n";
    text += "group_auto_tabs=" + std::to_string(s.groupAutoTabs) + "\n";
    text += "essential_menus=" + std::to_string(s.essentialMenus) + "\n";
    text += "musicbrainz_lookup=" + std::to_string(s.musicBrainzLookup) + "\n";
    text += "steam_sound_effects=" + std::to_string(s.steamSoundEffects) + "\n";
    text += "ask_uninstalled_games=" + std::to_string(s.askRemoveUninstalledGames) + "\n";
    const online::Settings& net = online::Config();
    text += "online_covers_deezer=" + std::to_string(net.covers[0]) + "\nonline_covers_itunes=" +
            std::to_string(net.covers[1]) + "\nonline_covers_musicbrainz=" + std::to_string(net.covers[2]) +
            "\nonline_cover_first=" + std::to_string(net.coverFirst) + "\nonline_cover_save=" +
            std::to_string(net.coverSave) + "\nonline_cover_overwrite=" + std::to_string(net.coverOverwrite) +
            "\nonline_auto_covers=" + std::to_string(net.autoCovers) +
            "\nonline_lyrics_lrclib=" + std::to_string(net.lyrics[0]) + "\nonline_lyrics_ovh=" + std::to_string(net.lyrics[1]) +
            "\nonline_artist_info=" + std::to_string(net.artistInfo) +
            "\nonline_album_tags=" + std::to_string(net.albumTags) +
            "\nonline_chapters=" + std::to_string(net.chapters) +
            "\nonline_accurate_rip=" + std::to_string(net.accurateRip) +
            "\nonline_save_music=" + std::to_string(net.saveMusic) +
            "\nonline_search_music=" + std::to_string(net.searchMusic) +
            "\nonline_search_save=" + std::to_string(net.searchSave) +
            "\nonline_release_radar=" + std::to_string(net.releaseRadar) +
            "\nonline_discover_radio=" + std::to_string(net.discoverRadio) + "\n";
    text += "output_device=" + s.outputDevice + "\n";
    text += "view_size=" + std::to_string((int)s.defaultSize) + "\n";
    // The layout keys hold the saved default layout: a Preferences or Customize-layout change
    // writes them at once, and the live layout starts from them on the next start.
    text += "layout_dock=" + std::to_string(s.defaultLayout.dock) + "\n";
    text += "layout_wave_size=" + std::to_string(s.defaultLayout.waveSize) + "\n";
    text += "layout_wave_row=" + std::to_string(s.defaultLayout.waveOwnRow) + "\n";
    text += "layout_large_cover=" + std::to_string(s.defaultLayout.largeCover) + "\n";
    text += "layout_up_next=" + std::to_string(s.defaultLayout.upNext) + "\n";
    text += "layout_panels_left=" + std::to_string(s.defaultLayout.panelsLeft) + "\n";
    text += "layout_menu_bar=" + std::to_string(s.defaultLayout.menuBar) + "\n";
    text += "layout_tab_counts=" + std::to_string(s.defaultLayout.tabCounts) + "\n";
    text += "layout_status_details=" + std::to_string(s.defaultLayout.statusDetails) + "\n";
    text += "layout_revision=2\n";
    text += "layout_hints=" + std::to_string(s.defaultLayout.hints) + "\n";
    text += "layout_hidden=" + std::to_string(s.defaultLayout.hiddenParts) + "\n";
    text += "layout_side_width=" + std::to_string(s.defaultLayout.sideWidth) + "\n";
    text += "layout_pad=" + std::to_string(s.defaultLayout.pad) + "\n";
    text += "layout_bar=" + std::to_string(s.layoutBar) + "\n";
    text += "quick_bar=" + std::to_string(s.quickBar) + "\n";
    if (!s.quickBarItems.empty()) text += "quick_bar_items=" + s.quickBarItems + "\n";
    text += "album_sort=" + std::to_string((int)s.albumSort) + "\n";
    text += "quick_filters=" + std::to_string(s.quickFilters) + "\n";
    text += "show_library_playlists=" + std::to_string(s.showLibraryPlaylists) + "\n";
    text += "side_vertical_wave=" + std::to_string(s.sideVerticalWave) + "\n";
    text += "side_details=" + std::to_string(s.sideDetails) + "\n";
    text += "primary_play=" + std::to_string(s.primaryPlay) + "\n";
    text += "calm_mood=" + std::to_string(s.calmMood) + "\n";
    text += "title_spill=" + std::to_string(s.titleSpill) + "\n";
    text += "fav_gutter=" + std::to_string(s.favGutter) + "\n";
    text += "mix_info=" + std::to_string(s.mixInfo) + "\n";
    auto writeCustom = [&](bool dark, const char* pfx) {
        const ThemeCustomColors& c = CustomThemeColors(dark);
        auto emit = [&](const char* name, Rgb rgb) {
            if (rgb == kNoRgb) return;
            char hex[16];
            snprintf(hex, sizeof(hex), "#%06X", (unsigned)(rgb & 0xFFFFFFu));
            text += std::string(pfx) + name + "=" + hex + "\n";
        };
        emit("accent", c.accent); emit("bg", c.bg); emit("surface", c.surface); emit("surface2", c.surface2);
        emit("border", c.border); emit("text", c.text); emit("sub", c.sub); emit("select", c.select);
        emit("playing", c.playing);
    };
    writeCustom(false, "theme_light_");
    writeCustom(true, "theme_dark_");
    for (int i = 0; i < ui::kSavedLayouts; ++i)
        if (!s.savedLayouts[i].empty()) text += "layout_saved" + std::to_string(i + 1) + "=" + s.savedLayouts[i] + "\n";
    text += "points_chip=" + std::to_string(s.defaultLayout.points) + "\n";
    text += "packs_on=" + s.packsOn + "\nhelpers_on=" + s.helpersOn + "\n";
    for (const auto& [id, record] : s.helperTrust) text += "helper_trust." + id + "=" + record + "\n";
    for (const keymap::Binding& b : s.keyChanges)
        text += std::string(b.scope == keymap::Scope::Global ? "key_global." : "key_window.") +
                compat::Narrow(keymap::Text(b.key).c_str()) + "=" + compat::Narrow(b.command.c_str()) + "\n";
    text += "lyrics_panel=" + std::to_string(s.lyricsPanel) + "\n";
    text += "games_ntt_guesses=";
    for (size_t i = 0; i < s.nttGuesses.size(); ++i) text += (i ? "," : "") + std::to_string(s.nttGuesses[i]);
    text += "\ngames_ntt_streak=" + std::to_string(s.nttStreak) + "\ngames_ntt_best=" + std::to_string(s.nttBest) +
            "\ngames_wcf_streak=" + std::to_string(s.wcfStreak) + "\ngames_wcf_best=" + std::to_string(s.wcfBest) +
            "\npong_collision=" + std::to_string(s.pongCollision) + "\n";
    text += "time_remaining=" + std::to_string(s.timeRemaining) + "\nalways_on_top=" + std::to_string(s.alwaysOnTop) + "\n";
    text += "gpu_drawing=" + std::to_string(s.gpuDrawing) + "\n";
    text += "lightweight_shows=" + std::to_string(s.lightweightShows) + "\nlightweight_numpad=" +
            std::to_string(s.lightweightNumpad) + "\nlightweight_pause_work=" + std::to_string(s.lightweightPause) +
            "\nlightweight_trim=" + std::to_string(s.lightweightTrim) + "\n";
    text += "live_waveform=" + std::to_string(s.liveWaveform) + "\n";
    text += "waveform=" + std::to_string(s.waveform) + "\n";
    text += "live_fountain=" + std::to_string(s.liveFountain) + "\n";
    text += "cover_fade=" + std::to_string(s.coverFade) + "\n";
    text += "full_live_waveform=" + std::to_string(s.fullLiveWaveform) + "\n";
    text += "wave_60fps=" + std::to_string(s.wave60Fps) + "\n";
    text += "fun=" + std::to_string(mystery::FunToSave()) + "\n";
    text += "band_wave_size=" + std::to_string(s.bandWaveSize) + "\n";
    text += "mood_wave_colors=" + std::to_string(s.moodWaveColors) + "\nwave_color=" + std::to_string(s.waveColor) +
            "\nwave_rest_color=" + std::to_string(s.waveRestColor) + "\n";
    text += "album_colors=" + std::to_string((int)AlbumColourConfig().mode) +
            "\nalbum_color_strength=" + std::to_string(AlbumColourConfig().strength) +
            "\ntrack_feel=" + std::to_string(atmosphere::TrackFeelConfig().enabled) +
            "\ntrack_feel_strength=" + std::to_string(atmosphere::TrackFeelConfig().strength) + "\n";
    text += "seek_style=" + std::to_string(s.seekStyle) + "\nmood_colors=" + std::to_string(s.moodColors) +
            "\nsmooth_seek=" + std::to_string(s.smoothSeek) + "\nwave_reflection=" +
            std::to_string(s.waveReflection) + "\nwave_full_height=" + std::to_string(s.waveFullHeight) +
            "\nseek_glow=" + std::to_string(s.seekGlow) + "\npause_fade=" + std::to_string(s.pauseFade) +
            "\nsmooth_scroll=" + std::to_string(s.smoothScroll) + "\n";
    text += "format_title=" + ToUtf8(s.fmtTitle) + "\nformat_subtitle=" + ToUtf8(s.fmtSub) + "\nformat_status=" + ToUtf8(s.fmtStatus) +
            "\nformat_window=" + ToUtf8(s.fmtWindow) + "\n";
    text += "sound_effects=" + std::to_string(s.soundEffects) + "\nrobotic_sounds=" + std::to_string(s.roboticSounds) + "\n";
    text += "convert_recycle=" + std::to_string(s.convertRecycle) + "\nconvert_show_originals=" + std::to_string(s.convertShowOriginals) +
            "\nconvert_undo_days=" + std::to_string(s.convertMemory) + "\nconvert_format=" + std::to_string(s.convertFormat) +
            "\nconvert_replace=" + std::to_string(s.convertReplace) + "\nconvert_into_folder=" + std::to_string(s.convertIntoFolder) +
            "\nconvert_folder=" + compat::Narrow(s.convertFolder.c_str()) + "\n";
    text += "rip_format=" + std::to_string(s.ripFlac ? 0 : 1) + "\nrip_folder=" + compat::Narrow(s.ripFolder.c_str()) +
            "\nrip_offset=" + std::to_string(s.ripOffset) + "\n";
    text += "sync_folder=" + compat::Narrow(s.syncFolder.c_str()) + "\n";
    text += "organize_folder=" + compat::Narrow(s.organizeFolder.c_str()) + "\norganize_pattern=" +
            compat::Narrow(s.organizePattern.c_str()) + "\n";
    text += "copy_folder=" + compat::Narrow(s.copyFolder.c_str()) + "\ncopy_pattern=" + compat::Narrow(s.copyPattern.c_str()) +
            "\ncopy_format=" + std::to_string(s.copyFormat) + "\n";
    text += "scrobbling_paused=" + std::to_string(listenbrainz::Paused()) +
            "\nscrobbling_now_playing=" + std::to_string(listenbrainz::SendNowPlaying()) +
            "\ndiscord_status=" + std::to_string((int)discord::Mode()) +
            "\ndiscord_cover_host=" + std::to_string(coverupload::HostEnabled()) +
            "\ndiscord_cover_upload=" + compat::Narrow(coverupload::Command().c_str()) + "\n";
    text += "library_view=" + std::to_string((int)s.defaultLibraryMode) + "\nlibrary_browser=" + std::to_string(s.defaultBrowserVisible) +
            "\nbrowser_fields=" + std::to_string(s.browserFields[0]) + "," + std::to_string(s.browserFields[1]) + "," +
            std::to_string(s.browserFields[2]) + "\nbrowser_height=" + std::to_string(s.defaultBrowserHeight) +
            "\ncover_size=" + std::to_string(s.defaultCoverSize) + "\n";
    text += "window_width=" + std::to_string(s.windowW) + "\nwindow_height=" + std::to_string(s.windowH) + "\n";
    text += "maximized=" + std::to_string(s.maximized) + "\nactive_tab=" + std::to_string(g.active) + "\n";
    text += "rg_enabled=" + std::to_string(s.rg.on) + "\nrg_mode=" + std::to_string((int)s.rg.mode) + "\nrg_preamp=" + FloatText(s.rg.preamp) +
            "\nrg_preamp_noinfo=" + FloatText(s.rg.preampNoInfo) + "\nrg_keep=" + FloatText(s.rg.keep) +
            "\nrg_autoscan=" + std::to_string(s.rgAutoScan) + "\nrg_estimate=" + std::to_string(s.rgEstimate) + "\n";
    text += EqText(HeadphonesGlobalEq());
    if (!s.customEqPresets.empty()) {
        size_t n = std::min<size_t>(s.customEqPresets.size(), 64);
        text += "eq_preset_count=" + std::to_string(n) + "\n";
        for (size_t i = 0; i < n; ++i) {
            std::string pfx = "eq_preset_" + std::to_string(i + 1) + "_";
            text += pfx + "name=" + compat::Narrow(s.customEqPresets[i].name.c_str()) + "\n";
            text += EqTextPrefixed(pfx, s.customEqPresets[i].eq);
        }
    }
    text += "reverb=" + std::to_string((int)s.reverb.preset) + "\nreverb_amount=" + FloatText(s.reverb.mix) +
            "\nloudness_compensation=" + std::to_string(s.loudnessComp) + "\nnight_mode=" + std::to_string(s.nightMode) +
            "\nloops=" + std::to_string(s.loops) + "\n";
    text += "volume_curve=" + std::to_string(s.volumeCurve) + "\nsoftware_volume=" + std::to_string(s.softwareVolume) +
            "\nvolume_wedge=" + std::to_string(s.volumeWedge) + "\nbattery_status=" + std::to_string(s.batteryStatus) +
            "\ncrossfade=" + std::to_string(s.crossfade) + "\ncrossfade_albums=" + std::to_string(s.crossfadeAlbums) +
            "\nfollow_ups=" + std::to_string(s.followUps) +
            "\ncover_gap=" + std::to_string(s.coverGap) + "\n";
    text += "bitcrush=" + std::to_string(s.bitcrush.enabled) + "\nbitcrush_bits=" + std::to_string(s.bitcrush.bits) +
            "\nbitcrush_rate=" + std::to_string(BitcrushRateIndex(s.bitcrush.rate)) +
            "\nbitcrush_mix=" + FloatText(s.bitcrush.mix) + "\n";
    text += "list_columns=";
    for (size_t i = 0; i < s.columns.size(); ++i) {
        const int column = s.columns[i];
        const std::string key = column < ui::kColumnCount ? std::to_string(column) : PackColumnKey(column);
        text += (i ? "," : "") + key + ":" + std::to_string(s.widths[column]);
    }
    text += "\n";
    return text;
}

}  // namespace

void SaveSettings() {
    if (g.safeMode) return;
    SaveHeadphoneProfiles();
    auto current = ParseKeyMap(SerializeKnownSettings());
    const bool sameProfile = g_iniStore.loaded && g_iniStore.path == g.settingsPath;
    if (!sameProfile) {
        std::string diskBytes;
        if (ReadAllBytes(g.settingsPath, diskBytes) == IniReadStatus::Error) return;
        g_iniStore.path = g.settingsPath;
        g_iniStore.loaded = true;
        g_iniStore.fingerprint = ini::Fingerprint(diskBytes);
        g_iniStore.doc.Parse(diskBytes, false);
        g_iniStore.baseline.clear();
    }

    ini::Patch<char> patch;
    if (!sameProfile) {
        for (const auto& [k, v] : current) patch.RecordSet("", k, v);
    } else {
        for (const auto& [k, v] : current) {
            auto it = g_iniStore.baseline.find(k);
            if (it == g_iniStore.baseline.end() || it->second != v) patch.RecordSet("", k, v);
        }
        for (const auto& [k, _] : g_iniStore.baseline) {
            if (!current.contains(k)) patch.RecordDeleteKey("", k);
        }
    }

    std::string diskBytes;
    const IniReadStatus readStatus = ReadAllBytes(g.settingsPath, diskBytes);
    if (readStatus == IniReadStatus::Error) return;
    const bool fileExists = readStatus == IniReadStatus::Ok;
    if (patch.Empty() && fileExists) return;
    if (!fileExists && patch.Empty()) {
        // Brand-new profile with no changes yet: write the current settings so the file exists.
        for (const auto& [k, v] : current) patch.RecordSet("", k, v);
    }

    // Merge-on-save: if settings.ini changed on disk since we last synced, re-parse it and apply
    // only our changed keys so external edits, comments, and unknown keys survive intact.
    if (fileExists && ini::Fingerprint(diskBytes) != g_iniStore.fingerprint)
        g_iniStore.doc.Parse(diskBytes, false);
    if (g_iniStore.doc.sections.empty()) g_iniStore.doc.Parse("# cordinal settings\n", false);
    patch.Apply(g_iniStore.doc);

    const std::string text = g_iniStore.doc.Serialize("\n");
    static std::atomic<unsigned> serial{0};
    std::string path = compat::Narrow(g.settingsPath.c_str());
    std::string temp = path + ".tmp." + std::to_string(getpid()) + "." + std::to_string(++serial);
    if (FILE* f = fopen(temp.c_str(), "wb")) {
        bool ok = fwrite(text.data(), 1, text.size(), f) == text.size();
        ok = ok && fflush(f) == 0 && fsync(fileno(f)) == 0;
        ok = fclose(f) == 0 && ok;
        if (ok && rename(temp.c_str(), path.c_str()) == 0) {
            size_t slash = path.find_last_of('/');
            std::string dir = slash == std::string::npos ? "." : (slash == 0 ? "/" : path.substr(0, slash));
            if (int dfd = open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC); dfd >= 0) {
                fsync(dfd);
                close(dfd);
            }
            g_iniStore.fingerprint = ini::Fingerprint(text);
            g_iniStore.baseline = std::move(current);
        } else {
            remove(temp.c_str());
        }
    }
}

void LoadLibraryFile() {
    g_unreadLibrary.clear();
    const bool hadOriginal = GetFileAttributesW(g.libraryPath.c_str()) != INVALID_FILE_ATTRIBUTES;
    std::wstring preserved;
    bool loaded = LoadLibrary(g.libraryPath, g.playlists, &preserved);
    bool fromBackup = false;
    const bool hadBackup = GetFileAttributesW((g.libraryPath + L".bak").c_str()) != INVALID_FILE_ATTRIBUTES;
    if (!loaded && hadBackup) {
        g_lib = Library();
        g.playlists.clear();
        std::wstring backupPreserved;
        fromBackup = LoadLibrary(g.libraryPath + L".bak", g.playlists, &backupPreserved);
        loaded = fromBackup;
        if (!fromBackup && preserved.empty()) preserved = std::move(backupPreserved);
    }
    // Last, the newest dated copy in library-history, as on Windows (app_settings.cpp, LoadState).
    std::wstring fromSnapshot;
    if (!loaded && (hadOriginal || hadBackup)) {
        g_lib = Library();
        g.playlists.clear();
        fromSnapshot = LoadNewestSnapshot(g.libraryPath, g.playlists);
        loaded = !fromSnapshot.empty();
        if (loaded) g.libraryDirty = true;  // write it back as library.cdb
    }
    if (hadOriginal && !loaded && preserved.empty() &&
        GetFileAttributesW(g.libraryPath.c_str()) != INVALID_FILE_ATTRIBUTES) {
        // Never overwrite an unreadable library.cdb that couldn't be moved aside.
        g_unreadLibrary = g.libraryPath;
    }
    if (hadOriginal && (!loaded || fromBackup || !fromSnapshot.empty())) {
        // The unreadable file is kept beside itself by LoadLibrary; say where it went instead of
        // silently starting with an empty library.
        g.message = fromBackup ? L"Couldn't read library.cdb; using the previous save. "
                  : !fromSnapshot.empty() ? L"library.cdb and its backup couldn't be read; using the copy saved " +
                                                FileNameOf(fromSnapshot).substr(8, 10) + L". "
                                          : L"Couldn't read library.cdb; the library starts empty. ";
        g.message += preserved.empty() ? L"The file is still in place."
                                       : L"The unreadable file was kept as " + FileNameOf(preserved) + L".";
        g.messageUntil = SDL_GetTicks() + 15000;
    }
    if (!loaded) {
        g_lib = Library();
        g.playlists.clear();
        EnsureSpecialPlaylists();
        for (auto& [name, a] : DefaultAutoPlaylists()) {
            Playlist p{name, {}, PlaylistKind::Auto};
            p.rules = SerializeAutoPlaylist(a);
            g.playlists.push_back(std::move(p));
        }
        g.libraryDirty = true;
    }
    EnsureSpecialPlaylists();
    if (g.settings.resumeOn && !g.settings.resumePath.empty()) {
        TrackId id = g_lib.Find(g.settings.resumePath);
        if (g_lib.Contains(id)) {
            g.resumeTrack = id;
            g.resumePosition = g.settings.resumePosition;
            g.resumeIndex = g.settings.resumeIndex;
        }
    }
    for (const auto& [path, at] : g.settings.spots)
        if (TrackId id = g_lib.Find(path); g.settings.resumeOn && g_lib.Contains(id) && g.spots.size() < 12)
            g.spots.emplace_back(id, at);
    if (!PointsInitialized()) {
        GrantBackPayIfNeeded();
        g.libraryDirty = true;
    }
    std::vector<TrackId> unloaded;
    for (TrackId id = 0; id < (TrackId)g_lib.Count(); ++id)
        if (!g_lib[id].Loaded() && (g_lib[id].InLibrary() ||
            (g_lib[id].flags & (Track::kInbox | Track::kMissing)) == Track::kInbox)) unloaded.push_back(id);
    QueueTags(unloaded);
}

void SaveLibraryFile(bool force) {
    if (!force && !g.libraryDirty) return;
    if (!g_unreadLibrary.empty() && g_unreadLibrary == g.libraryPath &&
        GetFileAttributesW(g_unreadLibrary.c_str()) != INVALID_FILE_ATTRIBUTES) {
        g.lastSave = SDL_GetTicks();
        return;
    }
    g_unreadLibrary.clear();
    if (SaveLibrary(g.libraryPath, g.playlists)) {
        g.libraryDirty = false;
        KeepLibrarySnapshot(g.libraryPath);  // once a day; a failed copy only skips that day
        SyncLibrarySaved();                  // the sync bookkeeping that matches this save
    }
    g.lastSave = SDL_GetTicks();
}

}  // namespace lx
