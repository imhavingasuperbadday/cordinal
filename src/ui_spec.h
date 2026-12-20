// The main window's shape, shared by the Windows build and the Linux port so both draw the same
// player: the track list's columns, the menu bar's menus, the normal window's measurements at 96 DPI,
// and the layout those measurements produce at a reference size. Portable: no Win32 here.
//
// docs/ui-reference holds screenshots of the Windows window in every theme (the look to match) and
// of the Linux one. Change the window on either side and kLayout changes with it: the Windows "ui"
// self-test measures its real controls against kLayout, and the Linux build checks its own layout
// with `cordinal --check-layout` (CI runs both), so neither side can drift alone.
#pragma once

namespace ui {

constexpr int kMenuRowHeight = 30;
constexpr int kLeanIdleMs = 3200;
constexpr int kPanelWidth = 326;

// Logical pixels. Reserve the controls even when idle so the cover stays still.
struct LeanLayout {
    int x, y, side, center, textWidth, titleY;
    bool compact;
};

constexpr LeanLayout ListeningLayout(int w, int h) {
    const bool wide = w >= 800 && w * 3 >= h * 4;
    const bool compact = h < 470 || w < 420;
    const int pad = compact ? 12 : 32;
    int side = wide ? w * 44 / 100 : w - 2 * pad;
    const int room = h - (wide ? 104 : compact ? 304 : 340);
    if (side > room) side = room;
    if (side < 52) side = 0;
    const int x = wide ? (w / 2 - side) / 2 : (w - side) / 2;
    const int y = wide ? (h - side) / 2 : 44 + (room - side > 0 ? (room - side) / 2 : 0);
    return {x, y, side, wide ? w * 3 / 4 : w / 2, (wide ? w / 2 : w) - 2 * pad,
            wide ? (h - 248) / 2 : y + side + (compact ? 6 : 18), compact};
}

// A track list column. `align` uses the list view's values (LVCFMT_LEFT / LVCFMT_RIGHT).
struct Column {
    const wchar_t* name;
    int width;  // at 96 DPI
    const wchar_t* display;
    const wchar_t* sort;
    int align;
};
constexpr int kAlignLeft = 0, kAlignRight = 1;

// Every column the track lists can show. The index is the column's id in settings.ini, so
// entries are only ever appended. Column 0 (now-playing indicator) is always shown first.
#define CD_DISC_TRACK L"[$num(%discnumber%,3)][$num(%tracknumber%,4)]"
inline const Column kColumns[] = {
    {L"",             28,  L"",                    L"",                                                kAlignLeft},
    {L"#",            44,  L"[%tracknumber%]",     CD_DISC_TRACK,                                      kAlignRight},
    {L"Title",        280, L"%title%",             L"%title%",                                         kAlignLeft},
    {L"Artist",       190, L"[%artist%]",          L"[%artist%]|[%date%]|[%album%]|" CD_DISC_TRACK,    kAlignLeft},
    {L"Album",        210, L"[%album%]",           L"[%album%]|" CD_DISC_TRACK,                        kAlignLeft},
    {L"Year",         54,  L"[%year%]",            L"[%date%]|[%album%]|" CD_DISC_TRACK,               kAlignLeft},
    {L"Duration",     70,  L"[%length%]",          L"[%length_seconds%]",                              kAlignRight},
    {L"Codec",        64,  L"[%codec%]",           L"[%codec%]",                                       kAlignLeft},
    {L"Rating",       84,  L"",                    L"[$num(%rating_value%,3)]",                        kAlignLeft},
    {L"Plays",        50,  L"[%play_count%]",      L"[$num(%play_count%,9)]",                          kAlignRight},
    {L"Album artist", 170, L"[%album artist%]",    L"[%album artist%]|[%date%]|[%album%]|" CD_DISC_TRACK, kAlignLeft},
    {L"Genre",        110, L"[%genre%]",           L"[%genre%]",                                       kAlignLeft},
    {L"Composer",     150, L"[%composer%]",        L"[%composer%]",                                    kAlignLeft},
    {L"Disc",         40,  L"[%discnumber%]",      CD_DISC_TRACK,                                      kAlignRight},
    {L"Last played",  120, L"[%last_played%]",     L"[%last_played%]",                                 kAlignLeft},
    {L"Date added",   120, L"[%added%]",           L"[%added%]",                                       kAlignLeft},
    {L"Skips",        50,  L"[%skip_count%]",      L"[$num(%skip_count%,9)]",                          kAlignRight},
    {L"Bitrate",      70,  L"[%bitrate% kbps]",    L"[$num(%bitrate%,6)]",                             kAlignRight},
    {L"Sample rate",  80,  L"[%samplerate% Hz]",   L"[$num(%samplerate%,7)]",                          kAlignRight},
    {L"File name",    200, L"%filename_ext%",      L"%filename_ext%",                                  kAlignLeft},
    {L"Path",         300, L"%path%",              L"%path%",                                          kAlignLeft},
    {L"Comment",      160, L"[%comment%]",         L"[%comment%]",                                     kAlignLeft},
    {L"Grouping",     110, L"[%grouping%]",        L"[%grouping%]",                                    kAlignLeft},
    {L"BPM",          44,  L"[%bpm%]",             L"[$num(%bpm%,4)]",                                 kAlignRight},
    {L"Label",        120, L"[%label%]",           L"[%label%]",                                       kAlignLeft},
    // The foobar2000 theme's playlist columns (app_foobar.cpp): the cover beside each album's tracks,
    // "1.01" disc and track, and the title with the track's artist where it isn't the album's.
    {L"Album cover",  200, L"",                    L"[%album artist%]|[%date%]|[%album%]|" CD_DISC_TRACK, kAlignLeft},
    {L"Track no",     40,  L"[[%discnumber%.]%tracknumber%]", CD_DISC_TRACK,                            kAlignRight},
    {L"Title / track artist", 320, L"%title%[$if($stricmp(%artist%,%album artist%),, // %artist%)]", L"%title%", kAlignLeft},
    // The Apollo theme's playlist columns (app_apollo.cpp), in Apollo's words and formats.
    {L"Artist - title", 300, L"[%artist% - ]%title%", L"[%artist%]|%title%",                          kAlignLeft},
    {L"Bit Rate",     58,  L"[%bitrate% kb/s]",    L"[$num(%bitrate%,6)]",                             kAlignRight},
    {L"Sample Rate",  78,  L"[%samplerate% Hz]",   L"[$num(%samplerate%,7)]",                          kAlignRight},
    {L"Bit Resolution", 84, L"[%apollo_bits%]",    L"[%apollo_bits%]",                                 kAlignLeft},
    {L"File Size",    62,  L"[%apollo_size%]",     L"[$num(%filesize%,12)]",                           kAlignRight},
    {L"ID3 Tag",      56,  L"[%apollo_tag%]",      L"[%apollo_tag%]",                                  kAlignRight},
    // Each track's moodbar, drawn by the list rather than formatted (peaks.h ListPeaks).
    {L"Mood",         120, L"",                    L"",                                                kAlignLeft},
    // The heart beside a track the user chose as a favorite (library.h Track favorites).
    {L"Favorite",     36,  L"[%favorite%]",        L"[$num(%favorite_value%,1)]",                      kAlignLeft},
};
#undef CD_DISC_TRACK
constexpr int kColumnCount = (int)(sizeof(kColumns) / sizeof(kColumns[0]));
constexpr int kColDuration = 6, kColRating = 8, kColBpm = 23;  // kColBpm: the BPM entry above
constexpr int kColCover = 25, kColTrackNo = 26, kColTitleArtist = 27;
constexpr int kColApolloTitle = 28, kColApolloBitrate = 29, kColApolloRate = 30, kColApolloBits = 31, kColApolloSize = 32,
              kColApolloTag = 33;
constexpr int kColMood = 34, kColFavorite = 35;
// The columns a new profile shows, left to right.
inline constexpr int kDefaultColumns[] = {0, 1, 2, 3, 4, 5, kColRating, 6, 7};

// Whether a rating cell draws its empty stars. An unrated track shows them only while its row is
// hovered or selected, where a click rates it, so a mostly unrated library isn't a column of grey stars.
constexpr bool ShowEmptyStars(int rating, bool hover, bool selected) { return rating > 0 || hover || selected; }

// A favorite's heart shares column 0 with the playing mark, on its right. The mark keeps its usual `pad`
// while the `pair` (mark, gap, heart) fits the cell from there; in a tighter cell both slide left, never
// past its edge. Returns where the mark starts.
constexpr int HeartedMarkX(int left, int right, int pad, int pair) {
    const int x = right - pair < left + pad ? right - pair : left + pad;
    return x < left ? left : x;
}

// A long recording (a mix, a DJ set, an ambience video) is hard to read on a bar alone, so from this
// length the seek bar is notched at round times and the status bar says when the track will end.
constexpr double kLongTrackSeconds = 20 * 60;

// The seek bar's notch spacing in seconds for a track this long: the roundest step that leaves at
// most eight notches (every 5 minutes on a half-hour mix, every hour on a six-hour one), or 0
// when the track is short enough to need none.
constexpr int SeekNotchSeconds(double seconds) {
    if (!(seconds >= kLongTrackSeconds)) return 0;
    constexpr int kMinutes[] = {5, 10, 15, 30, 60, 120, 240};
    for (int m : kMinutes)
        if (seconds / (m * 60) <= 8) return m * 60;
    return 0;
}

// The playlist tabs share the strip instead of scrolling it behind arrows. Each label gets `pad` on
// both sides while every tab fits that way, `tight` when only that fits, and otherwise (-1) the
// tabs take equal shares of the strip, at least kMinTabWidth each, their labels shortened with an
// ellipsis. Only a strip too short even for that still scrolls. `labels` is the labels' total width.
constexpr int kTabPad = 18, kTabPadTight = 8, kMinTabWidth = 64;
constexpr int FitTabPadding(int labels, int count, int room, int pad, int tight) {
    if (labels + 2 * pad * count <= room) return pad;
    if (labels + 2 * tight * count <= room) return tight;
    return -1;
}

// The playing row's underline: how much of a `width` pixel row the played part spans.
constexpr int PlayedWidth(int width, double position, double duration) {
    if (!(duration > 0) || !(position > 0) || width <= 0) return 0;
    return position >= duration ? width : (int)(width * (position / duration));
}

// The menu bar, left to right ('&' marks the mnemonic).
inline constexpr const wchar_t* kMenuBar[] = {L"&File", L"&Edit", L"&Playback", L"Pl&aylist", L"&Library", L"&View",
                                              L"La&yout", L"&Help"};
constexpr int kViewMenu = 5, kLayoutMenu = 6, kHelpMenu = 7;  // their places in kMenuBar

// Preferences > View > Menus > Essentials: what the menu bar keeps, by plain label (no '&', no
// shortcut). Every essential command sits directly in its menu, so a submenu named here stays whole
// and any other submenu goes. The Layout menu is left as it is, and Cancel items aren't listed: Windows
// adds them after trimming, beside a command still shown, and Linux keeps any "Cancel ..." item. The rest
// stays in the command palette with its shortcut. Both ports trim by this one list.
// One string of '\0'-separated labels rather than an array of pointers, which would cost a pointer
// and a relocation per label.
inline constexpr char kEssentialMenuItems[] =
    // File
    "Add files...\0Import folder once...\0Open playlist file...\0Save playlist as...\0Preferences...\0Exit\0"
    // Edit ("Run" holds the tools of the helpers you turned on)
    "Undo\0Redo\0Select all\0Remove\0Keep only selected tracks\0Clear playlist\0Search\0Edit tags...\0"
    "Favorite\0Run\0"
    // Playback ("Output" is the Linux port's shared/exclusive choice)
    "Play / Pause\0Stop\0Mute\0Previous\0Next\0Shuffle\0Repeat off\0Repeat playlist\0Repeat track\0"
    "Stop after current\0ReplayGain\0Equalizer...\0Headphones and device settings...\0Output\0"
    // Playlist
    "New playlist\0Rename playlist\0Close playlist\0Reveal playing track\0Add selection to playlist\0"
    "Add auto-playlist from a pack\0"
    // Library
    "Library folders...\0Rescan folders\0Watch imported folders\0Add everything in the Inbox\0"
    "Forget missing files...\0"
    // View ("Start on login" and "Show on the top bar" are the Linux port's)
    "Theme\0Group tracks by album\0Lightweight mode\0Always on top\0Command palette...\0Start on login\0"
    "Show on the top bar\0"
    // Help
    "About cordinal\0";

// Calls `f` with each label of kEssentialMenuItems.
template <class F> constexpr void ForEachEssentialMenuItem(F&& f) {
    for (const char* item = kEssentialMenuItems; *item; ++item) {
        f(item);
        while (*item) ++item;
    }
}

// Whether Essentials keeps the item with this label (char or wchar_t, ASCII compared): a plain label,
// or with `menuText` a menu item's own text, whose '&' marks are skipped and whose shortcut after a tab
// is ignored ("&Add files...\tCtrl+O").
// Plain loops rather than lambdas: those compiled to four out-of-line functions.
template <class Char> constexpr const Char* MatchMenuLabel(const Char* p, const char* item, bool menuText) {
    for (; *item; ++item, ++p) {  // where `p` stops matching `item`, or null
        if (menuText && *p == '&' && p[1]) ++p;
        if (*p != (Char)*item) return nullptr;
    }
    return p;
}
template <class Char> constexpr bool EssentialMenuItem(const Char* label, bool menuText = false) {
    for (const char* item = kEssentialMenuItems; *item;) {
        const Char* end = MatchMenuLabel(label, item, menuText);
        if (end && (!*end || (menuText && *end == '\t'))) return true;
        while (*item++) {}
    }
    return false;
}

// Layout > Start from a preset: the built-in arrangements, written as a pack's layout.ini writes one
// (packs.h ParseIni; a part a preset leaves out keeps its default), so both platforms read one list.
// The index is the preset's offset from IDM_LAYOUT_PRESET_BASE, so entries are only ever appended.
struct LayoutPreset {
    const wchar_t* name;
    const char* text;
};
inline constexpr LayoutPreset kLayoutPresets[] = {
    {L"&Classic (the default)", ""},
    {L"Player at the &bottom", "player = bottom\nwaveform size = medium\nwaveform row = 1\nlarge cover = 1\n"},
    {L"Player on the &side", "player = left\nwaveform size = medium\nup next = 1\n"},
    {L"&Waveform studio", "waveform size = tall\nwaveform row = 1\nlarge cover = 1\n"},
    {L"&Minimal", "order = 0\nnow playing = 0\npoints = 0\nview buttons = 0\nstatus bar = 0\n"},
};
// Layout > Start from a blank canvas: every part hidden but the menu bar, whose Layout menu adds them
// back one at a time. The track list always stays.
inline constexpr const char* kBlankCanvas =
    "transport = 0\norder = 0\nwaveform = 0\ntimes = 0\nvolume = 0\nnow playing = 0\nlarge cover = 0\npoints = 0\n"
    "tabs = 0\nsearch = 0\nview buttons = 0\nup next = 0\nstatus bar = 0\nmenu bar = 1\ntab counts = 0\n"
    "status details = 0\nhints = 0\n";
// Keys and packs name commands by their menu path. These moved from View to the Layout menu, so a
// path saved under the old prefix is read under the new one. Both are in the palette's lowercase form,
// '>' between levels (CommandKey on each platform); the first prefix that matches wins.
struct MovedCommand {
    const wchar_t* from;
    const wchar_t* to;
};
inline constexpr MovedCommand kMovedToLayoutMenu[] = {
    {L"view>customize layout>presets>", L"layout>start from a preset>"},
    {L"view>customize layout>player position>", L"layout>player position>"},
    {L"view>customize layout>waveform>", L"layout>waveform>"},
    {L"view>customize layout>", L"layout>show>"},
    {L"view>window size>", L"layout>window size>"},
    {L"view>big mode panels>", L"layout>big mode panels>"},
    {L"view>mini player", L"layout>mini player"},
    {L"view>lyrics panel", L"layout>show>lyrics panel"},
    {L"view>up next", L"layout>up next"},
};
// Layout > Save this layout keeps up to this many of your own, "My layout 1" to "My layout 8" (or a
// descriptive workspace name when saved). Each is saved on one line, ';' standing for line breaks.
constexpr int kSavedLayouts = 8;

// Customizable Quick Top Bar (optional slim bar above the player/library). Users pin built-in
// widgets (by id), "|" dividers, or any menu command ("cmd:Playback > Equalizer...").
constexpr int kQuickBarHeight = 30;
struct QuickBarWidget {
    const char* id;
    const char* label;
    const char* menuPath;  // empty when handled directly (e.g. theme toggle)
};
inline constexpr QuickBarWidget kQuickBarWidgets[] = {
    {"favorite",   "\xE2\x99\xA5 Favorite", "Edit > Favorite"},
    {"equalizer",  "EQ",                    "Playback > Equalizer..."},
    {"replaygain", "RG",                    "Playback > ReplayGain > Enabled"},
    {"lyrics",     "Lyrics",                "Layout > Show > Lyrics panel"},
    {"up_next",    "Up next",               "Layout > Up next"},
    {"browser",    "Browser",               "Layout > Show > Column browser"},
    {"radio",      "Like this",             "Playback > Keep playing like this"},
    {"shuffle",    "Shuffle",               "Playback > Shuffle"},
    {"stop_after", "Stop after",            "Playback > Stop after current"},
    {"theme",      "Theme",                 ""},
    {"mini",       "Mini",                  "Layout > Mini player"},
    {"lean_back",  "Now playing",           "View > Now playing"},
    {"palette",    "Commands",              "View > Command palette..."},
    {"search",     "Search",                "Edit > Search"},
    {"layout_bar", "Customize",             "Layout > Customize layout bar"},
    {"shelf",      "Shelf",                 "Library > Shelf (3D library)..."},
};
inline constexpr const char* kDefaultQuickBarItems =
    "favorite,equalizer,replaygain,|,lyrics,up_next,browser,lean_back,|,theme,palette,layout_bar";
inline constexpr const char* kEmptyQuickBar = "-";

inline constexpr const QuickBarWidget* FindQuickBarWidget(const char* id, size_t len) {
    for (const QuickBarWidget& w : kQuickBarWidgets) {
        size_t i = 0;
        while (i < len && w.id[i] && w.id[i] == id[i]) ++i;
        if (i == len && !w.id[i]) return &w;
    }
    return nullptr;
}

template <class F> constexpr void ForEachQuickBarToken(const char* csv, F&& f) {
    if (!csv || !*csv) csv = kDefaultQuickBarItems;
    if (csv[0] == '-' && csv[1] == '\0') return;
    const char* p = csv;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == ',') ++p;
        if (!*p) break;
        const char* start = p;
        while (*p && *p != ',') ++p;
        const char* end = p;
        while (end > start && (end[-1] == ' ' || end[-1] == '\t')) --end;
        if (end > start) f(start, (size_t)(end - start));
        if (*p == ',') ++p;
    }
}

