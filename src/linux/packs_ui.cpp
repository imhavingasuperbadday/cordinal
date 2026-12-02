// Packs on Linux (View > Packs), as the Windows build's app_packs.cpp for what this build can apply: a pack is
// a folder, or a .cordpack (a ZIP), in ~/.local/share/cordinal/packs (docs/plugins.md). They are read and
// checked by packs.cpp (nothing in a pack is ever run); each can be turned on and off, installed from a file or
// a folder, and shown with what it holds and what was left out. While a pack is on, its window title, status
// bar and now playing patterns replace the user's own (which stay saved), its title functions ($define ...)
// and fields join the built-in ones, and its themes with their sounds, auto-playlists, key bindings and EQ
// presets are offered. Columns and column sets join the header menu; layout presets join Customize layout.
// Its group headers and tray tip apply as on Windows (the last pack that sets them wins). Fonts load
// privately while their pack is on; global keys use the desktop shortcut portal.
#include "alternate_ui.h"
#include "ui_internal.h"
#include "dbus.h"
#include "draw.h"
#include "dsp.h"
#include "packs.h"
#include "panels.h"
#include "titleformat.h"

#include <cwctype>

#include <deque>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

namespace lx {
namespace {

constexpr size_t kMaxFile = 8u << 20, kMaxPackBytes = 32u << 20, kMaxFiles = 256, kMaxPacks = 64;

struct Loaded {
    Pack pack;
    bool on = false;
    std::vector<TitleFunction> functions;
    std::vector<std::wstring> fontWarnings;
};
std::vector<std::unique_ptr<Loaded>> g_packs;

fs::path PacksDir() { return fs::path(compat::Narrow(g.dataDir.c_str())) / "packs"; }

bool ReadBytes(const fs::path& path, size_t max, std::string& out) {
    std::error_code ec;
    auto size = fs::file_size(path, ec);
    if (ec || size > max) return false;
    std::ifstream f(path, std::ios::binary);
    out.assign((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return f.good() || f.eof();
}

std::wstring LowerPath(std::string name) {
    std::wstring w = compat::Widen(name.c_str());
    for (auto& c : w) c = (wchar_t)std::towlower(c);
    return w;
}

bool ReadFolder(const fs::path& dir, const std::wstring& prefix, int depth, std::vector<PackEntry>& out, size_t& total, std::wstring& error) {
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        std::wstring name = LowerPath(entry.path().filename().string());
        if (entry.is_directory(ec)) {
            if (depth < 2 && !ReadFolder(entry.path(), prefix + name + L"/", depth + 1, out, total, error)) return false;
        } else if (out.size() >= kMaxFiles) {
            error = L"it has more than 256 files";
            return false;
        } else {
            PackEntry e{prefix + name, {}};
            if (!ReadBytes(entry.path(), kMaxFile, e.bytes)) {
                error = e.path + L" can't be read, or is larger than 8 MB";
                return false;
            }
            if ((total += e.bytes.size()) > kMaxPackBytes) {
                error = L"it is larger than 32 MB";
                return false;
            }
            out.push_back(std::move(e));
        }
    }
    return true;
}

std::string Lowered(std::string s) {
    for (char& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

std::unique_ptr<Loaded> ReadPackAt(const fs::path& path, const std::wstring& id, bool archive) {
    std::vector<PackEntry> files;
    std::wstring error;
    size_t total = 0;
    if (archive) {
        std::string zip;
        if (!ReadBytes(path, kMaxPackBytes, zip)) error = L"it can't be read, or is larger than 32 MB";
        else ReadPackZip(zip, files, error);
    } else {
        ReadFolder(path, L"", 0, files, total, error);
    }
    auto loaded = std::make_unique<Loaded>();
    loaded->pack = error.empty() ? ParsePack(id, files) : Pack{};
    loaded->pack.id = id;
    if (!error.empty()) loaded->pack.name = id, loaded->pack.error = error;
    std::vector<std::wstring> problems;
    loaded->functions = ParseTitleFunctions(loaded->pack.functions, problems);
    for (auto& p : problems) loaded->pack.warnings.push_back(L"functions.tf: " + p);
    return loaded;
}

std::vector<std::wstring> SplitList(const std::string& text) {
    std::vector<std::wstring> out;
    for (size_t i = 0; i < text.size();) {
        size_t end = text.find('|', i);
        if (end == std::string::npos) end = text.size();
        if (end > i) out.push_back(compat::Widen(text.substr(i, end - i).c_str()));
        i = end + 1;
    }
    return out;
}

void SaveOn() {
    std::string list;
    for (auto& p : g_packs)
        if (p->on) list += (list.empty() ? "" : "|") + compat::Narrow(p->pack.id.c_str());
    g.settings.packsOn = list;
    SaveSettings();
}

std::vector<std::wstring> g_themeKeys;  // "pack/theme" of each pack theme, in ThemeMode order from Count
std::deque<std::wstring> g_themeNames;  // their menu names
std::vector<const PackTheme*> g_themes;
std::vector<std::pair<std::wstring, std::wstring>> g_fields;  // a pack's %name% and its format; the later pack's wins
std::vector<const PackAutoPlaylist*> g_autoPlaylists;
bool g_themesApplied = false;
std::vector<PackColumn> g_columns;
std::vector<std::string> g_columnKeys;
std::vector<const PackColumnSet*> g_columnSets;
std::vector<const PackLayout*> g_layouts;

// Encode the stable pack/key name so commas, colons and Unicode cannot break settings.ini.
std::string ColumnKey(const Pack& pack, const PackColumn& column) {
    std::string out = "p";
    for (unsigned char c : ToUtf8(pack.id + L"/" + column.key)) {
        out += "0123456789abcdef"[c >> 4];
        out += "0123456789abcdef"[c & 15];
    }
    return out;
}

void ApplyColumns() {
    const auto oldKeys = g_columnKeys;
    const auto oldWidths = g.settings.widths;
    auto oldColumns = g.settings.columns;
    g_columns.clear();
    g_columnKeys.clear();
    g_columnSets.clear();
    g_layouts.clear();
    for (auto& p : g_packs) if (p->on) {
        for (const auto& c : p->pack.columns) {
            g_columns.push_back(c);
            g_columnKeys.push_back(ColumnKey(p->pack, c));
        }
        for (const auto& set : p->pack.columnSets) g_columnSets.push_back(&set);
        for (const auto& layout : p->pack.layouts) g_layouts.push_back(&layout);
    }
    g.settings.widths.assign(ColumnTotal(), 0);
    auto remap = [&](int c) {
        if (c < ui::kColumnCount) return c;
        size_t i = (size_t)(c - ui::kColumnCount);
        return i < oldKeys.size() ? PackColumnType(oldKeys[i]) : -1;
    };
    g.settings.columns.clear();
    for (int c : oldColumns) {
        int mapped = remap(c);
        if (mapped >= 0) {
            g.settings.columns.push_back(mapped);
            g.settings.widths[mapped] = c < (int)oldWidths.size() ? oldWidths[c] : 0;
        }
    }
    // LoadSettings runs before packs are known. Resolve its named columns only on the first apply.
    if (!g.settings.savedPackColumns.empty()) {
        std::string text = std::move(g.settings.savedPackColumns);
        g.settings.savedPackColumns.clear();
        std::vector<int> columns{0};
        for (size_t at = 0; at < text.size();) {
            size_t end = std::min(text.find(',', at), text.size());
            std::string entry = text.substr(at, end - at);
            size_t colon = entry.find(':');
            std::string key = entry.substr(0, colon);
            int c = key.starts_with("p") ? PackColumnType(key) : atoi(key.c_str());
            if (c >= 0 && c < ColumnTotal()) {
                if (c && std::find(columns.begin(), columns.end(), c) == columns.end()) columns.push_back(c);
                if (colon != std::string::npos) g.settings.widths[c] = std::clamp(atoi(entry.c_str() + colon + 1), 0, 2000);
            }
            at = end + 1;
        }
        if (columns.size() > 1) g.settings.columns = std::move(columns);
    }
    for (auto& playlist : g.playlists) playlist.sortColumn = remap(playlist.sortColumn);
    AlternateCatalogChanged();
    InvalidateCellCache();
    if (!g.playlists.empty()) RebuildRows();
}

std::wstring ThemeKeyOf(ThemeMode mode) {
    int k = (int)mode - (int)ThemeMode::Count;
    return k >= 0 && k < (int)g_themeKeys.size() ? g_themeKeys[k] : L"";
}

ThemeMode ThemeByKey(const std::wstring& key, ThemeMode fallback) {
    for (size_t k = 0; k < g_themeKeys.size(); ++k)
        if (!key.empty() && _wcsicmp(g_themeKeys[k].c_str(), key.c_str()) == 0) return (ThemeMode)((int)ThemeMode::Count + (int)k);
    return fallback;
}

std::wstring EscapeAmp(const std::wstring& text) {
    std::wstring out;
    for (wchar_t c : text) out += c == L'&' ? L"&&" : std::wstring(1, c);
    return out;
}

// A pack's key, as the Windows build reads keys.ini (app_packs.cpp): "Ctrl+Shift+N", "Alt+F4", "F5". A letter,
// digit or other typed key needs Ctrl or Alt, so a pack can't take typing away.
struct Binding {
    SDL_Keycode key = 0;
    bool ctrl = false, shift = false, alt = false;
    std::wstring command;  // "Playback > Next", or the item's name alone
};
std::vector<Binding> g_bindings;
std::vector<std::pair<const Loaded*, std::wstring>> g_keyWarnings;

bool ParseKeys(std::wstring text, Binding& out) {
    std::replace(text.begin(), text.end(), L'_', L' ');  // the ini reader turns spaces in a key into '_'
    for (size_t at = 0;;) {
        size_t plus = text.find(L'+', at);
        if (plus == text.size() - 1) plus = std::wstring::npos;  // "Ctrl++": the key itself is '+'
        std::wstring part = text.substr(at, plus == std::wstring::npos ? std::wstring::npos : plus - at);
        part.erase(0, part.find_first_not_of(L' '));
        part.erase(part.find_last_not_of(L' ') + 1);
        for (auto& c : part) c = (wchar_t)towlower(c);
        if (plus != std::wstring::npos) {
            if (part == L"ctrl" || part == L"control") out.ctrl = true;
            else if (part == L"shift") out.shift = true;
            else if (part == L"alt") out.alt = true;
            else return false;
            at = plus + 1;
            continue;
        }
        static const struct { const wchar_t* name; SDL_Keycode key; } names[] = {
            {L"space", SDLK_SPACE}, {L"enter", SDLK_RETURN}, {L"tab", SDLK_TAB}, {L"esc", SDLK_ESCAPE}, {L"escape", SDLK_ESCAPE},
            {L"backspace", SDLK_BACKSPACE}, {L"delete", SDLK_DELETE}, {L"del", SDLK_DELETE}, {L"insert", SDLK_INSERT},
            {L"ins", SDLK_INSERT}, {L"home", SDLK_HOME}, {L"end", SDLK_END}, {L"pageup", SDLK_PAGEUP}, {L"pgup", SDLK_PAGEUP},
            {L"pagedown", SDLK_PAGEDOWN}, {L"pgdn", SDLK_PAGEDOWN}, {L"up", SDLK_UP}, {L"down", SDLK_DOWN}, {L"left", SDLK_LEFT},
            {L"right", SDLK_RIGHT}, {L"plus", SDLK_EQUALS}, {L"+", SDLK_EQUALS}, {L"minus", SDLK_MINUS}, {L"-", SDLK_MINUS},
            {L"comma", SDLK_COMMA}, {L",", SDLK_COMMA}, {L"period", SDLK_PERIOD}, {L".", SDLK_PERIOD},
            {L"playpause", SDLK_MEDIA_PLAY_PAUSE}, {L"mediaplaypause", SDLK_MEDIA_PLAY_PAUSE}, {L"medianext", SDLK_MEDIA_NEXT_TRACK},
            {L"mediaprevious", SDLK_MEDIA_PREVIOUS_TRACK}, {L"mediaprev", SDLK_MEDIA_PREVIOUS_TRACK}, {L"mediastop", SDLK_MEDIA_STOP},
            {L"volumeup", SDLK_VOLUMEUP}, {L"volumedown", SDLK_VOLUMEDOWN}, {L"volumemute", SDLK_MUTE}};
        bool function = false, media = false;
        if (part.size() == 1 && iswalnum(part[0])) out.key = (SDL_Keycode)part[0];  // SDL names letters in lowercase
        else if (part.size() >= 2 && part[0] == L'f' && iswdigit(part[1])) {
            int n = (int)wcstol(part.c_str() + 1, nullptr, 10);
            if (n >= 1 && n <= 24) {
                out.key = SDL_GetKeyFromName(("F" + std::to_string(n)).c_str());
                function = true;
            }
        }
        for (const auto& n : names)
            if (part == n.name) {
                out.key = n.key;
                media = n.key == SDLK_MEDIA_PLAY_PAUSE || n.key == SDLK_MEDIA_NEXT_TRACK || n.key == SDLK_MEDIA_PREVIOUS_TRACK ||
                        n.key == SDLK_MEDIA_STOP || n.key == SDLK_VOLUMEUP || n.key == SDLK_VOLUMEDOWN || n.key == SDLK_MUTE;
            }
        return out.key && (out.ctrl || out.alt || function || media);
    }
}

// A menu path as the palette compares them: lowercase, without "..." or '&', with " > " between levels.
std::wstring CommandKey(const std::wstring& s) {
    std::wstring out;
    for (wchar_t ch : s) {
        wchar_t c = ch == L'\x203A' ? L'>' : (wchar_t)towlower(ch);
        if (c == L'&' || c == L'.' || c == L'\x2026') continue;
        if (c == L' ' && (out.empty() || out.back() == L' ' || out.back() == L'>')) continue;
        if (c == L'>' && !out.empty() && out.back() == L' ') out.pop_back();
        out += c;
    }
    while (!out.empty() && out.back() == L' ') out.pop_back();
    return out;
}

// The menu command a key names: its full path, or its name alone when only one item has it. -1: none; -2: two.
int FindCommand(const std::vector<PaletteCommand>& commands, const std::wstring& name) {
    std::wstring want = CommandKey(name);
    // Keep existing pack shortcuts valid after the playback-order command was renamed.
    if (want == L"keep playing like this (radio)" || want == L"playback>keep playing like this (radio)")
        want.erase(want.size() - wcslen(L" (radio)"));
    for (const ui::MovedCommand& m : ui::kMovedToLayoutMenu)  // from View to the Layout menu
        if (want.rfind(m.from, 0) == 0) {
            want = m.to + want.substr(wcslen(m.from));
            break;
        }
    int found = -1;
    for (size_t i = 0; i < commands.size(); ++i) {
        std::wstring label = CommandKey(compat::Widen(commands[i].label.c_str()));
        if (want == CommandKey(compat::Widen((commands[i].path + " > " + commands[i].label).c_str()))) return (int)i;
        if (want == label) found = found == -1 ? (int)i : -2;
    }
    return found;
}

// The portal owns desktop-wide grabs, including under Wayland. All calls are asynchronous and all
// callbacks run on the UI thread. Disconnecting closes the session and any pending consent request.
// Response and Activated count only from the connection that answered our portal calls, so another
// session peer cannot fire a shortcut by sending a look-alike signal straight to this connection.
struct GlobalBinding {
    const Loaded* owner;
    std::string id, trigger;
    std::wstring command;
};
std::vector<GlobalBinding> g_globalBindings;
std::unique_ptr<dbus::Bus> g_shortcutBus;
std::string g_shortcutSession, g_shortcutRequest, g_shortcutPrefix, g_portalOwner;
bool g_creatingSession = false;
bool g_shortcutsBound = false;
std::vector<std::wstring> g_shortcutActivations;
constexpr const char* kPortal = "org.freedesktop.portal.Desktop";
constexpr const char* kPortalPath = "/org/freedesktop/portal/desktop";
constexpr const char* kShortcuts = "org.freedesktop.portal.GlobalShortcuts";

void GlobalWarning(const wchar_t* reason) {
    for (const auto& b : g_globalBindings)
        g_keyWarnings.push_back({b.owner, L"keys.ini: " + b.command + L": " + reason});
    g.redraw = true;
}

void StringOption(dbus::Writer& w, const char* key, const std::string& value) {
    w.Entry(key, "s");
    w.S(value);
}

void ShortcutReply(const dbus::Message* m) {
    if (!m || m->type == dbus::kError) {
        GlobalWarning(L"the desktop global shortcut portal is unavailable");
        g_shortcutRequest.clear();
    } else if (g_portalOwner.empty()) {
        g_portalOwner = m->sender;
    }
}

void SendShortcutRequest(const char* method, const char* sig, const dbus::Writer& body, const char* token) {
    g_shortcutRequest = g_shortcutPrefix + token;
    g_shortcutBus->Call({kPortal, kPortalPath, kShortcuts, method}, sig, body, 5000, ShortcutReply);
}

void BindGlobalKeys() {
    dbus::Writer w;
    w.O(g_shortcutSession);
    dbus::Writer::Array shortcuts = w.Open(8);
    for (const auto& b : g_globalBindings) {
        w.Align(8);
        w.S(b.id);
        dbus::Writer::Array options = w.Open(8);
        StringOption(w, "description", ToUtf8(b.command));
        StringOption(w, "preferred_trigger", b.trigger);
        w.Close(options);
    }
    w.Close(shortcuts);
    w.S("");  // the portal may show its own shortcut chooser
    dbus::Writer::Array options = w.Open(8);
    StringOption(w, "handle_token", "bind");
    w.Close(options);
    SendShortcutRequest("BindShortcuts", "oa(sa{sv})sa{sv}", w, "bind");
}

// Response(ua{sv}) to CreateSession (a session_handle) or BindShortcuts (the shortcuts it accepted).
void ShortcutResponse(const dbus::Message& m) {
    if (m.sig != "ua{sv}" || g_shortcutRequest.empty() || g_shortcutRequest != m.path) return;
    g_shortcutRequest.clear();
    dbus::Reader r = m.Body();
    if (r.U() != 0) {
        GlobalWarning(L"the desktop did not approve these global shortcuts");
        return;
    }
    std::vector<std::string> accepted;
    std::string session;
    for (size_t end = r.Open(8); r.In(end);) {
        r.Struct();
        std::string_view key = r.S(), type = r.G();
        if (key == "shortcuts" && type == "a(sa{sv})") {
            for (size_t list = r.Open(8); r.In(list);) {
                r.Struct();
                accepted.emplace_back(r.S());
                r.Skip("a{sv}");
            }
        } else if (key == "session_handle" && (type == "s" || type == "o")) {
            session = type == "s" ? r.S() : r.O();
        } else {
            r.Skip(type);
        }
    }
    if (!g_creatingSession) {
        for (const auto& b : g_globalBindings)
            if (std::find(accepted.begin(), accepted.end(), b.id) == accepted.end())
                g_keyWarnings.push_back({b.owner, L"keys.ini: the desktop did not bind " + b.command});
        std::erase_if(g_globalBindings, [&](const auto& b) {
            return std::find(accepted.begin(), accepted.end(), b.id) == accepted.end();
        });
        g_shortcutsBound = !g_globalBindings.empty();
        g.redraw = true;
        return;
    }
    g_creatingSession = false;
    g_shortcutSession = session;
    if (g_shortcutSession.empty()) GlobalWarning(L"the desktop returned no shortcut session");
    else BindGlobalKeys();
}

void ShortcutSignal(dbus::Bus&, const dbus::Message& m) {
    if (m.type != dbus::kSignal || g_portalOwner.empty() || m.sender != g_portalOwner) return;
    if (m.iface == "org.freedesktop.portal.Request" && m.member == "Response") return ShortcutResponse(m);
    if (m.iface != kShortcuts || m.member != "Activated" || m.path != kPortalPath || m.sig.rfind("os", 0) != 0) return;
    dbus::Reader r = m.Body();
    std::string_view session = r.O(), id = r.S();
    if (!g_shortcutsBound || g_shortcutSession != session) return;
    for (const auto& b : g_globalBindings) if (b.id == id) {
        g_shortcutActivations.push_back(b.command);
        break;
    }
}

std::string GlobalTrigger(const Binding& b) {
    std::string key;
    if ((b.key >= SDLK_A && b.key <= SDLK_Z) || (b.key >= SDLK_0 && b.key <= SDLK_9))
        key = (char)b.key;
    else {
        const std::pair<SDL_Keycode, const char*> names[] = {
            {SDLK_SPACE, "space"}, {SDLK_RETURN, "Return"}, {SDLK_TAB, "Tab"}, {SDLK_ESCAPE, "Escape"},
            {SDLK_BACKSPACE, "BackSpace"}, {SDLK_DELETE, "Delete"}, {SDLK_INSERT, "Insert"},
            {SDLK_HOME, "Home"}, {SDLK_END, "End"}, {SDLK_PAGEUP, "Prior"}, {SDLK_PAGEDOWN, "Next"},
            {SDLK_UP, "Up"}, {SDLK_DOWN, "Down"}, {SDLK_LEFT, "Left"}, {SDLK_RIGHT, "Right"},
            {SDLK_EQUALS, "equal"}, {SDLK_MINUS, "minus"}, {SDLK_COMMA, "comma"}, {SDLK_PERIOD, "period"},
            {SDLK_MEDIA_PLAY_PAUSE, "XF86AudioPlay"}, {SDLK_MEDIA_NEXT_TRACK, "XF86AudioNext"},
            {SDLK_MEDIA_PREVIOUS_TRACK, "XF86AudioPrev"}, {SDLK_MEDIA_STOP, "XF86AudioStop"},
            {SDLK_VOLUMEUP, "XF86AudioRaiseVolume"}, {SDLK_VOLUMEDOWN, "XF86AudioLowerVolume"},
            {SDLK_MUTE, "XF86AudioMute"}
        };
        for (auto [code, name] : names) if (b.key == code) key = name;
        if (key.empty()) key = SDL_GetKeyName(b.key);  // F1 through F24
    }
    return (b.ctrl ? "CTRL+" : std::string{}) + (b.alt ? "ALT+" : "") + (b.shift ? "SHIFT+" : "") + key;
}

void StartGlobalKeys() {
    if (g_globalBindings.empty()) return;
    g_shortcutBus = dbus::Bus::OpenUser();
    if (!g_shortcutBus) {
        GlobalWarning(L"no desktop session bus is available");
        return;
    }
    g_shortcutBus->onMessage = ShortcutSignal;
    std::string sender = g_shortcutBus->Unique().substr(1);
    std::replace(sender.begin(), sender.end(), '.', '_');
    g_shortcutPrefix = "/org/freedesktop/portal/desktop/request/" + sender + "/";
    for (const char* rule : {"type='signal',sender='org.freedesktop.portal.Desktop',"
                             "interface='org.freedesktop.portal.Request',member='Response'",
                             "type='signal',sender='org.freedesktop.portal.Desktop',path='/org/freedesktop/portal/desktop',"
                             "interface='org.freedesktop.portal.GlobalShortcuts',member='Activated'"}) {
        dbus::Writer w;
        w.S(rule);
        g_shortcutBus->Send({"org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "AddMatch"}, "s", w);
    }
    dbus::Writer w;
    dbus::Writer::Array options = w.Open(8);
    StringOption(w, "handle_token", "create");
    StringOption(w, "session_handle_token", "cordinal");
    w.Close(options);
    g_creatingSession = true;
    SendShortcutRequest("CreateSession", "a{sv}", w, "create");
}

// A keymap key as the portal's trigger ("LOGO+ALT+space", the XDG shortcut spec's names); empty for
// one it has no name for.
std::string PortalTrigger(const keymap::Key& key) {
    static const std::pair<const wchar_t*, const char*> kNames[] = {
        {L"Space", "space"}, {L"Enter", "Return"}, {L"Tab", "Tab"}, {L"Esc", "Escape"}, {L"Backspace", "BackSpace"},
        {L"Delete", "Delete"}, {L"Insert", "Insert"}, {L"Home", "Home"}, {L"End", "End"}, {L"Page Up", "Prior"},
        {L"Page Down", "Next"}, {L"Up", "Up"}, {L"Down", "Down"}, {L"Left", "Left"}, {L"Right", "Right"},
        {L"Pause", "Pause"}, {L"Equals", "equal"}, {L"Minus", "minus"}, {L"Comma", "comma"}, {L"Period", "period"},
        {L"Slash", "slash"}, {L"Semicolon", "semicolon"}, {L"Quote", "apostrophe"}, {L"Backquote", "grave"},
        {L"Left Bracket", "bracketleft"}, {L"Right Bracket", "bracketright"}, {L"Backslash", "backslash"},
        {L"Play/Pause", "XF86AudioPlay"}, {L"Next Track", "XF86AudioNext"}, {L"Previous Track", "XF86AudioPrev"},
        {L"Stop Media", "XF86AudioStop"}, {L"Volume Up", "XF86AudioRaiseVolume"},
        {L"Volume Down", "XF86AudioLowerVolume"}, {L"Mute", "XF86AudioMute"},
        {L"Num 0", "KP_0"}, {L"Num 1", "KP_1"}, {L"Num 2", "KP_2"}, {L"Num 3", "KP_3"}, {L"Num 4", "KP_4"},
        {L"Num 5", "KP_5"}, {L"Num 6", "KP_6"}, {L"Num 7", "KP_7"}, {L"Num 8", "KP_8"}, {L"Num 9", "KP_9"},
        {L"Num .", "KP_Decimal"}, {L"Num +", "KP_Add"}, {L"Num -", "KP_Subtract"}, {L"Num *", "KP_Multiply"},
        {L"Num /", "KP_Divide"}, {L"Num Enter", "KP_Enter"}};
    std::string name;
    if (key.name.size() == 1) name = std::string(1, (char)towlower(key.name[0]));
    else if (key.name[0] == L'F' && iswdigit(key.name[1])) name = compat::Narrow(key.name.c_str());
    for (const auto& [ours, theirs] : kNames)
        if (key.name == ours) name = theirs;
    if (name.empty()) return {};
    return std::string(key.mods & keymap::kCtrl ? "CTRL+" : "") + (key.mods & keymap::kAlt ? "ALT+" : "") +
           (key.mods & keymap::kShift ? "SHIFT+" : "") + (key.mods & keymap::kWin ? "LOGO+" : "") + name;
}

}  // namespace

// The portal triggers a numpad key is under a LightweightNumpad mode. With Num Lock off the numpad's
// digits send the keys printed beside them (KP_Begin for 5, KP_Left for 4), which Num Lock on never
// sends, so binding those names takes the numpad only while Num Lock is off, as the Windows hook does.
// Always adds the digits' own names, and the operators and Enter, which are the same either way.
std::vector<std::string> NumpadTriggers(int index, int mode) {
    static const char* const kNumLockOff[11] = {"KP_Insert", "KP_End",   "KP_Down", "KP_Next", "KP_Left", "KP_Begin",
                                                "KP_Right",  "KP_Home",  "KP_Up",   "KP_Prior", "KP_Delete"};
    static const char* const kNumLockOn[keymap::kNumpadKeys] = {
        "KP_0", "KP_1", "KP_2", "KP_3", "KP_4", "KP_5", "KP_6", "KP_7", "KP_8", "KP_9", "KP_Decimal",
        "KP_Add", "KP_Subtract", "KP_Multiply", "KP_Divide", "KP_Enter"};
    std::vector<std::string> triggers;
    if (index < 0 || index >= keymap::kNumpadKeys || mode == (int)LightweightNumpad::Off) return triggers;
    if (keymap::NumLockKey(index)) triggers.push_back(kNumLockOff[index]);
    if (mode == (int)LightweightNumpad::Always) triggers.push_back(kNumLockOn[index]);
    return triggers;
}

// "trigger=command" for each binding the portal is asked for, packs' and yours, for the layout check.
std::vector<std::string> GlobalKeyTriggers() {
    std::vector<std::string> out;
    for (const auto& b : g_globalBindings) out.push_back(b.trigger + "=" + ToUtf8(b.command));
    return out;
}

namespace {

// The bindings of the packs that are on (a later pack wins a key), and what was wrong with the rest.
void ApplyKeys() {
    StopPackGlobalKeys();
    g_globalBindings.clear();
    g_bindings.clear();
    g_keyWarnings.clear();
    const auto commands = MenuCommands();
    for (auto& p : g_packs) {
        if (!p->on) continue;
        for (const PackKey& k : p->pack.keys) {
            Binding b;
            int command = FindCommand(commands, k.command);
            if (!ParseKeys(k.keys, b))
                g_keyWarnings.push_back({p.get(), L"keys.ini: " + k.keys + L" is not a key cordinal can give a pack (letters need Ctrl or Alt)"});
            else if (command < 0)
                g_keyWarnings.push_back({p.get(), L"keys.ini: no menu command is called " + k.command +
                                                      (command == -2 ? L" (two commands share that name; give its menu too)" : L"")});
            else {
                b.command = k.command;
                std::erase_if(g_bindings, [&](const Binding& o) { return o.key == b.key && o.ctrl == b.ctrl && o.shift == b.shift && o.alt == b.alt; });
                g_bindings.push_back(std::move(b));
            }
        }
        for (const PackKey& k : p->pack.globalKeys) {
            Binding b;
            if (!ParseKeys(k.keys, b) || FindCommand(commands, k.command) < 0) {
                g_keyWarnings.push_back({p.get(), L"keys.ini: invalid global shortcut " + k.keys + L" or command " + k.command});
                continue;
            }
            std::string trigger = GlobalTrigger(b);
            std::erase_if(g_globalBindings, [&](const auto& old) { return old.trigger == trigger; });
            g_globalBindings.push_back({p.get(), ColumnKey(p->pack, PackColumn{k.keys}), trigger, k.command});
        }
    }
    // Your keys from any program (keys.cpp) after the packs', so yours win: the ones you set always,
    // cordinal's own (Win+Alt+Space) only in Lightweight mode, as on Windows. The numpad's bare keys are
    // Lightweight mode's remote, bound only while it is on (NumpadTriggers).
    for (const keymap::Binding& b : EffectiveKeyBindings(keymap::Scope::Global)) {
        if (const int index = keymap::NumpadIndex(b.key); index >= 0) {
            if (!g.lightweight) continue;
            for (const std::string& trigger : NumpadTriggers(index, g.settings.lightweightNumpad)) {
                std::erase_if(g_globalBindings, [&](const auto& old) { return old.trigger == trigger; });
                g_globalBindings.push_back({nullptr, "numpad-" + trigger, trigger, b.command});
            }
            continue;
        }
        const bool yours = std::any_of(g.settings.keyChanges.begin(), g.settings.keyChanges.end(), [&](const keymap::Binding& c) {
            return c.scope == keymap::Scope::Global && c.key == b.key;
        });
        std::string trigger = PortalTrigger(b.key);
        if ((!yours && !g.lightweight) || trigger.empty()) continue;
        std::erase_if(g_globalBindings, [&](const auto& old) { return old.trigger == trigger; });
        g_globalBindings.push_back({nullptr, "key-" + trigger, trigger, b.command});
    }
    StartGlobalKeys();
}

// Apply enabled packs and retain the chosen themes by name; a removed theme follows the system.
void ApplyAll() {
    std::wstring now = ThemeKeyOf(g.settings.theme), def = ThemeKeyOf(g.settings.defaultTheme);
    if (!g_themesApplied) {  // at start, the saved default is the theme in use too
        g_themesApplied = true;
        now = def = FromUtf8(g.settings.packThemeKey);
    }
    std::vector<TitleFunction> functions;
    std::vector<Theme> themes;
    g_themeKeys.clear();
    g_themeNames.clear();
    g_themes.clear();
    g_fields.clear();
    g_autoPlaylists.clear();
    ResetPackFonts();
    for (auto& p : g_packs) {
        p->fontWarnings.clear();
        if (!p->on) continue;
        for (const PackFont& font : p->pack.fonts)
            if (!AddPackFont(font.bytes)) p->fontWarnings.push_back(font.file + L": couldn't load this font");
        for (const PackAutoPlaylist& a : p->pack.autoPlaylists) g_autoPlaylists.push_back(&a);
        for (const auto& field : p->pack.fields) {
            std::erase_if(g_fields, [&](auto& f) { return f.first == field.first; });
            g_fields.push_back(field);
        }
        for (const PackTheme& t : p->pack.themes) {
            if (themes.size() >= 32) break;
            g_themeKeys.push_back(p->pack.id + L"/" + t.name);
            g_themes.push_back(&t);
            g_themeNames.push_back(EscapeAmp(t.name));
            themes.push_back(Theme{g_themeNames.back().c_str(), &t.palette, t.font.empty() ? nullptr : t.font.c_str(), 0, t.fontPx,
                                   t.mark.c_str(), t.prefix.c_str(), false, t.ratingMark.empty() ? L"\x2605" : t.ratingMark.c_str(),
                                   t.wavePlayed, t.waveRest});
        }
        for (const TitleFunction& f : p->functions) {
            std::erase_if(functions, [&](const TitleFunction& o) { return o.name == f.name; });
            functions.push_back(f);
        }
    }
    SetPackThemes(std::move(themes));
    SetTitleFunctions(std::move(functions));
    // Rebuild pack columns, column sets and layouts before ApplyKeys() builds MenuCommands().
    ApplyColumns();
    ApplyKeys();
    auto resolve = [](const std::wstring& key, ThemeMode current) {
        if (!key.empty()) return ThemeByKey(key, ThemeMode::System);
        return PackThemeMode(current) ? ThemeMode::System : current;  // a pack theme with no key is gone
    };
    g.settings.theme = resolve(now, g.settings.theme);
    g.settings.defaultTheme = resolve(def, g.settings.defaultTheme);
    if (g.window) ApplyTheme();
    AlternateThemeChanged();
    ClearTextCache();
    MprisChanged();  // a pack's tray tip
    g.redraw = true;
}

}  // namespace

void ApplyGlobalKeys() { ApplyKeys(); }

void StopPackGlobalKeys() {
    g_shortcutBus.reset();
    g_shortcutSession.clear();
    g_shortcutRequest.clear();
    g_portalOwner.clear();
    g_shortcutsBound = false;
    g_shortcutActivations.clear();
}

bool PackGlobalKeysActive() { return g_shortcutBus != nullptr; }

// The main loop's wait watches the portal connection's socket (SDL_WatchFd), so a shortcut wakes it
// at once and an idle Lightweight player sleeps instead of draining the bus ten times a second.
// Returns how long the loop may wait: 0 with messages still to handle, else until the earliest
// pending call times out, or -1 for no limit.
static bool g_shortcutMore = false;
int PackGlobalKeysWaitMs() {
    if (!g_shortcutBus) {
        SDL_WatchFd(-1, 0);
        return -1;
    }
    SDL_WatchFd(g_shortcutBus->Fd(), g_shortcutBus->Events());
    return g_shortcutMore ? 0 : g_shortcutBus->TimeoutMs();
}

// A non-blocking drain on the UI thread, called on every pass of the main loop.
void TickPackGlobalKeys() {
    g_shortcutMore = false;
    if (!g_shortcutBus) return;
    int result = 1;
    for (int round = 0; round < 4 && result > 0; ++round) result = g_shortcutBus->Process(32);
    g_shortcutMore = result > 0;
    if (result < 0) {
        GlobalWarning(L"the desktop shortcut connection closed");
        StopPackGlobalKeys();
    }
    auto activated = std::move(g_shortcutActivations);
    g_shortcutActivations.clear();
    for (const auto& command : activated) {
        const auto commands = MenuCommands();
        int index = FindCommand(commands, command);
        if (index >= 0 && commands[index].enabled) RunMenuCommand(index);
    }
}

int ColumnTotal() { return ui::kColumnCount + (int)g_columns.size(); }

ui::Column ColumnAt(int type) {
    if (type < 0 || type >= ColumnTotal()) return ui::kColumns[0];
    if (type < ui::kColumnCount) return ui::kColumns[type];
    const auto& c = g_columns[type - ui::kColumnCount];
    return {c.title.c_str(), c.width, c.display.c_str(), c.sort.c_str(), c.right ? ui::kAlignRight : ui::kAlignLeft};
}

std::string PackColumnKey(int type) {
    int i = type - ui::kColumnCount;
    return i >= 0 && i < (int)g_columnKeys.size() ? g_columnKeys[i] : "";
}

int PackColumnType(const std::string& key) {
    auto it = std::find(g_columnKeys.begin(), g_columnKeys.end(), key);
    return it == g_columnKeys.end() ? -1 : ui::kColumnCount + (int)(it - g_columnKeys.begin());
}

std::vector<std::wstring> PackColumnSetNames() {
    std::vector<std::wstring> names;
    for (auto set : g_columnSets) names.push_back(set->name);
    return names;
}

void ApplyPackColumnSet(size_t index) {
    if (index >= g_columnSets.size()) return;
    std::vector<int> columns{0};
    for (const auto& name : g_columnSets[index]->show) {
        // A pack's own column keys come first, then cordinal's titles, as on Windows (app_packs.cpp).
        for (int i = 1; i < ColumnTotal(); ++i) {
            const int c = (i - 1 + ui::kColumnCount - 1) % (ColumnTotal() - 1) + 1;
            const std::wstring& key = c < ui::kColumnCount ? std::wstring(ColumnAt(c).name) : g_columns[c - ui::kColumnCount].key;
            if (_wcsicmp(key.c_str(), name.c_str()) == 0 &&
                std::find(columns.begin(), columns.end(), c) == columns.end()) {
                columns.push_back(c);
                break;
            }
        }
    }
    ActiveColumnTypes() = std::move(columns);
    for (int c : ActiveColumnTypes()) ActiveColumnWidths()[c] = 0;
    for (auto& pl : g.playlists)
        if (std::find(g.settings.columns.begin(), g.settings.columns.end(), pl.sortColumn) == g.settings.columns.end())
            pl.sortColumn = -1;
    SaveSettings();
    if (!g.playlists.empty()) RebuildRows();
    g.redraw = true;
}

std::vector<std::wstring> PackLayoutNames() {
    std::vector<std::wstring> names;
    for (auto layout : g_layouts) names.push_back(layout->name);
    return names;
}

// The words a pack's layout.ini uses for the parts hiddenParts holds, bit by bit.
const wchar_t* const kLayoutPartKeys[] = {L"transport", L"order", L"waveform", L"times", L"volume",
                                          L"now_playing", L"tabs", L"search", L"view_buttons", L"status_bar"};

// A layout in a pack's layout.ini words, which ui_spec.h's presets and the saved layouts use too. A part
// it leaves out keeps its default; 0, no, off or false hides one.
WindowLayout LayoutOfValues(const IniSection& values) {
    auto flag = [&](const wchar_t* key, bool def) {
        const auto* v = values.Get(key);
        return !v || v->empty() ? def : !(*v == L"0" || _wcsicmp(v->c_str(), L"no") == 0 ||
            _wcsicmp(v->c_str(), L"off") == 0 || _wcsicmp(v->c_str(), L"false") == 0);
    };
    WindowLayout l;
    for (unsigned i = 0; i < std::size(kLayoutPartKeys); ++i)
        if (!flag(kLayoutPartKeys[i], true)) l.hiddenParts |= 1u << i;
    l.points = flag(L"points", false);
    l.waveOwnRow = flag(L"waveform_row", false);
    l.largeCover = flag(L"large_cover", false);
    l.upNext = flag(L"up_next", false);
    l.panelsLeft = flag(L"side_panels_left", false);
    l.menuBar = flag(L"menu_bar", true);
    l.tabCounts = flag(L"tab_counts", false);
    l.statusDetails = flag(L"status_details", true);
    l.hints = flag(L"hints", false);
    if (const auto* sw = values.Get(L"side_width")) l.sideWidth = std::clamp(_wtoi(sw->c_str()), 180, 480);
    if (const auto* pd = values.Get(L"pad")) l.pad = std::clamp(_wtoi(pd->c_str()), 0, 16);
    if (const auto* dock = values.Get(L"player")) {
        const wchar_t* docks[] = {L"top", L"bottom", L"left", L"right"};
        for (int i = 0; i < 4; ++i) if (_wcsicmp(dock->c_str(), docks[i]) == 0) l.dock = i;
    }
    if (const auto* size = values.Get(L"waveform_size")) {
        const wchar_t* sizes[] = {L"slim", L"medium", L"tall"};
        for (int i = 0; i < 3; ++i)
            if (_wcsicmp(size->c_str(), sizes[i]) == 0) l.waveSize = i;
    }
    return l;
}

// A layout in those words, where ';' may stand for the line breaks (a saved layout's line).
WindowLayout LayoutOfText(std::string text) {
    std::replace(text.begin(), text.end(), ';', '\n');
    std::vector<IniSection> sections = ParseIni(text);
    return sections.empty() ? WindowLayout{} : LayoutOfValues(sections.front());
}

// `l` in the same words, as the starter pack's layout.ini and a saved layout write it.
std::wstring LayoutText(const WindowLayout& l) {
    const wchar_t* docks[] = {L"top", L"bottom", L"left", L"right"};
    const wchar_t* sizes[] = {L"slim", L"medium", L"tall"};
    auto bit = [](bool on) { return std::wstring(on ? L"1" : L"0"); };
    std::wstring text = L"player = " + std::wstring(docks[std::clamp(l.dock, 0, 3)]) + L"\nwaveform size = " +
                        sizes[std::clamp(l.waveSize, 0, 2)] + L"\nwaveform row = " + bit(l.waveOwnRow) +
                        L"\nside panels left = " + bit(l.panelsLeft) + L"\n";
    for (unsigned i = 0; i < std::size(kLayoutPartKeys); ++i)
        text += std::wstring(kLayoutPartKeys[i]) + L" = " + bit(!(l.hiddenParts >> i & 1)) + L"\n";
    const std::pair<const wchar_t*, bool> flags[] = {{L"large_cover", l.largeCover}, {L"points", l.points}, {L"up_next", l.upNext},
        {L"menu_bar", l.menuBar}, {L"tab_counts", l.tabCounts}, {L"status_details", l.statusDetails}, {L"hints", l.hints}};
    for (const auto& [key, on] : flags) text += std::wstring(key) + L" = " + bit(on) + L"\n";
    if (l.sideWidth != 300) text += L"side width = " + std::to_wstring(l.sideWidth) + L"\n";
    if (l.pad != ui::kPad) text += L"pad = " + std::to_wstring(l.pad) + L"\n";
    return text;
}

std::vector<WindowLayout> PackLayouts() {
    std::vector<WindowLayout> out;
    for (auto layout : g_layouts) out.push_back(LayoutOfValues(layout->values));
    return out;
}

void ApplyPackLayout(size_t index) {
    if (index >= g_layouts.size()) return;
    // The live layout is the pack's from here on: customizing it afterwards is the user's own
    // change, exactly as it is after a Preferences edit.
    g.settings.defaultLayout = g.settings.layout = LayoutOfValues(g_layouts[index]->values);
    g.settings.bandWaveSize = 0;
    SaveSettings();
    g.redraw = true;
    ShowMessage(L"Applied layout " + g_layouts[index]->name + L".");
}

// Reads the packs folder and applies the ones that are on.
void LoadPacks() {
    // Drop non-owning pointers into g_packs before freeing the old packs.
    g_themes.clear();
    g_autoPlaylists.clear();
    g_columnSets.clear();
    g_layouts.clear();
    g_keyWarnings.clear();
    g_packs.clear();
    std::error_code ec;
    fs::create_directories(PacksDir(), ec);
    std::vector<std::pair<std::string, bool>> found;  // name, a .cordpack
    for (const auto& entry : fs::directory_iterator(PacksDir(), ec)) {
        std::string name = entry.path().filename().string();
        if (entry.is_directory(ec)) found.push_back({name, false});
        else if (Lowered(entry.path().extension().string()) == ".cordpack") found.push_back({entry.path().stem().string(), true});
    }
    std::sort(found.begin(), found.end(), [](auto& a, auto& b) { return Lowered(a.first) < Lowered(b.first); });
    if (found.size() > kMaxPacks) found.resize(kMaxPacks);
    auto on = SplitList(g.settings.packsOn);
    std::string previous;
    for (const auto& [name, archive] : found) {
        if (Lowered(name) == previous) continue;  // a folder and a .cordpack of one name
        previous = Lowered(name);
        std::wstring id = compat::Widen(name.c_str());
        auto pack = ReadPackAt(PacksDir() / (archive ? name + ".cordpack" : name), id, archive);
        pack->on = pack->pack.error.empty() && std::find(on.begin(), on.end(), id) != on.end();
        g_packs.push_back(std::move(pack));
    }
    ApplyAll();
}

// The pack that sets a format slot, or null: the later pack that is on wins.
static const Pack* FormatOwner(int slot) {
    const Pack* owner = nullptr;
    for (auto& p : g_packs)
        if (p->on && !p->pack.formats[slot].empty()) owner = &p->pack;
    return owner;
}

const std::wstring& EffectiveFormat(PackFormatSlot slot, const std::wstring& own) {
    const Pack* owner = FormatOwner(slot);
    return owner ? owner->formats[slot] : own;
}

const PackGroups* PackGroupLook() {
    const PackGroups* look = nullptr;
    for (auto& p : g_packs)
        if (p->on && p->pack.groups.any) look = &p->pack.groups;
    return look;
}

const wchar_t* PackOwningFormat(PackFormatSlot slot) {
    const Pack* owner = FormatOwner(slot);
    return owner ? owner->name.c_str() : nullptr;
}

// The key of a pack theme, for settings.ini ("pack/theme"), or empty for a built-in one.
std::string PackThemeKey(ThemeMode mode) { return ToUtf8(ThemeKeyOf(mode)); }

const PackTheme* PackThemeFor(ThemeMode mode) {
    size_t k = (size_t)mode - (size_t)ThemeMode::Count;
    return PackThemeMode(mode) && k < g_themes.size() ? g_themes[k] : nullptr;
}

bool PackField(TrackId id, const std::wstring& name, std::wstring& out) {
    static int depth = 0;  // a field may use another, not itself forever
    if (depth >= 4) return false;
    for (const auto& [field, format] : g_fields)
        if (field == name) {
            ++depth;
            out = FormatForTrack(format, id, false);
            --depth;
            return true;
        }
    return false;
}

std::vector<std::wstring> PackAutoPlaylistNames() {
    std::vector<std::wstring> names;
    for (const PackAutoPlaylist* a : g_autoPlaylists) names.push_back(a->name);
    return names;
}

void AddPackAutoPlaylist(size_t index) {
    if (index >= g_autoPlaylists.size()) return;
    const PackAutoPlaylist& a = *g_autoPlaylists[index];
    g.playlists.push_back(Playlist{UniquePlaylistName(g.playlists, a.name), {}, PlaylistKind::Auto, a.rules});
    PlaySfx(Sfx::Sparkle);
    g.libraryDirty = true;
    SetActiveTab((int)g.playlists.size() - 1);
    RebuildRows();
}

bool PackKeyDown(const SDL_KeyboardEvent& e) {
    const bool ctrl = e.mod & SDL_KMOD_CTRL, shift = e.mod & SDL_KMOD_SHIFT, alt = e.mod & SDL_KMOD_ALT;
    for (const Binding& b : g_bindings) {
        if (b.key != e.key || b.ctrl != ctrl || b.shift != shift || b.alt != alt) continue;
        const auto commands = MenuCommands();  // the menus as they are now: an item may be off
        int index = FindCommand(commands, b.command);
        if (index >= 0 && commands[index].enabled) RunMenuCommand((size_t)index);
        return true;
    }
    return false;
}

std::vector<EqPreset> AllEqPresets() {
    std::vector<EqPreset> presets = EqPresets();
    for (auto& p : g_packs)
        if (p->on)
            for (const PackPreset& preset : p->pack.presets) presets.push_back({preset.name.c_str(), preset.gains});
    return presets;
}

size_t PackCount() { return g_packs.size(); }

PackRow PackAt(size_t index) {
    PackRow row;
    if (index >= g_packs.size()) return row;
    const Loaded& l = *g_packs[index];
    row.name = l.pack.name.empty() ? l.pack.id : l.pack.name;
    row.version = l.pack.version;
    row.author = l.pack.author;
    row.description = l.pack.description;
    row.summary = l.pack.error.empty() ? PackSummary(l.pack) : L"";
    row.error = l.pack.error;
    row.warnings = l.pack.warnings;
    row.warnings.insert(row.warnings.end(), l.fontWarnings.begin(), l.fontWarnings.end());
    for (const auto& [pack, warning] : g_keyWarnings)
        if (pack == &l) row.warnings.push_back(warning);
    row.on = l.on;
    return row;
}

void TogglePack(size_t index) {
    if (index >= g_packs.size()) return;
    Loaded& p = *g_packs[index];
    if (!p.pack.error.empty()) return;
    p.on = !p.on;
    SaveOn();
    ApplyAll();
}

bool InstallPack(const std::wstring& source) {
    std::error_code ec;
    fs::path from(compat::Narrow(source.c_str()));
    bool archive = !fs::is_directory(from, ec);
    if (archive && Lowered(from.extension().string()) != ".cordpack" && Lowered(from.extension().string()) != ".zip") {
        ShowMessage(L"A pack is a .cordpack file or a folder with a pack.ini in it.");
        return false;
    }
    fs::create_directories(PacksDir(), ec);
    fs::path target = PacksDir() / (archive ? from.stem().string() + ".cordpack" : from.filename().string());
    if (fs::exists(target, ec)) {
        ShowMessage(L"A pack of that name is already installed.");
        return false;
    }
    if (archive) fs::copy_file(from, target, ec);
    else fs::copy(from, target, fs::copy_options::recursive, ec);
    if (ec) {
        ShowMessage(L"Couldn't install the pack.");
        return false;
    }
    LoadPacks();
    ShowMessage(L"Installed the pack. Turn it on in View > Packs.");
    return true;
}

// View > Packs > Make a pack, as on Windows (app_packs.cpp, MakeStarterPack): the current theme, formats,
// columns, EQ, layout and auto-playlists as a new pack (off), with an example of every other file. It is
// written into a hidden folder and renamed into place, so a failure leaves no half-made pack.
std::wstring MakeStarterPack() {
    std::error_code ec;
    fs::create_directories(PacksDir(), ec);
    std::string id = "My pack";
    for (int n = 2; fs::exists(PacksDir() / id, ec) || fs::exists(PacksDir() / (id + ".cordpack"), ec); ++n)
        id = "My pack " + std::to_string(n);
    const fs::path temp = PacksDir() / (".new-" + id), dest = PacksDir() / id;
    fs::remove_all(temp, ec);
    const Theme& theme = ThemeInfo(g.settings.theme);
    StarterSetup setup;
    setup.name = compat::Widen(id.c_str());
    setup.palette = CurrentPalette();
    setup.font = theme.font;
    setup.fontPx = theme.fontPx;
    setup.playingMark = theme.playingMark;
    setup.ratingMark = theme.ratingMark;
    const std::wstring* formats[] = {&g.settings.fmtWindow, &g.settings.fmtStatus, &g.settings.fmtTitle, &g.settings.fmtSub};
    for (int i = 0; i < 4; ++i) setup.formats[i] = *formats[i];
    for (int c : ActiveColumnTypes()) {  // as ApplyPackColumnSet matches them
        if (c <= 0 || c >= ColumnTotal()) continue;
        std::wstring name = c < ui::kColumnCount ? std::wstring(ColumnAt(c).name) : g_columns[c - ui::kColumnCount].key;
        setup.columns += (setup.columns.empty() ? L"" : L", ") + name;
    }
    setup.eq = g.settings.eq.gains;
    setup.layout = LayoutText(g.settings.layout);
    for (const auto& pl : g.playlists)
        if (pl.kind == PlaylistKind::Auto) setup.autoPlaylists.push_back({pl.name, pl.rules});
    bool ok = fs::create_directories(temp / "sounds", ec) && !ec;
    for (const auto& [file, text] : StarterPackFiles(setup)) {
        if (!ok) break;
        fs::path path = temp / ToUtf8(file);
        fs::create_directories(path.parent_path(), ec);
        std::ofstream out(path, std::ios::binary);
        std::string bytes = ToUtf8(text);
        ok = out && out.write(bytes.data(), (std::streamsize)bytes.size()) && (out.close(), !out.fail());
    }
    if (ok) fs::rename(temp, dest, ec);
    if (!ok || ec) {
        fs::remove_all(temp, ec);
        ShowMessage(L"Couldn't make a pack in " + compat::Widen(PacksDir().string().c_str()) + L".");
        return L"";
    }
    LoadPacks();
    ShowMessage(L"Made the pack \"" + setup.name + L"\" from your setup. Edit its files, then turn it on in View > Packs.");
    return compat::Widen(dest.string().c_str());
}

void ReloadPacks() {
    LoadPacks();
    ShowMessage(L"Reloaded " + std::to_wstring(PackCount()) + (PackCount() == 1 ? L" pack." : L" packs."));
}

void OpenPacksFolder() {
    std::error_code ec;
    fs::create_directories(PacksDir(), ec);
    std::string url = "file://" + PacksDir().string();
    SDL_OpenURL(url.c_str());
}

}  // namespace lx