// Each change of initial starts a fresh row, even if that letter appeared earlier.
template<class Albums>
bool AlbumSections(const Albums& albums, int columns) {
    if (albums.size() < 40) return false;
    unsigned long long sections = 0, rows = 0;
    int used = 0;
    wchar_t previous = 0;
    for (const auto& album : albums) {
        if (!sections || album.letter != previous) {
            previous = album.letter;
            ++sections;
            used = 0;
        }
        if (!used) ++rows;
        if (++used == columns) used = 0;
    }
    // Keep headings only when sections average three albums and rows are at least half full.
    return albums.size() >= sections * 3 && albums.size() * 2 >= rows * columns;
}

// A guest credit alone doesn't make the compilation cover this artist's artwork.
template<class Indices>
int ArtistCoverIndex(const Indices& albums) {
    return albums.empty() ? -1 : albums.front();
}

// Library visual views' sort order (Albums and Albums & Tracks), shared by Windows and Linux.
enum class AlbumSort : unsigned char { Artist = 0, Album, YearDesc, AddedDesc, PlaysDesc, RatingDesc, Random, Count };
inline constexpr const char* kAlbumSortNames[] = {
    "Artist A\xE2\x80\x93Z", "Album A\xE2\x80\x93Z", "Year (newest)", "Recently added",
    "Most played", "Highest rated", "Random wall",
};

// Optional one-click quick filter pills for the Library tab (maps straight to inline search syntax).
constexpr int kQuickFilterRowHeight = 28;
struct QuickFilterDef {
    const char* label;
    const char* query;
};
inline constexpr QuickFilterDef kQuickFilters[] = {
    {"All",            ""},
    {"Favorites",      "favorite:yes"},
    {"Mixes",          "mix:yes"},
    {"Untagged",       "missing:artist"},
    {"Unplayed",       "played:never"},
    {"Recently added", "added:30d"},
    {"Lossless",       "format:lossless"},
    {"4\xE2\x98\x85+", "rating:>=4"},
};

// The normal window, in pixels at 96 DPI. The player band runs across the top: the handle, the
// transport and order buttons, the elapsed time, the waveform seek bar, the remaining time and the
// volume; under it the now playing line (cover, title, artist line), then the Library: the tab
// strip with the search box on its right, the view row (Library tab only), the list, the status bar.
constexpr int kPad = 4;            // the window's side margin
constexpr int kLayoutBarHeight = 34;  // the live Layout Top Bar when shown
constexpr int kGrip = 12;          // the player's handle, left of the buttons
constexpr int kBandTop = 3;        // the band's distance from the top
constexpr int kButton = 26;        // a transport button (square), and the band's height
inline constexpr int kBandWaveHeights[] = {0, 26, 44, 72, 108, 144};  // 0 follows the layout preset
constexpr int kOrderGap = 6;       // between the transport (prev, play, next) and order buttons
constexpr int kButtonsGap = 8;     // after the buttons
constexpr int kTimeWidth = 58;     // the elapsed and remaining times
constexpr int kTimeHeight = 18;
constexpr int kTimeGap = 6;        // between a time and the seek bar
constexpr int kVolumeWidth = 90;
constexpr int kSpeakerWidth = 20;  // the speaker glyph left of the volume
constexpr int kVolumeGap = 24;     // between the remaining time's room and the speaker
constexpr int kSliderInset = 8;    // from each end to the handle's centre, also used for hit testing
constexpr int kSliderTrackHeight = 4, kSliderThumbWidth = 3, kSliderThumbHeight = 14;
constexpr int kBandGap = 4;        // under the band and under the now playing line
constexpr int kCover = 48;         // the now playing cover
constexpr int kLargeCover = 96;    // the same with Customize layout > Large cover
constexpr int kCoverGap = 8;       // between the cover and the title
constexpr int kLineHeight = 16;    // the title and the artist line
constexpr int kLargeLineHeight = 18, kLargeLineGap = 2;  // the two lines beside a large cover
// The title's distance below the cover's top: the title and artist lines centred beside it.
constexpr int NowPlayingTextTop(int cover, int line, int gap) { return (cover - 2 * line - gap) / 2; }
constexpr int kTabRow = 24;        // the tab strip
constexpr int kShelfTabWidth = 74;  // Shelf (3D library studio) beside Radio
constexpr int kRadioTabWidth = 84;  // Radio and its close box at the right end of the tab strip
constexpr int kOnlineTabWidth = 86; // Online browse tab and its close box beside Radio
constexpr int kSearchWidth = 200;  // the search box (at most a third of the window)

// Starter discovery chips shown in the Online browse tab when no query is typed yet (shared by Windows and Linux).
struct OnlineBrowseChip {
    const char* label;
    const char* query;
};
inline constexpr OnlineBrowseChip kOnlineBrowseChips[] = {
    {"Top hits", "top songs"},
    {"Rap", "rap songs"},
    {"80s rock", "best rock music from 1980s"},
    {"90s hip hop", "90s hip hop"},
    {"Pop", "pop songs"},
    {"Chill lofi", "chill lofi beats"},
    {"Jazz", "jazz classics"},
    {"Metal", "metal songs"},
    {"Indie", "indie rock songs"},
    {"Electronic", "electronic music"},
};
constexpr int kSearchGap = 6;      // between the tabs and the search box
constexpr int kViewRow = 30;       // the Library's view row
constexpr int kViewButton = 22;    // a view button's height, 4 under the tabs
constexpr int kRow = 19;           // a track list row; an album header is two
constexpr int kStatus = 23;        // the status bar
constexpr int kMenuBarHeight = 20; // the menu bar (Windows draws it outside the client area)

// The status bar's parts, from the right edge: counts, then details, then messages.
constexpr int kStatusCounts = 250, kStatusDetails = 600;

// The foobar2000 toolbar's fixed bands; the oscilloscope takes the remaining width.
constexpr int kFoobarPanel = 288, kFoobarButton = 23, kFoobarSpectrum = 90, kFoobarVolume = 70;
constexpr int kFoobarSeek = 190, kFoobarScopeMin = 120, kFoobarThumb = 8, kFoobarThumbHeight = 16;
constexpr int kFoobarFrameMs = 16;

// The reference layout: the normal window's client area under the menu bar, kLayoutWidth by
// kLayoutHeight at 96 DPI, default layout, Library tab, Tracks view without the browser.
struct LayoutRect {
    const char* name;
    int x, y, w, h;
};
constexpr int kLayoutWidth = 1104, kLayoutHeight = 640;
inline constexpr LayoutRect kLayout[] = {
    {"previous", 12, 3, 26, 26},
    {"play", 38, 3, 26, 26},
    {"next", 64, 3, 26, 26},
    {"shuffle", 96, 3, 26, 26},
    {"repeat", 122, 3, 26, 26},
    {"resume", 148, 3, 26, 26},
    {"elapsed", 182, 8, 58, 18},
    {"seek", 246, 3, 676, 26},
    {"remaining", 928, 8, 58, 18},
    {"speaker", 990, 7, 20, 18},
    {"volume", 1010, 3, 90, 26},
    {"cover", 4, 33, 48, 48},
    {"title", 60, 41, 1040, 16},
    {"subtitle", 60, 57, 1040, 16},
    {"tabs", 0, 85, 736, 24},
    {"shelf_tab", 736, 85, 74, 24},
    {"radio_tab", 810, 85, 84, 24},
    {"search", 900, 86, 200, 22},
    {"list", 0, 139, 1104, 478},
    {"status", 0, 617, 1104, 23},
};

}  // namespace ui
