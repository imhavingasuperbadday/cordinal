// Windows 3D Bookshelf, Crate, 3D Showcase, and Disc Tray studio (app_shelf.h).
// Pure Win32 + true 3D perspective software rendering (shelf_render.h), theme-aware via Palette,
// atomic & undoable via SubmitTagWrites, and zero idle memory when closed.
#include "app.h"
#include "app_search_online.h"
#include "app_shelf.h"
#include "shelf.h"
#include "shelf_render.h"
#include "thumbs.h"
#include "textcase.h"
#include "sort.h"

#include <commdlg.h>
#include <shlwapi.h>

#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <unordered_set>

namespace app {

namespace {

constexpr wchar_t kShelfClass[] = L"CordinalShelfStudio";
constexpr UINT_PTR kShelfAnimTimer = 91;

enum TrayCtrlId : int {
    kEditAlbum = 6101,
    kEditArtist,
    kEditYear,
    kEditGenre,
    kEditShelf,
    kEditNewShelf,
};

struct HitBtn {
    RECT rc{};
    int id = 0;
    std::wstring label;
    bool active = false;
    bool primary = false;
    bool accentDot = false;
    bool disabled = false;
};

enum BtnId : int {
    kBtnStyleCases = 1,
    kBtnStyleSpines,
    kBtnStyleShowcase,
    kBtnGroup0 = 10,  // + GroupBy
    kBtnNewShelf = 30,
    kBtnToggleCrate,
    kBtnToggleTray,
    kBtnUndo,
    kBtnTools,
    kBtnExit,
    // Crate buttons
    kBtnBucket0 = 40,  // + CrateBucket
    kBtnCrateAdd = 50,
    kBtnCrateSimilar,
    kBtnCrateClean,
    kBtnCrateSplit,
    // Inspector buttons
    kBtnInspClose = 60,
    kBtnInspPlay,
    kBtnInspToTray,
    kBtnInspTags,
    kBtnInspMb,
    kBtnInspCover,
    kBtnInspShelf,
    kBtnInspClean,
    kBtnInspOrganize,
    kBtnInspConvert,
    kBtnInspShowLib,
    // Showcase nav buttons
    kBtnShowPrev = 74,
    kBtnShowPlay,
    kBtnShowTray,
    kBtnShowNext,
    // Disc Tray buttons
    kBtnTrayPut = 80,
    kBtnTrayUp,
    kBtnTrayDown,
    kBtnTrayOrder = 84,
    kBtnTrayClear,
    kBtnTrayClean,
    kBtnTraySplit,
    kBtnTrayShelfPick,
    kBtnTrayOrganize,
    kBtnTrayConvert,
    kBtnTrayMb,
    kBtnTrayCover,
    kBtnTrayDiscCap,
    kBtnNewShelfOk,
    kBtnNewShelfCancel,
};

struct CaseHit {
    int rowIdx = -1;
    int discIdx = -1;
    int flatIdx = -1;
    RECT rc{};
    RECT caseRc{};
    std::wstring key;
};

struct ShelfHit {
    int rowIdx = -1;
    RECT rc{};
    RECT headerRc{};
};

struct CrateRowHit {
    size_t idx = 0;
    TrackId id = kInvalidTrack;
    RECT rc{};
    RECT playRc{};
    RECT addRc{};
};

struct TrayRowHit {
    size_t idx = 0;
    TrackId id = kInvalidTrack;
    RECT rc{};
    RECT delRc{};
};

struct InspRowHit {
    size_t idx = 0;
    TrackId id = kInvalidTrack;
    RECT rc{};
};

struct AnimVal {
    float pull = 0.0f;
    float peek = 0.0f;
};

struct CachedCover {
    ArtImage img;
    Rgb spineColor = 0;
    bool attempted = false;
};

struct ShelfState {
    HWND tab = nullptr;
    HWND view = nullptr;
    bool open = false;
    bool tabOpen = true;
    bool storeLoaded = false;

    shelf::ShelfStore store;
    shelf::Bookcase bookcase;
    shelf::CrateBucket bucket = shelf::CrateBucket::Loose;
    shelf::CrateCounts crateCounts;
    std::vector<TrackId> crateIds;
    std::unordered_set<TrackId> crateSel;
    int crateAnchor = -1;
    int crateScroll = 0;

    shelf::DiscTray tray;
    int trayScroll = 0;
    int traySel = -1;
    ArtImage trayCoverPreview;
    float discSpin = 0.42f;
    float discSpinVel = 0.0f;

    std::wstring query;
    uint32_t builtRevision = UINT32_MAX;
    uint64_t builtInboxHash = 0;

    // Shelf scroll, showcase glide & selection
    int shelfScroll = 0;
    int shelfScrollTarget = 0;
    float shelfScrollF = 0.0f;
    int shelfContentH = 0;
    int showcaseTarget = 0;
    float showcasePos = 0.0f;
    std::wstring selectedKey;
    std::wstring hoveredKey;
    float hoverRelX = 0.5f;   // 0..1 target cursor position inside hovered 3D case
    float hoverRelY = 0.5f;
    float hoverTiltX = 0.5f;  // smoothly damped 3D tilt position (zero mouse jitter!)
    float hoverTiltY = 0.5f;
    bool showInspector = false;
    int inspScroll = 0;

    // Smooth QPC delta-time 3D pull/peek spring states keyed by disc key
    std::unordered_map<std::wstring, AnimVal> anims;
    bool animTimerOn = false;
    LARGE_INTEGER animLastQpc{};
    LARGE_INTEGER animQpcFreq{};

    // Drag & drop state inside Shelf Studio
    enum class DragKind { None, CrateTracks, ShelfCase };
    DragKind dragKind = DragKind::None;
    bool dragActive = false;
    POINT dragStart{};
    POINT dragPt{};
    std::vector<TrackId> dragTracks;
    std::wstring dragCaseKey;
    std::wstring dragLabel;
    int dropShelfRow = -1;
    std::wstring dropCaseKey;
    bool dropOnTray = false;

    // Inline "New Shelf" input prompt
    bool newShelfPrompt = false;
    std::vector<TrackId> pendingAssignAfterNewShelf;
    HWND editNewShelf = nullptr;

    // Native borderless themed Edit controls inside the Disc Tray (custom-framed in DrawStudio!)
    HWND editAlbum = nullptr, editArtist = nullptr, editYear = nullptr, editGenre = nullptr, editShelf = nullptr;
    RECT rcEditAlbum{}, rcEditArtist{}, rcEditYear{}, rcEditGenre{}, rcEditShelf{}, rcEditNewShelf{};
    bool syncingEdits = false;
    HFONT spineFont = nullptr;

    // Layout rects & hit tables rebuilt each paint
    RECT rcToolbar{}, rcCrate{}, rcCrateList{}, rcShelf{}, rcInspector{}, rcInspList{}, rcTray{}, rcTrayList{};
    RECT rcTrayLid{}, rcTrayDisc{};
    std::vector<HitBtn> buttons;
    std::vector<CaseHit> caseHits;
    std::vector<ShelfHit> shelfHits;
    std::vector<CrateRowHit> crateHits;
    std::vector<TrayRowHit> trayHits;
    std::vector<InspRowHit> inspHits;
    int hoverBtn = 0;
    int hoverCrateRow = -1;
    int hoverTrayRow = -1;
    int hoverInspRow = -1;
    bool mouseTracked = false;

    // Lazy visual cache (100% freed by ShelfUnloadVisuals when closed!)
    shelf3d::Canvas canvas3d;
    shelf3d::Canvas showcaseBg;
    int showcaseBgW = 0, showcaseBgH = 0;
    Rgb showcaseBgHero = 0, showcaseBgPal = 0;
    bool showcaseBgDark = true;
    ThumbLoader thumbs;
    bool thumbsStarted = false;
    std::unordered_map<uint64_t, CachedCover> covers;
};

ShelfState s;

Rgb BlendRgb(Rgb a, Rgb b, int pct) {
    auto ch = [&](int shift) -> Rgb {
        int x = (int)((a >> shift) & 0xFF), y = (int)((b >> shift) & 0xFF);
        return (Rgb)(x + (y - x) * pct / 100) << shift;
    };
    return ch(16) | ch(8) | ch(0);
}

void EnsureStoreLoaded() {
    if (s.storeLoaded) return;
    s.store = shelf::LoadStore(g.dataDir);
    s.tray.capacityMin = s.store.trayCapacityMin;
    s.storeLoaded = true;
}

void PersistStore() {
    EnsureStoreLoaded();
    s.store.trayCapacityMin = s.tray.capacityMin;
    shelf::SaveStore(g.dataDir, s.store);
}

std::vector<TrackId> InboxTracks() {
    for (const auto& pl : g.playlists)
        if (pl.kind == PlaylistKind::Inbox) return pl.items;
    return {};
}

uint64_t HashIds(const std::vector<TrackId>& ids) {
    uint64_t h = 14695981039346656037ull ^ ids.size();
    for (TrackId id : ids) h = (h ^ id) * 1099511628211ull;
    return h;
}

const shelf::ShelfDisc* FindDiscByKey(const std::wstring& key) {
    if (key.empty()) return nullptr;
    for (const auto& r : s.bookcase.rows)
        for (const auto& d : r.discs)
            if (d.key == key) return &d;
    return nullptr;
}

std::vector<const shelf::ShelfDisc*> FlatDiscs() {
    std::vector<const shelf::ShelfDisc*> out;
    for (const auto& r : s.bookcase.rows)
        for (const auto& d : r.discs) out.push_back(&d);
    return out;
}

void StartAnimTimer() {
    if (!s.view || !s.open || s.animTimerOn) return;
    if (!s.animQpcFreq.QuadPart) QueryPerformanceFrequency(&s.animQpcFreq);
    QueryPerformanceCounter(&s.animLastQpc);
    SetTimer(s.view, kShelfAnimTimer, 10, nullptr);
    s.animTimerOn = true;
}

void StopAnimTimer() {
    if (!s.view || !s.animTimerOn) return;
    KillTimer(s.view, kShelfAnimTimer);
    s.animTimerOn = false;
}

void EnsureThumbsStarted() {
    if (s.thumbsStarted || !g.hwnd) return;
    s.thumbs.Start(g.hwnd, WM_APP_SHELF_ART, g.dataDir + L"\\thumbs", 2, ReducedMemoryMode());
    s.thumbsStarted = true;
}

void RequestCoverFor(TrackId id, int reqSize = 0) {
    if (id == kInvalidTrack || !g_lib.Contains(id) || !s.open) return;
    const Track& t = g_lib[id];
    const std::wstring path = g_lib.Path(id);
    const uint64_t key = ThumbLoader::Key(path, t.fileTime);
    if (s.covers.count(key)) return;
    if (s.covers.size() > 360) return;
    s.covers[key] = CachedCover{};
    EnsureThumbsStarted();
    int sz = reqSize > 0 ? reqSize : std::clamp(S(200), 144, 280);
    s.thumbs.Request(key, path, sz);
}

const CachedCover* LookupCover(TrackId id) {
    if (id == kInvalidTrack || !g_lib.Contains(id)) return nullptr;
    const Track& t = g_lib[id];
    const uint64_t key = ThumbLoader::Key(g_lib.Path(id), t.fileTime);
    auto it = s.covers.find(key);
    if (it == s.covers.end()) {
        RequestCoverFor(id);
        return nullptr;
    }
    return &it->second;
}

void DecodeTrayCoverPreview() {
    s.trayCoverPreview = {};
    if (s.tray.draft.cover && !s.tray.draft.cover->empty()) {
        const std::string& bytes = *s.tray.draft.cover;
        if (IStream* st = SHCreateMemStream(reinterpret_cast<const BYTE*>(bytes.data()), (UINT)bytes.size())) {
            DecodeImage(st, std::clamp(S(180), 120, 256), s.trayCoverPreview);
            st->Release();
        }
        return;
    }
    if (s.tray.draft.cover && s.tray.draft.cover->empty()) return;
    for (TrackId id : s.tray.draft.tracks) {
        if (!g_lib.Contains(id)) continue;
        if (LoadAlbumArt(g_lib.Path(id), std::clamp(S(180), 120, 256), s.trayCoverPreview)) break;
    }
}

void SyncTrayEditsFromDraft() {
    if (!s.editAlbum) return;
    s.syncingEdits = true;
    SetTextIfChanged(s.editAlbum, s.tray.draft.title);
    SetTextIfChanged(s.editArtist, s.tray.draft.artist);
    SetTextIfChanged(s.editYear, s.tray.draft.date);
    SetTextIfChanged(s.editGenre, s.tray.draft.genre);
    SetTextIfChanged(s.editShelf, s.tray.shelfName);
    s.syncingEdits = false;
}

void ReadTrayEditsIntoDraft() {
    if (!s.editAlbum || s.syncingEdits) return;
    s.tray.draft.title = WindowText(s.editAlbum);
    s.tray.draft.artist = WindowText(s.editArtist);
    s.tray.draft.date = WindowText(s.editYear);
    s.tray.draft.genre = WindowText(s.editGenre);
    s.tray.shelfName = WindowText(s.editShelf);
}

void RebuildData(bool force = false) {
    EnsureStoreLoaded();
    const auto inbox = InboxTracks();
    const uint64_t inboxHash = HashIds(inbox);
    if (!force && s.builtRevision == g_lib.Revision() && s.builtInboxHash == inboxHash) return;
    s.builtRevision = g_lib.Revision();
    s.builtInboxHash = inboxHash;
    s.bookcase = shelf::BuildBookcase(g_lib, s.store, s.query, inbox);
    s.crateCounts = shelf::CountCrateBuckets(g_lib, inbox);
    s.crateIds = shelf::BuildCrate(g_lib, s.bucket, s.query, inbox);
    std::unordered_set<TrackId> alive(s.crateIds.begin(), s.crateIds.end());
    for (auto it = s.crateSel.begin(); it != s.crateSel.end();)
        it = alive.count(*it) ? std::next(it) : s.crateSel.erase(it);
    std::erase_if(s.tray.draft.tracks, [](TrackId id) { return !g_lib.Contains(id); });
    shelf::SyncDiscTrayMetrics(g_lib, s.tray);
    auto flat = FlatDiscs();
    if (!flat.empty()) {
        s.showcaseTarget = std::clamp(s.showcaseTarget, 0, (int)flat.size() - 1);
        s.showcasePos = std::clamp(s.showcasePos, 0.0f, (float)(flat.size() - 1));
    } else {
        s.showcaseTarget = 0;
        s.showcasePos = 0.0f;
    }
    if (!s.selectedKey.empty() && !FindDiscByKey(s.selectedKey)) {
        s.selectedKey.clear();
        s.showInspector = false;
    }
    if (s.tab) InvalidateRect(s.tab, nullptr, FALSE);
}

void CreateSpineFont() {
    if (s.spineFont) {
        DeleteObject(s.spineFont);
        s.spineFont = nullptr;
    }
    if (!g.font) return;
    LOGFONTW lf{};
    GetObjectW(g.font, sizeof(lf), &lf);
    lf.lfEscapement = 2700;
    lf.lfOrientation = 2700;
    lf.lfWeight = FW_SEMIBOLD;
    s.spineFont = CreateFontIndirectW(&lf);
}

void LayoutChildControls() {
    if (!s.view) return;
    RECT rc{};
    GetClientRect(s.view, &rc);
    const int W = rc.right, H = rc.bottom;
    const int toolH = S(38);
    const int trayH = s.store.showTray ? std::min(S(232), std::max(S(168), (H - toolH) * 42 / 100)) : 0;
    const int bodyH = std::max(0, H - toolH - trayH);
    const int crateW = s.store.showCrate ? std::min(S(276), std::max(S(196), W / 4)) : 0;
    const int inspW = s.showInspector && !s.selectedKey.empty() ? std::min(S(284), std::max(S(210), W / 4)) : 0;

    s.rcToolbar = {0, 0, W, toolH};
    s.rcCrate = {0, toolH, crateW, toolH + bodyH};
    s.rcInspector = {W - inspW, toolH, W, toolH + bodyH};
    s.rcShelf = {crateW, toolH, std::max(crateW, W - inspW), toolH + bodyH};
    s.rcTray = {0, H - trayH, W, H};

    auto placeFramedEdit = [](HWND e, RECT outer, RECT& storeOuter) {
        storeOuter = outer;
        if (!e) return;
        const int padX = S(6), padY = S(3);
        MoveWindow(e, outer.left + padX, outer.top + padY,
                   std::max(1, (int)(outer.right - outer.left) - 2 * padX),
                   std::max(1, (int)(outer.bottom - outer.top) - 2 * padY), TRUE);
    };

    if (s.editNewShelf) {
        ShowWindow(s.editNewShelf, s.newShelfPrompt ? SW_SHOWNA : SW_HIDE);
        if (s.newShelfPrompt) {
            int nx = std::clamp(S(470), S(8), std::max(S(8), W - S(290)));
            placeFramedEdit(s.editNewShelf, {nx, S(7), nx + S(156), S(31)}, s.rcEditNewShelf);
        } else {
            s.rcEditNewShelf = {};
        }
    }

    const bool showEdits = s.store.showTray && trayH >= S(150) && W >= S(560);
    for (HWND h : {s.editAlbum, s.editArtist, s.editYear, s.editGenre, s.editShelf})
        if (h) ShowWindow(h, showEdits ? SW_SHOWNA : SW_HIDE);
    if (showEdits) {
        const int lidAreaW = std::min(S(264), W / 3);
        const int rightActW = S(152);
        const int midX = lidAreaW + S(14);
        const int midW = std::max(S(160), W - lidAreaW - rightActW - S(26));
        const int yTop = s.rcTray.top + S(12);
        const int eh = S(24);
        const int gap = S(6);
        const int halfW = (midW - gap) / 2;
        placeFramedEdit(s.editAlbum, {midX, yTop, midX + halfW, yTop + eh}, s.rcEditAlbum);
        placeFramedEdit(s.editArtist, {midX + halfW + gap, yTop, midX + midW, yTop + eh}, s.rcEditArtist);
        const int yRow2 = yTop + eh + S(6);
        const int yW = S(62);
        const int gW = std::max(S(70), (midW - yW - S(28) - 2 * gap) / 2);
        const int shW = std::max(S(70), midW - yW - gW - S(28) - 2 * gap);
        placeFramedEdit(s.editYear, {midX, yRow2, midX + yW, yRow2 + eh}, s.rcEditYear);
        placeFramedEdit(s.editGenre, {midX + yW + gap, yRow2, midX + yW + gap + gW, yRow2 + eh}, s.rcEditGenre);
        placeFramedEdit(s.editShelf, {midX + yW + gap + gW + gap, yRow2, midX + yW + gap + gW + gap + shW, yRow2 + eh}, s.rcEditShelf);
    } else {
        s.rcEditAlbum = s.rcEditArtist = s.rcEditYear = s.rcEditGenre = s.rcEditShelf = {};
    }
}

// Calm, restrained pill chrome: ONLY `primary` actions fill solid accent; active toggles use a
// sleek soft accent tint + crisp accent edge/underline so the 3D artwork stays the star!
void DrawPill(HDC dc, RECT rc, const std::wstring& label, bool active, bool hovered, bool primary = false,
              bool accentDot = false, bool disabled = false) {
    const Palette& pal = P();
    Rgb fill = disabled ? pal.surface
             : primary  ? pal.accent
             : active   ? BlendRgb(pal.surface2, pal.accent, pal.dark ? 22 : 16)
             : hovered  ? pal.hover
                        : pal.surface2;
    Rgb border = disabled ? pal.border
               : primary  ? pal.accent
               : active   ? BlendRgb(pal.border, pal.accent, 70)
                          : pal.border;
    Rgb fg = disabled ? pal.faint
           : primary  ? TextOn(fill)
           : active   ? (pal.dark ? BlendRgb(pal.text, pal.accent, 22) : pal.accent)
                      : pal.text;
    HGDIOBJ op = SelectObject(dc, GetStockObject(DC_PEN));
    HGDIOBJ ob = SelectObject(dc, GetStockObject(DC_BRUSH));
    SetDCPenColor(dc, Ref(border));
    SetDCBrushColor(dc, Ref(fill));
    RoundRect(dc, rc.left, rc.top, rc.right, rc.bottom, S(5), S(5));
    if (active && !primary && !disabled) {
        FillSolid(dc, {rc.left + S(5), rc.bottom - S(2), rc.right - S(5), rc.bottom}, Ref(pal.accent));
    }
    RECT tr = rc;
    if (accentDot) {
        int ds = S(6);
        int dx = rc.left + S(7), dy = (rc.top + rc.bottom - ds) / 2;
        SetDCPenColor(dc, Ref(primary ? fg : pal.accent));
        SetDCBrushColor(dc, Ref(primary ? fg : pal.accent));
        Ellipse(dc, dx, dy, dx + ds, dy + ds);
        tr.left += ds + S(6);
    }
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, Ref(fg));
    SelectObject(dc, primary || active ? g.fontBold : g.font);
    DrawTextW(dc, label.c_str(), -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    SelectObject(dc, ob);
    SelectObject(dc, op);
}

void DrawEditFrame(HDC dc, HWND edit, const RECT& r) {
    if (!edit || !IsWindowVisible(edit) || IsRectEmpty(&r)) return;
    const Palette& pal = P();
    const bool focused = GetFocus() == edit;
    HGDIOBJ op = SelectObject(dc, GetStockObject(DC_PEN));
    HGDIOBJ ob = SelectObject(dc, GetStockObject(DC_BRUSH));
    SetDCPenColor(dc, Ref(focused ? pal.accent : pal.border));
    SetDCBrushColor(dc, Ref(pal.surface2));
    RoundRect(dc, r.left, r.top, r.right, r.bottom, S(4), S(4));
    if (focused) FillSolid(dc, {r.left + S(2), r.bottom - S(2), r.right - S(2), r.bottom}, Ref(pal.accent));
    SelectObject(dc, ob);
    SelectObject(dc, op);
}

int MeasurePillW(HDC dc, const std::wstring& label, bool dot = false) {
    HGDIOBJ old = SelectObject(dc, g.fontBold);
    RECT r{};
    DrawTextW(dc, label.c_str(), -1, &r, DT_CALCRECT | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(dc, old);
    return (int)r.right + S(16) + (dot ? S(10) : 0);
}

void BlitCanvas3D(HDC dc, const shelf3d::Canvas& c) {
    if (c.Empty()) return;
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = c.width;
    bi.bmiHeader.biHeight = -c.height;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    StretchDIBits(dc, 0, 0, c.width, c.height, 0, 0, c.width, c.height, c.pixels.data(), &bi, DIB_RGB_COLORS, SRCCOPY);
}

void DrawStudio(HDC dc, RECT rc) {
    RebuildData();
    const int W = rc.right, H = rc.bottom;
    if (W <= 0 || H <= 0) return;

    const Palette& pal = P();
    const float sc = (float)g.dpi / 96.0f;

    const int toolH = S(38);
    const int trayH = s.store.showTray ? std::min(S(232), std::max(S(168), (H - toolH) * 42 / 100)) : 0;
    const int bodyH = std::max(0, H - toolH - trayH);
    const int crateW = s.store.showCrate ? std::min(S(276), std::max(S(196), W / 4)) : 0;
    const int inspW = s.showInspector && !s.selectedKey.empty() ? std::min(S(284), std::max(S(210), W / 4)) : 0;
    s.rcToolbar = {0, 0, W, toolH};
    s.rcCrate = {0, toolH, crateW, toolH + bodyH};
    s.rcInspector = {W - inspW, toolH, W, toolH + bodyH};
    s.rcShelf = {crateW, toolH, std::max(crateW, W - inspW), toolH + bodyH};
    s.rcTray = {0, H - trayH, W, H};

    RECT clipRc{};
    GetClipBox(dc, &clipRc);
    const bool shelfOnly = !s.dragActive && !s.newShelfPrompt &&
                           s.canvas3d.width == W && s.canvas3d.height == H &&
                           !IsRectEmpty(&s.rcShelf) &&
                           clipRc.left >= s.rcShelf.left && clipRc.top >= s.rcShelf.top &&
                           clipRc.right <= s.rcShelf.right && clipRc.bottom <= s.rcShelf.bottom;

    s.caseHits.clear();
    s.shelfHits.clear();
    if (shelfOnly) {
        s.buttons.erase(std::remove_if(s.buttons.begin(), s.buttons.end(),
                                       [](const HitBtn& b) { return b.id >= kBtnShowPrev && b.id <= kBtnShowNext; }),
                        s.buttons.end());
    } else {
        s.buttons.clear();
        s.crateHits.clear();
        s.trayHits.clear();
        s.inspHits.clear();
        s.canvas3d.Resize(W, H);
        s.canvas3d.Clear(pal.bg);
    }

    const int shelfX = s.rcShelf.left, shelfY = s.rcShelf.top;
    const int shelfW = s.rcShelf.right - s.rcShelf.left;
    const int shelfH = s.rcShelf.bottom - s.rcShelf.top;
    if (shelfOnly && s.store.style != shelf::VisualStyle::Showcase3D)
        shelf3d::FillRectAlpha(s.canvas3d, shelfX, shelfY, shelfW, shelfH, pal.bg, 255);

    struct TextOverlay {
        RECT rc{};
        RECT clipRc{};  // optional tight per-item clip (keeps spine text strictly inside its spine!)
        bool hasClip = false;
        std::wstring text;
        COLORREF color = 0;
        bool bold = false;
        bool center = false;
        bool right = false;
        bool rotatedSpine = false;
        bool wrap = false;
        bool isOverlay = false;  // drawn AFTER excluding hover card from base texts (zero overlap!)
    };
    std::vector<TextOverlay> shelfTexts;
    std::wstring hoveredSpinePreviewKey;
    RECT hoveredSpineRc{};
    RECT hoverCardRc{};
    bool hasHoverCard = false;
    int maxScroll = 0;

    // --- 1. Render Center 3D Stage (3D Shelf / 3D Spines / 3D Showcase) ---
    if (s.store.style == shelf::VisualStyle::Showcase3D) {
        auto flat = FlatDiscs();
        const int count = (int)flat.size();
        Rgb heroColor = pal.accent;
        if (count > 0) {
            int centerIdx = std::clamp((int)std::lround(s.showcasePos), 0, count - 1);
            const auto* hd = flat[centerIdx];
            const auto* hc = LookupCover(hd->coverTrack);
            heroColor = (hc && hc->spineColor) ? hc->spineColor : hd->accentColor;
        }
        // Cache the radial Showcase backdrop so 60+ FPS glide/tilt blits it via fast memcpy (~0.15ms)!
        if (shelfW > 0 && shelfH > 0) {
            if (s.showcaseBgW != shelfW || s.showcaseBgH != shelfH || s.showcaseBgHero != heroColor ||
                s.showcaseBgPal != pal.bg || s.showcaseBgDark != pal.dark) {
                s.showcaseBg.Resize(shelfW, shelfH);
                shelf3d::DrawShowcaseStage(s.showcaseBg, 0, 0, shelfW, shelfH, heroColor, pal, sc);
                s.showcaseBgW = shelfW;
                s.showcaseBgH = shelfH;
                s.showcaseBgHero = heroColor;
                s.showcaseBgPal = pal.bg;
                s.showcaseBgDark = pal.dark;
            }
            const int copyW = std::min(shelfW, s.canvas3d.width - shelfX);
            const int copyH = std::min(shelfH, s.canvas3d.height - shelfY);
            if (copyW > 0 && copyH > 0) {
                for (int rowY = 0; rowY < copyH; ++rowY) {
                    std::memcpy(s.canvas3d.pixels.data() + (size_t)(shelfY + rowY) * s.canvas3d.width + shelfX,
                                s.showcaseBg.pixels.data() + (size_t)rowY * s.showcaseBg.width,
                                (size_t)copyW * sizeof(uint32_t));
                }
            }
        }

        if (count == 0) {
            shelfTexts.push_back({{shelfX + S(20), shelfY + shelfH / 2 - S(16), shelfX + shelfW - S(20), shelfY + shelfH / 2 + S(16)},
                                  {}, false, L"No albums to showcase yet — drag loose tracks from the Crate into the Disc Tray!",
                                  Ref(pal.sub), false, true, false, false, false, false});
        } else {
            const int heroSize = std::clamp(std::min(shelfW / 3, shelfH * 46 / 100), S(136), S(236));
            const int floorY = shelfY + (int)((float)shelfH * 0.67f);
            const int centerX = shelfX + shelfW / 2;
            const int centerIdx = std::clamp((int)std::lround(s.showcasePos), 0, count - 1);

            // Depth-sort: draw outer flanking cases first (-4..+4), then the center hero last on top!
            std::vector<int> order;
            const int span = 4;
            for (int dist = span; dist >= 1; --dist) {
                if (centerIdx - dist >= 0) order.push_back(centerIdx - dist);
                if (centerIdx + dist < count) order.push_back(centerIdx + dist);
            }
            order.push_back(centerIdx);

            // Generous gallery spacing so the hero's peeking printed disc and flanking cases never crowd!
            const float baseGap = (float)heroSize * 1.14f;
            const float sideStep = (float)heroSize * 0.62f;

            for (int idx : order) {
                const auto* disc = flat[idx];
                const float rel = (float)idx - s.showcasePos;  // negative = left, 0 = center, positive = right
                const float absR = std::fabs(rel);
                const float centerBlend = std::clamp(1.0f - absR, 0.0f, 1.0f);

                float sign = rel < 0.0f ? -1.0f : (rel > 0.0f ? 1.0f : 0.0f);
                float offsetX = absR < 1.0f ? (rel * baseGap) : (sign * (baseGap + (absR - 1.0f) * sideStep));
                int sz = (int)((float)heroSize * (0.72f + 0.28f * centerBlend));
                int caseCx = centerX + (int)offsetX;
                if (caseCx + sz < shelfX - S(24) || caseCx - sz > shelfX + shelfW + S(24)) continue;

                const auto* cov = LookupCover(disc->coverTrack);
                shelf3d::TextureView tex{};
                Rgb spineCol = disc->accentColor ? disc->accentColor : shelf::FallbackSpineColor(disc->title, pal.dark);
                if (cov && !cov->img.Empty()) {
                    tex = {cov->img.pixels.data(), cov->img.width, cov->img.height};
                    if (cov->spineColor) spineCol = cov->spineColor;
                }

                // True amphitheater Cover Flow yaw: left cases face RIGHT (+46 deg), right cases face LEFT (-46 deg)!
                float baseYaw = -sign * (46.0f * std::min(1.0f, absR));
                float pitch = -4.5f;
                float specX = 0.35f, specY = 0.30f;
                bool isHov = disc->key == s.hoveredKey;
                if (idx == centerIdx && isHov) {
                    baseYaw += (s.hoverTiltX - 0.5f) * 24.0f;
                    pitch = -3.5f + (0.5f - s.hoverTiltY) * 16.0f;
                    specX = 1.0f - s.hoverTiltX;
                    specY = 1.0f - s.hoverTiltY;
                }

                shelf3d::CaseParams cp{};
                cp.cx = caseCx;
                cp.floorY = floorY - (int)(absR * 7.0f * sc);
                cp.size = sz;
                cp.discCount = (int)disc->discCount;
                cp.yawDeg = baseYaw;
                cp.pitchDeg = pitch;
                cp.pull = centerBlend * 0.62f + (isHov ? 0.22f : 0.0f);
                cp.discPeek = centerBlend > 0.72f ? (centerBlend - 0.72f) * 3.3f : 0.0f;
                cp.spinAngle = s.discSpin;
                cp.specX = specX;
                cp.specY = specY;
                cp.spineColor = spineCol;
                cp.selected = idx == centerIdx;
                cp.hovered = isHov;
                cp.drawReflection = true;
                cp.drawShadow = true;
                cp.printedDisc = true;
                shelf3d::DrawCase3D(s.canvas3d, cp, tex, pal, sc);

                if (!tex.Valid() && centerBlend > 0.45f) {
                    RECT artR{(int)std::min(cp.frontQuad[0].x, cp.frontQuad[3].x) + S(12),
                              (int)std::max(cp.frontQuad[0].y, cp.frontQuad[1].y) + S(14),
                              (int)std::max(cp.frontQuad[1].x, cp.frontQuad[2].x) - S(12),
                              (int)std::min(cp.frontQuad[2].y, cp.frontQuad[3].y) - S(14)};
                    shelfTexts.push_back({artR, artR, true, disc->title, Ref(TextOn(spineCol)), true, true, false, false, true, false});
                }

                RECT hitRc{cp.cx - sz / 2, cp.floorY - sz - S(14), cp.cx + sz / 2, cp.floorY + S(12)};
                s.caseHits.push_back({-1, -1, idx, hitRc, hitRc, disc->key});
            }

            // Hero metadata & action bar cleanly centered on the reflective studio floor
            const auto* hero = flat[centerIdx];
            const int metaY = floorY + (int)((float)heroSize * 0.28f) + S(10);
            shelfTexts.push_back({{shelfX + S(24), metaY, shelfX + shelfW - S(24), metaY + S(22)},
                                  {}, false, hero->title, Ref(pal.text), true, true, false, false, false, false});
            std::wstring sub = hero->artist.empty() ? L"Unknown Artist" : hero->artist;
            if (!hero->year.empty()) sub += L"  \x00B7  " + hero->year;
            sub += L"  \x00B7  " + std::to_wstring(hero->tracks.size()) + L" tracks  \x00B7  " + FormatTotalDuration(hero->totalSeconds);
            if (!hero->shelfName.empty()) sub += L"  \x00B7  Shelf: " + hero->shelfName;
            shelfTexts.push_back({{shelfX + S(24), metaY + S(22), shelfX + shelfW - S(24), metaY + S(40)},
                                  {}, false, sub, Ref(pal.sub), false, true, false, false, false, false});
            // Showcase action buttons
            const int sby = metaY + S(46), sbh = S(26);
            const int totalBtnW = S(304);
            int bx = centerX - totalBtnW / 2;
            auto qBtn = [&](int bid, int bw, const std::wstring& lbl, bool pri = false, bool dis = false) {
                s.buttons.push_back({{bx, sby, bx + bw, sby + sbh}, bid, lbl, false, pri, false, dis});
                bx += bw + S(6);
            };
            qBtn(kBtnShowPrev, S(42), L"\x25C0", false, centerIdx <= 0);
            qBtn(kBtnShowPlay, S(96), L"\x25B6 Play", true, false);
            qBtn(kBtnShowTray, S(106), L"Open in Tray", false, false);
            qBtn(kBtnShowNext, S(42), L"\x25B6", false, centerIdx + 1 >= count);
        }
    } else {
        // 3D Shelf (Cases) or 3D Spines Bookcase
        const int marginX = S(18);
        const int innerW = std::max(S(140), shelfW - 2 * marginX);
        const int headerH = S(28);
        const int ledgeH = S(12);
        const int captionH = s.store.style == shelf::VisualStyle::Cases3D ? S(42) : S(16);
        const int caseSize = S(124);
        const int caseStepX = S(182);  // generous breathing room so peeking printed discs never crowd neighbors!
        const int spineH = S(150);
        const float vanishX = (float)(shelfX + shelfW / 2);

        int cursorY = shelfY + S(12) - s.shelfScroll;
        int totalH = S(24);
        for (int rIdx = 0; rIdx < (int)s.bookcase.rows.size(); ++rIdx) {
            const auto& row = s.bookcase.rows[rIdx];
            const int rowStartY = cursorY;
            const bool isDropRow = s.dragActive && s.dropShelfRow == rIdx;

            const int perTier = s.store.style == shelf::VisualStyle::Cases3D
                              ? std::max(1, (innerW - S(56)) / caseStepX)
                              : std::max(1, (innerW - S(56)) / S(30));
            const int numTiers = std::max(1, (int)((row.discs.size() + perTier - 1) / perTier));
            const int bayH = s.store.style == shelf::VisualStyle::Cases3D ? (caseSize + S(48)) : (spineH + S(42));
            const int tierTotalH = bayH + ledgeH + captionH + S(12);

            RECT hdrRc{shelfX + marginX, cursorY, shelfX + shelfW - marginX, cursorY + headerH};
            if (hdrRc.bottom >= shelfY && hdrRc.top <= s.rcShelf.bottom) {
                std::wstring countText = std::to_wstring(row.discs.size()) +
                                         (row.discs.size() == 1 ? L" disc" : L" discs");
                shelfTexts.push_back({{hdrRc.left + S(6), hdrRc.top, hdrRc.right - S(86), hdrRc.bottom},
                                      {}, false, row.name, Ref(isDropRow ? pal.accent : pal.text), true, false, false, false, false});
                shelfTexts.push_back({{hdrRc.right - S(84), hdrRc.top, hdrRc.right - S(6), hdrRc.bottom},
                                      {}, false, countText, Ref(pal.sub), false, false, true, false, false});
            }
            cursorY += headerH;
            totalH += headerH;

            for (int t = 0; t < numTiers; ++t) {
                const int bayY = cursorY;
                const bool visible = bayY + tierTotalH >= shelfY && bayY <= s.rcShelf.bottom;
                if (visible) {
                    const int lightPools = std::clamp(innerW / S(320), 2, 4);
                    shelf3d::DrawShelfTier(s.canvas3d, shelfX + marginX, bayY, innerW, bayH, ledgeH, pal,
                                           isDropRow, sc, lightPools);
                    if (row.discs.empty() && t == 0) {
                        shelfTexts.push_back({{shelfX + marginX + S(28), bayY + bayH / 2 - S(12),
                                               shelfX + shelfW - marginX - S(28), bayY + bayH / 2 + S(12)},
                                              {}, false, L"Drag discs here or mint one in the Disc Tray below",
                                              Ref(pal.faint), false, true, false, false, false});
                    }
                    const int startIdx = t * perTier;
                    const int endIdx = std::min((int)row.discs.size(), startIdx + perTier);
                    int cx = shelfX + marginX + S(36);
                    const int shelfFloorY = bayY + bayH - S(14);

                    for (int dIdx = startIdx; dIdx < endIdx; ++dIdx) {
                        const auto& disc = row.discs[dIdx];
                        const auto* cov = LookupCover(disc.coverTrack);
                        shelf3d::TextureView tex{};
                        Rgb spineCol = disc.accentColor ? disc.accentColor : shelf::FallbackSpineColor(disc.title, pal.dark);
                        if (cov && !cov->img.Empty()) {
                            tex = {cov->img.pixels.data(), cov->img.width, cov->img.height};
                            if (cov->spineColor) spineCol = cov->spineColor;
                        }
                        const bool isSel = disc.key == s.selectedKey;
                        const bool isHov = disc.key == s.hoveredKey;
                        const bool isDropCase = s.dragActive && s.dropCaseKey == disc.key;
                        const AnimVal anim = s.anims.count(disc.key) ? s.anims[disc.key] : AnimVal{};

                        if (s.store.style == shelf::VisualStyle::Cases3D) {
                            const int centerCaseX = cx + caseSize / 2;
                            // Real 3D camera angle: every case stands angled ~24 deg on the shelf,
                            // subtly influenced by horizontal perspective across the cabinet, and
                            // turns smoothly toward your cursor with interactive pitch/yaw tilt on hover!
                            const float shelfFrac = ((float)centerCaseX - vanishX) / std::max(1.0f, (float)innerW * 0.5f);
                            float restYaw = 23.0f - shelfFrac * 6.0f;  // natural 3D display rack angle
                            float yaw = restYaw * (1.0f - 0.78f * anim.pull);
                            float pitch = -6.0f * (1.0f - 0.35f * anim.pull);
                            float specX = 0.34f, specY = 0.28f;
                            if (isHov) {
                                yaw += (s.hoverTiltX - 0.5f) * 24.0f;
                                pitch += (0.5f - s.hoverTiltY) * 16.0f;
                                specX = 1.0f - s.hoverTiltX;
                                specY = 1.0f - s.hoverTiltY;
                            }

                            shelf3d::CaseParams cp{};
                            cp.cx = centerCaseX;
                            cp.floorY = shelfFloorY;
                            cp.size = caseSize;
                            cp.discCount = (int)disc.discCount;
                            cp.yawDeg = yaw;
                            cp.pitchDeg = pitch;
                            cp.pull = std::max(anim.pull, isDropCase ? 0.85f : 0.0f);
                            cp.discPeek = anim.peek;
                            cp.spinAngle = s.discSpin;
                            cp.specX = specX;
                            cp.specY = specY;
                            cp.spineColor = spineCol;
                            cp.selected = isSel;
                            cp.hovered = isHov;
                            cp.dropTarget = isDropCase;
                            cp.drawReflection = true;
                            cp.drawShadow = true;
                            cp.printedDisc = true;
                            shelf3d::DrawCase3D(s.canvas3d, cp, tex, pal, sc);

                            // Clean embossed sleeve title strictly clipped inside the projected front face!
                            if (!tex.Valid()) {
                                int ql = (int)std::max(cp.frontQuad[0].x, cp.frontQuad[3].x) + S(10);
                                int qr = (int)std::min(cp.frontQuad[1].x, cp.frontQuad[2].x) - S(8);
                                int qt = (int)std::max(cp.frontQuad[0].y, cp.frontQuad[1].y) + S(16);
                                int qb = (int)std::min(cp.frontQuad[2].y, cp.frontQuad[3].y) - S(16);
                                if (qr > ql + S(20) && qb > qt + S(16)) {
                                    RECT artTxt{ql, qt, qr, qb};
                                    shelfTexts.push_back({artTxt, artTxt, true, disc.title, Ref(TextOn(spineCol)),
                                                          true, true, false, false, true, false});
                                }
                            }

                            // Clean caption below shelf lip (including subtle format/health note instead of sticker on art)
                            const int capY = bayY + bayH + ledgeH + S(5);
                            RECT t1{cx - S(4), capY, cx + caseStepX - S(22), capY + S(17)};
                            RECT t2{cx - S(4), capY + S(17), cx + caseStepX - S(22), capY + S(33)};
                            shelfTexts.push_back({t1, {}, false, disc.title, Ref(isSel ? pal.accent : pal.text),
                                                  isSel || isHov, false, false, false, false});
                            std::wstring sub = disc.artist.empty() ? std::to_wstring(disc.tracks.size()) + L" tracks" : disc.artist;
                            if (!disc.year.empty()) sub += L" \x00B7 " + disc.year;
                            if (disc.isCord) sub += L" \x00B7 .cord";
                            else if (disc.lossless) sub += L" \x00B7 FLAC";
                            shelfTexts.push_back({t2, {}, false, sub, Ref(pal.sub), false, false, false, false, false});

                            RECT hitRc{cx - S(8), shelfFloorY - caseSize - S(16), cx + caseStepX - S(12), capY + S(36)};
                            RECT caseRc{cx - S(4), shelfFloorY - caseSize - S(10), cx + caseSize + S(12), shelfFloorY + S(4)};
                            s.caseHits.push_back({rIdx, dIdx, -1, hitRc, caseRc, disc.key});
                            cx += caseStepX;
                        } else {
                            // 3D Vertical Bookcase Spines with organic height/depth variation & strict clipping!
                            const int sw = disc.discCount > 1 ? S(34) : S(26);
                            uint32_t hHash = (uint32_t)std::hash<std::wstring>{}(disc.key);
                            const int hVar = (int)(hHash % 14) - 6;  // subtle realistic height variation
                            const int sh = spineH + S(hVar);
                            shelf3d::SpineParams sp{};
                            sp.x = cx;
                            sp.floorY = shelfFloorY;
                            sp.width = sw;
                            sp.height = sh;
                            sp.depthFrac = 0.88f + 0.04f * (float)((hHash >> 4) % 6);
                            sp.vanishX = vanishX;
                            sp.pull = std::max(anim.pull, isDropCase ? 0.9f : 0.0f);
                            sp.color = spineCol;
                            sp.selected = isSel;
                            sp.hovered = isHov;
                            sp.dropTarget = isDropCase;
                            sp.multiDisc = disc.discCount > 1;
                            shelf3d::DrawSpine3D(s.canvas3d, sp, pal, sc);

                            // Tightly clipped rotated spine text so it NEVER spills past the bottom of the spine!
                            RECT clipR{sp.outX + S(2), sp.outY + S(8), sp.outX + sp.outW - S(2), sp.outY + sp.outH - S(8)};
                            RECT spText{sp.outX + sp.outW - S(5), sp.outY + S(10), clipR.right, clipR.bottom};
                            shelfTexts.push_back({spText, clipR, true, disc.title, Ref(TextOn(spineCol)),
                                                  false, false, false, true, false});

                            RECT hitRc{sp.outX, sp.outY - S(10), sp.outX + sp.outW + S(2), shelfFloorY + S(6)};
                            s.caseHits.push_back({rIdx, dIdx, -1, hitRc, hitRc, disc.key});
                            if (isHov) {
                                hoveredSpinePreviewKey = disc.key;
                                hoveredSpineRc = hitRc;
                            }
                            cx += sw + S(3);
                        }
                    }
                }
                cursorY += tierTotalH;
                totalH += tierTotalH;
            }
            s.shelfHits.push_back({rIdx, {shelfX + marginX, rowStartY, shelfX + shelfW - marginX, cursorY}, hdrRc});
        }
        s.shelfContentH = totalH;
        maxScroll = std::max(0, s.shelfContentH - shelfH);
        s.shelfScroll = std::clamp(s.shelfScroll, 0, maxScroll);
        s.shelfScrollTarget = std::clamp(s.shelfScrollTarget, 0, maxScroll);
        s.shelfScrollF = std::clamp(s.shelfScrollF, 0.0f, (float)maxScroll);

        // Floating 3D angled cover preview card when hovering a spine (excluded from spine text clip!)
        if (s.store.style == shelf::VisualStyle::Spines3D && !hoveredSpinePreviewKey.empty() && !s.dragActive) {
            if (const auto* disc = FindDiscByKey(hoveredSpinePreviewKey)) {
                int pw = S(132);
                int cardW = pw + S(68), cardH = pw + S(68);
                int px = std::clamp<int>((int)hoveredSpineRc.right + S(14), shelfX + S(12),
                                         std::max<int>(shelfX + S(12), (int)s.rcShelf.right - cardW - S(12)));
                int py = std::clamp<int>((int)hoveredSpineRc.top - S(10), shelfY + S(10),
                                         std::max<int>(shelfY + S(10), (int)s.rcShelf.bottom - cardH - S(12)));
                hoverCardRc = {px, py, px + cardW, py + cardH};
                hasHoverCard = true;
                // Soft backdrop shadow + refined dark frosted card frame (zero spine text overlap!)
                shelf3d::FillRectAlpha(s.canvas3d, px + S(4), py + S(5), cardW, cardH, 0x000000, pal.dark ? 115 : 48);
                shelf3d::FillRectAlpha(s.canvas3d, px, py, cardW, cardH, pal.surface, 248);
                shelf3d::DrawBorder(s.canvas3d, px, py, cardW, cardH, pal.border, 235, 1);
                shelf3d::FillRectAlpha(s.canvas3d, px + 1, py + 1, cardW - 2, S(2), pal.accent, 220);
                const auto* cov = LookupCover(disc->coverTrack);
                shelf3d::TextureView tex{};
                Rgb spineCol = disc->accentColor ? disc->accentColor : shelf::FallbackSpineColor(disc->title, pal.dark);
                if (cov && !cov->img.Empty()) {
                    tex = {cov->img.pixels.data(), cov->img.width, cov->img.height};
                    if (cov->spineColor) spineCol = cov->spineColor;
                }
                shelf3d::CaseParams cp{};
                cp.cx = px + cardW / 2 - S(12);
                cp.floorY = py + pw + S(18);
                cp.size = pw;
                cp.discCount = (int)disc->discCount;
                cp.yawDeg = 16.0f;
                cp.pitchDeg = -4.5f;
                cp.pull = 0.55f;
                cp.discPeek = 0.48f;
                cp.spinAngle = s.discSpin;
                cp.spineColor = spineCol;
                cp.hovered = true;
                cp.drawReflection = false;
                cp.printedDisc = true;
                shelf3d::DrawCase3D(s.canvas3d, cp, tex, pal, sc);
                shelfTexts.push_back({{px + S(12), py + pw + S(24), px + cardW - S(12), py + pw + S(42)},
                                      hoverCardRc, true, disc->title, Ref(pal.text), true, true, false, false, false, true});
                std::wstring sub = disc->artist.empty() ? std::to_wstring(disc->tracks.size()) + L" tracks" : disc->artist;
                if (!disc->year.empty()) sub += L" \x00B7 " + disc->year;
                shelfTexts.push_back({{px + S(12), py + pw + S(42), px + cardW - S(12), py + pw + S(58)},
                                      hoverCardRc, true, sub, Ref(pal.sub), false, true, false, false, false, true});
            }
        }
    }

    // --- 2. Panel Surfaces, Inspector 3D Mini Case & 3D Open Jewel Case Disc Tray ---
    int inspHeaderEndY = s.rcInspector.top + S(10);
    if (!shelfOnly) {
        shelf3d::FillRectAlpha(s.canvas3d, 0, 0, W, toolH, pal.surface, 255);
        shelf3d::FillRectAlpha(s.canvas3d, 0, toolH - 1, W, 1, pal.border, 255);

        if (crateW > 0) {
            shelf3d::FillRectAlpha(s.canvas3d, 0, toolH, crateW, bodyH, pal.surface, 255);
            shelf3d::FillRectAlpha(s.canvas3d, crateW - 1, toolH, 1, bodyH, pal.border, 255);
        }
        if (inspW > 0) {
            shelf3d::FillRectAlpha(s.canvas3d, W - inspW, toolH, inspW, bodyH, pal.surface, 255);
            shelf3d::FillRectAlpha(s.canvas3d, W - inspW, toolH, 1, bodyH, pal.border, 255);
            // Render a crisp 3D mini jewel case + peeking printed disc right in the Inspector header!
            if (const auto* disc = FindDiscByKey(s.selectedKey)) {
                const int miniSz = S(72);
                const auto* cov = LookupCover(disc->coverTrack);
                shelf3d::TextureView tex{};
                Rgb spineCol = disc->accentColor ? disc->accentColor : shelf::FallbackSpineColor(disc->title, pal.dark);
                if (cov && !cov->img.Empty()) {
                    tex = {cov->img.pixels.data(), cov->img.width, cov->img.height};
                    if (cov->spineColor) spineCol = cov->spineColor;
                }
                shelf3d::CaseParams mp{};
                mp.cx = s.rcInspector.left + S(14) + miniSz / 2;
                mp.floorY = s.rcInspector.top + S(16) + miniSz;
                mp.size = miniSz;
                mp.discCount = (int)disc->discCount;
                mp.yawDeg = 18.0f;
                mp.pitchDeg = -5.0f;
                mp.pull = 0.25f;
                mp.discPeek = 0.55f;
                mp.spinAngle = s.discSpin;
                mp.spineColor = spineCol;
                mp.drawReflection = false;
                mp.printedDisc = true;
                shelf3d::DrawCase3D(s.canvas3d, mp, tex, pal, sc);
                inspHeaderEndY = s.rcInspector.top + S(24) + miniSz;
            }
        }
        if (trayH > 0) {
            shelf3d::FillGradV(s.canvas3d, 0, s.rcTray.top, W, trayH, pal.surface, pal.surface2, 255);
            shelf3d::FillRectAlpha(s.canvas3d, 0, s.rcTray.top, W, 1, s.dropOnTray ? pal.accent : pal.border, 255);
            if (s.dropOnTray) shelf3d::DrawBorder(s.canvas3d, 2, s.rcTray.top + 2, W - 4, trayH - 4, pal.accent, 230, 2);

            const int lidAreaW = std::min(S(264), W / 3);
            const int caseW = lidAreaW - S(20);
            const int caseH = std::min(caseW / 2, trayH - S(72));
            const int caseX = S(12);
            const int caseY = s.rcTray.top + S(14);
            s.rcTrayLid = {caseX, caseY, caseX + caseW / 2, caseY + caseH};
            s.rcTrayDisc = {caseX + caseW / 2, caseY, caseX + caseW, caseY + caseH};

            shelf3d::TextureView lidTex{};
            if (!s.trayCoverPreview.Empty())
                lidTex = {s.trayCoverPreview.pixels.data(), s.trayCoverPreview.width, s.trayCoverPreview.height};
            Rgb tint = s.tray.draft.title.empty() ? pal.surface2 : shelf::FallbackSpineColor(s.tray.draft.title, pal.dark);
            shelf3d::DrawOpenJewelCase3D(s.canvas3d, caseX, caseY, caseW, caseH, lidTex, tint,
                                         s.tray.fillRatio, s.discSpin,
                                         s.tray.capacityMin > 0 && s.tray.fillRatio > 1.0f,
                                         !s.tray.draft.tracks.empty(), s.hoverBtn == kBtnTrayCover, pal, sc);
        }
    }

    // Blit the 3D pixel buffer (clipped by DoubleBufferedPaint's surface to dirty region!)
    BlitCanvas3D(dc, s.canvas3d);

    // --- 3. Overlay crisp ClearType text & refined controls via GDI ---
    auto addBtn = [&](int id, RECT r, const std::wstring& lbl, bool active = false, bool primary = false,
                      bool dot = false, bool disabled = false) {
        s.buttons.push_back({r, id, lbl, active, primary, dot, disabled});
        DrawPill(dc, r, lbl, active, !disabled && s.hoverBtn == id, primary, dot, disabled);
    };
    // Paint Showcase buttons that were queued during stage render
    for (const auto& b : s.buttons)
        if (b.id >= kBtnShowPrev && b.id <= kBtnShowNext)
            DrawPill(dc, b.rc, b.label, b.active, !b.disabled && s.hoverBtn == b.id, b.primary, b.accentDot, b.disabled);

    // 3a. Shelf text overlays (strict per-spine clipping + hover card exclusion so spine text NEVER overlaps!)
    {
        int savedDc = SaveDC(dc);
        IntersectClipRect(dc, s.rcShelf.left, s.rcShelf.top, s.rcShelf.right, s.rcShelf.bottom);
        SetBkMode(dc, TRANSPARENT);
        auto drawTextItem = [&](const TextOverlay& t) {
            int itemSave = 0;
            if (t.hasClip) {
                itemSave = SaveDC(dc);
                IntersectClipRect(dc, t.clipRc.left, t.clipRc.top, t.clipRc.right, t.clipRc.bottom);
            }
            SetTextColor(dc, t.color);
            if (t.rotatedSpine) {
                if (!s.spineFont) CreateSpineFont();
                SelectObject(dc, s.spineFont ? s.spineFont : g.font);
                TextOutW(dc, t.rc.left, t.rc.top, t.text.c_str(), (int)t.text.size());
            } else {
                SelectObject(dc, t.bold ? g.fontBold : g.font);
                RECT rr = t.rc;
                UINT align = t.center ? DT_CENTER : t.right ? DT_RIGHT : DT_LEFT;
                UINT fl = align | DT_NOPREFIX | (t.wrap ? (DT_WORDBREAK | DT_EDITCONTROL) : (DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS));
                DrawTextW(dc, t.text.c_str(), -1, &rr, fl);
            }
            if (t.hasClip) RestoreDC(dc, itemSave);
        };
        {
            int baseSave = SaveDC(dc);
            if (hasHoverCard) ExcludeClipRect(dc, hoverCardRc.left, hoverCardRc.top, hoverCardRc.right, hoverCardRc.bottom);
            for (const auto& t : shelfTexts)
                if (!t.isOverlay) drawTextItem(t);
            RestoreDC(dc, baseSave);
        }
        if (hasHoverCard) {
            for (const auto& t : shelfTexts)
                if (t.isOverlay) drawTextItem(t);
        }
        if (maxScroll > 0 && shelfH > S(40)) {
            int sbW = S(6);
            int thumbH = std::max(S(24), shelfH * shelfH / std::max(shelfH, s.shelfContentH));
            int thumbY = shelfY + (shelfH - thumbH) * s.shelfScroll / maxScroll;
            FillSolid(dc, {s.rcShelf.right - sbW - S(2), thumbY, s.rcShelf.right - S(2), thumbY + thumbH}, Ref(pal.border));
        }
        RestoreDC(dc, savedDc);
    }
    if (shelfOnly) return;

    // 3b. Top Studio Toolbar
    {
        const int by = S(7), bh = S(24), gap = S(4);
        int x = S(10);
        auto placeLeft = [&](int id, const std::wstring& lbl, bool active = false, bool dot = false) {
            int w = MeasurePillW(dc, lbl, dot);
            if (x + w < W - S(240)) addBtn(id, {x, by, x + w, by + bh}, lbl, active, false, dot);
            x += w + gap;
        };
        placeLeft(kBtnStyleCases, L"3D Shelf", s.store.style == shelf::VisualStyle::Cases3D);
        placeLeft(kBtnStyleSpines, L"3D Spines", s.store.style == shelf::VisualStyle::Spines3D);
        placeLeft(kBtnStyleShowcase, L"3D Showcase", s.store.style == shelf::VisualStyle::Showcase3D);
        x += S(8);
        for (int i = 0; i < (int)shelf::GroupBy::Count; ++i)
            placeLeft(kBtnGroup0 + i, shelf::kGroupByLabels[i], (int)s.store.groupBy == i);
        x += S(6);
        if (s.newShelfPrompt) {
            DrawEditFrame(dc, s.editNewShelf, s.rcEditNewShelf);
            int ax = s.rcEditNewShelf.right + S(4);
            int okW = MeasurePillW(dc, L"Create");
            addBtn(kBtnNewShelfOk, {ax, by, ax + okW, by + bh}, L"Create", false, true);
            ax += okW + gap;
            int cnW = MeasurePillW(dc, L"Cancel");
            addBtn(kBtnNewShelfCancel, {ax, by, ax + cnW, by + bh}, L"Cancel");
        } else {
            placeLeft(kBtnNewShelf, L"+ Shelf");
        }

        int rx = W - S(10);
        auto placeRight = [&](int id, const std::wstring& lbl, bool active = false, bool primary = false,
                              bool dot = false, bool disabled = false) {
            int w = MeasurePillW(dc, lbl, dot);
            if (rx - w > S(200)) {
                rx -= w;
                addBtn(id, {rx, by, rx + w, by + bh}, lbl, active, primary, dot, disabled);
                rx -= gap;
            }
        };
        placeRight(kBtnExit, L"Player \x21B5");
        placeRight(kBtnTools, L"Tools \x25BE");
        std::wstring undoDesc;
        if (CanUndoTagEdit(undoDesc)) placeRight(kBtnUndo, L"Undo", false, false, true);
        std::wstring trayLbl = s.tray.draft.tracks.empty()
                                   ? L"Disc Tray"
                                   : L"Disc Tray (" + std::to_wstring(s.tray.draft.tracks.size()) + L")";
        placeRight(kBtnToggleTray, trayLbl, s.store.showTray, false, !s.tray.draft.tracks.empty());
        std::wstring crateLbl = L"Crate (" + std::to_wstring(s.crateCounts.counts[(size_t)shelf::CrateBucket::Loose]) + L")";
        placeRight(kBtnToggleCrate, crateLbl, s.store.showCrate);
    }

    // 3c. Left Panel: The Crate
    if (crateW > 0) {
        int savedDc = SaveDC(dc);
        IntersectClipRect(dc, s.rcCrate.left, s.rcCrate.top, s.rcCrate.right - 1, s.rcCrate.bottom);
        SetBkMode(dc, TRANSPARENT);
        int cy = s.rcCrate.top + S(10);
        SelectObject(dc, g.fontBold);
        SetTextColor(dc, Ref(pal.text));
        RECT ht{S(12), cy, crateW - S(12), cy + S(18)};
        DrawTextW(dc, L"THE CRATE", -1, &ht, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        SelectObject(dc, g.font);
        SetTextColor(dc, Ref(pal.sub));
        std::wstring sub = std::to_wstring(s.crateIds.size()) +
                           (s.crateIds.size() == 1 ? L" track" : L" tracks");
        if (!s.crateSel.empty()) sub += L" \x00B7 " + std::to_wstring(s.crateSel.size()) + L" selected";
        RECT st{S(12), cy + S(18), crateW - S(12), cy + S(34)};
        DrawTextW(dc, sub.c_str(), -1, &st, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
        cy += S(38);

        const int pad = S(8), bgap = S(4), bw = (crateW - 2 * pad - 2 * bgap) / 3, bh = S(22);
        for (int i = 0; i < (int)shelf::CrateBucket::Count; ++i) {
            int col = i % 3, row = i / 3;
            int bx = pad + col * (bw + bgap), by = cy + row * (bh + bgap);
            std::wstring lbl = shelf::kCrateLabels[i];
            if (s.crateCounts.counts[i] > 0 && i != (int)shelf::CrateBucket::All)
                lbl += L" " + std::to_wstring(s.crateCounts.counts[i]);
            addBtn(kBtnBucket0 + i, {bx, by, bx + bw, by + bh}, lbl, (int)s.bucket == i);
        }
        cy += 2 * (bh + bgap) + S(6);

        const int footH = S(62);
        const int listBot = std::max<int>(cy, (int)s.rcCrate.bottom - footH);
        s.rcCrateList = {0, cy, crateW - 1, listBot};
        FillSolid(dc, {S(8), cy - 1, crateW - S(8), cy}, Ref(pal.border));

        const int rowH = S(25);
        const int totalListH = (int)s.crateIds.size() * rowH;
        const int viewH = std::max(0, listBot - cy);
        s.crateScroll = std::clamp(s.crateScroll, 0, std::max(0, totalListH - viewH));
        {
            int listSave = SaveDC(dc);
            IntersectClipRect(dc, s.rcCrateList.left, s.rcCrateList.top, s.rcCrateList.right, s.rcCrateList.bottom);
            if (s.crateIds.empty()) {
                SelectObject(dc, g.font);
                SetTextColor(dc, Ref(pal.faint));
                RECT em{S(14), cy + S(18), crateW - S(14), cy + S(60)};
                DrawTextW(dc, L"All tidy here! Nothing left in this bucket.", -1, &em,
                          DT_CENTER | DT_WORDBREAK | DT_NOPREFIX);
            } else {
                const int first = std::max(0, s.crateScroll / rowH);
                const int last = std::min((int)s.crateIds.size(), (s.crateScroll + viewH) / rowH + 2);
                for (int i = first; i < last; ++i) {
                    const TrackId id = s.crateIds[i];
                    if (!g_lib.Contains(id)) continue;
                    const Track& t = g_lib[id];
                    const int ry = cy + i * rowH - s.crateScroll;
                    RECT rr{S(4), ry, crateW - S(6), ry + rowH - S(1)};
                    const bool sel = s.crateSel.count(id) != 0;
                    const bool hov = s.hoverCrateRow == i;
                    const bool playing = g.playing == id;
                    if (sel) FillSolid(dc, rr, Ref(pal.select));
                    else if (hov) FillSolid(dc, rr, Ref(pal.hover));
                    else if (i & 1) FillSolid(dc, rr, Ref(pal.surface2));

                    RECT playRc{rr.right - S(42), rr.top + S(3), rr.right - S(23), rr.bottom - S(3)};
                    RECT addRc{rr.right - S(21), rr.top + S(3), rr.right - S(2), rr.bottom - S(3)};
                    std::wstring title = t.title ? g_lib.Str(t.title) : StemOf(g_lib.Path(id));
                    std::wstring dur = FormatDuration(t.Duration());
                    SelectObject(dc, playing ? g.fontBold : g.font);
                    SetTextColor(dc, Ref(playing ? pal.playing : sel ? pal.selectText : pal.text));
                    RECT tr{rr.left + S(6), rr.top, (hov ? playRc.left : rr.right - S(42)) - S(4), rr.bottom};
                    DrawTextW(dc, title.c_str(), -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
                    if (hov || sel) {
                        DrawPill(dc, playRc, L"\x25B6", false, false);
                        DrawPill(dc, addRc, L"+", false, false, true);
                    } else {
                        SelectObject(dc, g.font);
                        SetTextColor(dc, Ref(pal.sub));
                        RECT dr{rr.right - S(42), rr.top, rr.right - S(4), rr.bottom};
                        DrawTextW(dc, dur.c_str(), -1, &dr, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
                    }
                    s.crateHits.push_back({(size_t)i, id, rr, playRc, addRc});
                }
            }
            RestoreDC(dc, listSave);
        }

        FillSolid(dc, {0, listBot, crateW - 1, listBot + 1}, Ref(pal.border));
        const int fy1 = listBot + S(6), fy2 = listBot + S(34), fw = (crateW - 2 * pad - bgap) / 2, fh = S(23);
        const bool anyCrate = !s.crateIds.empty();
        addBtn(kBtnCrateAdd, {pad, fy1, pad + fw, fy1 + fh}, L"+ Add to Disc", false, true, false, !anyCrate);
        addBtn(kBtnCrateSimilar, {pad + fw + bgap, fy1, crateW - pad, fy1 + fh}, L"Grab Similar", false, false, false, !anyCrate);
        addBtn(kBtnCrateClean, {pad, fy2, pad + fw, fy2 + fh}, L"Clean Titles", false, false, false, !anyCrate);
        addBtn(kBtnCrateSplit, {pad + fw + bgap, fy2, crateW - pad, fy2 + fh}, L"Split Artist - Title", false, false, false, !anyCrate);

        RestoreDC(dc, savedDc);
    }

    // 3d. Right Drawer: Case Inspector with Mini 3D Case Preview
    if (inspW > 0) {
        if (const auto* disc = FindDiscByKey(s.selectedKey)) {
            int savedDc = SaveDC(dc);
            IntersectClipRect(dc, s.rcInspector.left + 1, s.rcInspector.top, s.rcInspector.right, s.rcInspector.bottom);
            SetBkMode(dc, TRANSPARENT);
            const int ix = s.rcInspector.left + S(12), iw = inspW - S(24);
            const int textX = s.rcInspector.left + S(104);  // right of the 3D mini jewel case + peeking disc!
            int iy = s.rcInspector.top + S(12);

            RECT cr{s.rcInspector.right - S(28), iy - S(2), s.rcInspector.right - S(8), iy + S(18)};
            addBtn(kBtnInspClose, cr, L"\x00D7");
            SelectObject(dc, g.fontBold);
            SetTextColor(dc, Ref(pal.text));
            RECT tr{textX, iy, cr.left - S(4), iy + S(20)};
            DrawTextW(dc, disc->title.c_str(), -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
            iy += S(20);

            SelectObject(dc, g.font);
            SetTextColor(dc, Ref(pal.sub));
            std::wstring meta = disc->artist.empty() ? L"Unknown Artist" : disc->artist;
            if (!disc->year.empty()) meta += L" \x00B7 " + disc->year;
            RECT mr{textX, iy, ix + iw, iy + S(17)};
            DrawTextW(dc, meta.c_str(), -1, &mr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
            iy += S(18);

            std::wstring info = std::to_wstring(disc->tracks.size()) + L" tracks \x00B7 " + FormatTotalDuration(disc->totalSeconds);
            RECT ir{textX, iy, ix + iw, iy + S(16)};
            SetTextColor(dc, Ref(pal.faint));
            DrawTextW(dc, info.c_str(), -1, &ir, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
            iy += S(17);

            std::wstring badge = !disc->shelfName.empty() ? (L"Shelf: " + disc->shelfName) : disc->healthNote;
            if (!badge.empty()) {
                RECT hr{textX, iy, ix + iw, iy + S(16)};
                SetTextColor(dc, Ref(!disc->shelfName.empty() ? pal.accent : disc->healthScore < 85 ? pal.amber : pal.ok));
                DrawTextW(dc, badge.c_str(), -1, &hr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
            }

            iy = std::max(iy + S(20), inspHeaderEndY + S(6));

            const int gap = S(4), bh = S(23);
            const int halfW = (iw - gap) / 2;
            const int thirdW = (iw - 2 * gap) / 3;
            addBtn(kBtnInspPlay, {ix, iy, ix + halfW, iy + bh}, L"\x25B6 Play Album", false, true);
            addBtn(kBtnInspToTray, {ix + halfW + gap, iy, ix + iw, iy + bh}, L"Open in Tray");
            iy += bh + gap;
            addBtn(kBtnInspShelf, {ix, iy, ix + halfW, iy + bh}, L"Move Shelf \x25BE");
            addBtn(kBtnInspCover, {ix + halfW + gap, iy, ix + iw, iy + bh}, L"Cover \x25BE");
            iy += bh + gap;
            addBtn(kBtnInspTags, {ix, iy, ix + thirdW, iy + bh}, L"Tags...");
            addBtn(kBtnInspMb, {ix + thirdW + gap, iy, ix + 2 * thirdW + gap, iy + bh}, L"MusicBrainz");
            addBtn(kBtnInspClean, {ix + 2 * (thirdW + gap), iy, ix + iw, iy + bh}, L"Clean");
            iy += bh + gap;
            addBtn(kBtnInspOrganize, {ix, iy, ix + thirdW, iy + bh}, L"Organize");
            addBtn(kBtnInspConvert, {ix + thirdW + gap, iy, ix + 2 * thirdW + gap, iy + bh}, L"Convert");
            addBtn(kBtnInspShowLib, {ix + 2 * (thirdW + gap), iy, ix + iw, iy + bh}, L"In Library");
            iy += bh + S(10);

            FillSolid(dc, {ix, iy, ix + iw, iy + 1}, Ref(pal.border));
            iy += S(6);

            s.rcInspList = {s.rcInspector.left + 1, iy, s.rcInspector.right, s.rcInspector.bottom};
            const int rowH = S(22);
            const int viewH = std::max(0, (int)(s.rcInspList.bottom - iy));
            const int totH = (int)disc->tracks.size() * rowH;
            s.inspScroll = std::clamp(s.inspScroll, 0, std::max(0, totH - viewH));
            int lsave = SaveDC(dc);
            IntersectClipRect(dc, s.rcInspList.left, s.rcInspList.top, s.rcInspList.right, s.rcInspList.bottom);
            for (size_t i = 0; i < disc->tracks.size(); ++i) {
                TrackId id = disc->tracks[i];
                if (!g_lib.Contains(id)) continue;
                int ry = iy + (int)i * rowH - s.inspScroll;
                if (ry + rowH < iy || ry > s.rcInspList.bottom) continue;
                RECT rr{ix - S(4), ry, ix + iw + S(4), ry + rowH - 1};
                if (s.hoverInspRow == (int)i) FillSolid(dc, rr, Ref(pal.hover));
                const Track& t = g_lib[id];
                const bool playing = g.playing == id;
                SelectObject(dc, playing ? g.fontBold : g.font);
                SetTextColor(dc, Ref(playing ? pal.playing : pal.text));
                std::wstring line = (t.trackNo ? std::to_wstring(t.trackNo) + L". " : L"") +
                                    (t.title ? g_lib.Str(t.title) : StemOf(g_lib.Path(id)));
                RECT ltr{rr.left + S(4), rr.top, rr.right - S(42), rr.bottom};
                DrawTextW(dc, line.c_str(), -1, &ltr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
                SetTextColor(dc, Ref(pal.sub));
                SelectObject(dc, g.font);
                std::wstring dur = FormatDuration(t.Duration());
                RECT dr{rr.right - S(40), rr.top, rr.right - S(4), rr.bottom};
                DrawTextW(dc, dur.c_str(), -1, &dr, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
                s.inspHits.push_back({i, id, rr});
            }
            RestoreDC(dc, lsave);
            RestoreDC(dc, savedDc);
        }
    }

    // 3e. Bottom Dock: 3D Open Jewel Case Disc Tray + sleek themed borderless Edit frames!
    if (trayH > 0) {
        int savedDc = SaveDC(dc);
        IntersectClipRect(dc, s.rcTray.left, s.rcTray.top, s.rcTray.right, s.rcTray.bottom);
        SetBkMode(dc, TRANSPARENT);
        const int lidAreaW = std::min(S(264), W / 3);
        const int rightActW = S(152);

        if (s.trayCoverPreview.Empty()) {
            SelectObject(dc, g.font);
            SetTextColor(dc, Ref(pal.sub));
            RECT lt = s.rcTrayLid;
            InflateRect(&lt, -S(8), -S(8));
            DrawTextW(dc, L"Drop or click\ncover art", -1, &lt, DT_CENTER | DT_VCENTER | DT_WORDBREAK | DT_NOPREFIX);
        }

        const int capY = s.rcTrayLid.bottom + S(10);
        std::wstring capTxt = std::to_wstring(s.tray.draft.tracks.size()) +
                              (s.tray.draft.tracks.size() == 1 ? L" track \x00B7 " : L" tracks \x00B7 ") +
                              FormatTotalDuration(s.tray.totalSeconds);
        if (s.tray.capacityMin > 0) capTxt += L" / " + std::to_wstring(s.tray.capacityMin) + L"m";
        else capTxt += L" (Digital)";
        SelectObject(dc, g.fontBold);
        SetTextColor(dc, Ref(s.tray.capacityMin > 0 && s.tray.fillRatio > 1.0f ? pal.error : pal.text));
        RECT capRc{S(12), capY, lidAreaW - S(8), capY + S(18)};
        DrawTextW(dc, capTxt.c_str(), -1, &capRc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

        const int cby = capY + S(22), cbh = S(23);
        const int halfLid = (lidAreaW - S(24)) / 2;
        addBtn(kBtnTrayCover, {S(12), cby, S(12) + halfLid, cby + cbh}, L"Cover \x25BE");
        std::wstring modeLbl = s.tray.capacityMin == 80 ? L"80m CD" : s.tray.capacityMin == 74 ? L"74m CD" : L"Digital";
        addBtn(kBtnTrayDiscCap, {S(16) + halfLid, cby, lidAreaW - S(8), cby + cbh}, modeLbl);

        // Sleek dark-themed custom borders around our borderless native Edit boxes (NO white Win32 boxes!)
        DrawEditFrame(dc, s.editAlbum, s.rcEditAlbum);
        DrawEditFrame(dc, s.editArtist, s.rcEditArtist);
        DrawEditFrame(dc, s.editYear, s.rcEditYear);
        DrawEditFrame(dc, s.editGenre, s.rcEditGenre);
        DrawEditFrame(dc, s.editShelf, s.rcEditShelf);

        const int midX = lidAreaW + S(14);
        const int midW = std::max(S(160), W - lidAreaW - rightActW - S(26));
        const int row2Y = s.rcTray.top + S(12) + S(24) + S(6);
        addBtn(kBtnTrayShelfPick, {midX + midW - S(24), row2Y, midX + midW, row2Y + S(24)}, L"\x25BE");

        const int tlistTop = row2Y + S(30);
        const int tlistBot = s.rcTray.bottom - S(34);
        s.rcTrayList = {midX, tlistTop, midX + midW, std::max(tlistTop, tlistBot)};
        FillSolid(dc, s.rcTrayList, Ref(pal.bg));
        HGDIOBJ op = SelectObject(dc, GetStockObject(DC_PEN));
        HGDIOBJ ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
        SetDCPenColor(dc, Ref(pal.border));
        Rectangle(dc, s.rcTrayList.left, s.rcTrayList.top, s.rcTrayList.right, s.rcTrayList.bottom);
        SelectObject(dc, ob);
        SelectObject(dc, op);

        const int rowH = S(21);
        const int listH = std::max(0, (int)(s.rcTrayList.bottom - s.rcTrayList.top - 2));
        const int totH = (int)s.tray.draft.tracks.size() * rowH;
        s.trayScroll = std::clamp(s.trayScroll, 0, std::max(0, totH - listH));
        {
            int lsave = SaveDC(dc);
            IntersectClipRect(dc, s.rcTrayList.left + 1, s.rcTrayList.top + 1, s.rcTrayList.right - 1, s.rcTrayList.bottom - 1);
            if (s.tray.draft.tracks.empty()) {
                SelectObject(dc, g.font);
                SetTextColor(dc, Ref(pal.faint));
                DrawTextW(dc, L"Drag tracks from the Crate (or right-click tracks in Library \x25B8 Send to Disc Tray) to build a disc.",
                          -1, &s.rcTrayList, DT_CENTER | DT_VCENTER | DT_WORDBREAK | DT_NOPREFIX);
            } else {
                for (size_t i = 0; i < s.tray.draft.tracks.size(); ++i) {
                    TrackId id = s.tray.draft.tracks[i];
                    if (!g_lib.Contains(id)) continue;
                    int ry = s.rcTrayList.top + 1 + (int)i * rowH - s.trayScroll;
                    if (ry + rowH < s.rcTrayList.top || ry > s.rcTrayList.bottom) continue;
                    RECT rr{s.rcTrayList.left + 1, ry, s.rcTrayList.right - 1, ry + rowH};
                    bool sel = s.traySel == (int)i;
                    bool hov = s.hoverTrayRow == (int)i;
                    if (sel) FillSolid(dc, rr, Ref(pal.select));
                    else if (hov) FillSolid(dc, rr, Ref(pal.hover));
                    const Track& t = g_lib[id];
                    SelectObject(dc, g.playing == id ? g.fontBold : g.font);
                    SetTextColor(dc, Ref(g.playing == id ? pal.playing : sel ? pal.selectText : pal.text));
                    std::wstring num = (i + 1 < 10 ? L"0" : L"") + std::to_wstring(i + 1) + L". ";
                    std::wstring label = num + (t.title ? g_lib.Str(t.title) : StemOf(g_lib.Path(id)));
                    if (t.artist) label += L"  \x2014  " + g_lib.Str(t.artist);
                    RECT delRc{rr.right - S(22), rr.top + S(2), rr.right - S(3), rr.bottom - S(2)};
                    RECT tr{rr.left + S(6), rr.top, rr.right - S(66), rr.bottom};
                    DrawTextW(dc, label.c_str(), -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
                    SelectObject(dc, g.font);
                    SetTextColor(dc, Ref(sel ? pal.selectText : pal.sub));
                    std::wstring dur = FormatDuration(t.Duration());
                    RECT dr{rr.right - S(64), rr.top, delRc.left - S(4), rr.bottom};
                    DrawTextW(dc, dur.c_str(), -1, &dr, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
                    if (hov || sel) DrawPill(dc, delRc, L"\x00D7", false, false);
                    s.trayHits.push_back({i, id, rr, delRc});
                }
            }
            RestoreDC(dc, lsave);
        }

        const int sby = s.rcTray.bottom - S(28), sbh = S(22), sgap = S(4);
        int sx = midX;
        const bool hasT = !s.tray.draft.tracks.empty();
        auto addSmall = [&](int id, const std::wstring& lbl, bool dis = false) {
            int w = MeasurePillW(dc, lbl);
            if (sx + w <= midX + midW) addBtn(id, {sx, sby, sx + w, sby + sbh}, lbl, false, false, false, dis);
            sx += w + sgap;
        };
        addSmall(kBtnTrayUp, L"\x25B2", s.traySel <= 0);
        addSmall(kBtnTrayDown, L"\x25BC", s.traySel < 0 || s.traySel + 1 >= (int)s.tray.draft.tracks.size());
        addSmall(kBtnTrayOrder, L"Order \x25BE", !hasT);
        addSmall(kBtnTrayClean, L"Clean Titles", !hasT);
        addSmall(kBtnTraySplit, L"Split Artist", !hasT);
        addSmall(kBtnTrayClear, L"Clear", !hasT);

        const int rx = W - rightActW - S(10), rw = rightActW;
        int ry = s.rcTray.top + S(12);
        const bool canCommit = hasT && !s.tray.draft.title.empty();
        addBtn(kBtnTrayPut, {rx, ry, rx + rw, ry + S(32)}, L"Put on Shelf", false, true, false, !canCommit);
        ry += S(38);
        const int fbh = S(24), fgap = S(6);
        addBtn(kBtnTrayMb, {rx, ry, rx + rw, ry + fbh}, L"MusicBrainz...", false, false, false, !hasT);
        ry += fbh + fgap;
        addBtn(kBtnTrayOrganize, {rx, ry, rx + rw, ry + fbh}, L"Organize files...", false, false, false, !hasT);
        ry += fbh + fgap;
        addBtn(kBtnTrayConvert, {rx, ry, rx + rw, ry + fbh}, L"Convert...", false, false, false, !hasT);

        RestoreDC(dc, savedDc);
    }

    // 3f. Active Drag Ghost Pill
    if (s.dragActive && !s.dragLabel.empty()) {
        int gw = MeasurePillW(dc, s.dragLabel, true);
        RECT gr{s.dragPt.x + S(12), s.dragPt.y + S(12), s.dragPt.x + S(12) + gw, s.dragPt.y + S(36)};
        DrawPill(dc, gr, s.dragLabel, true, false, true, true);
    }
}

void OpenNewShelfPrompt(std::vector<TrackId> assignAfter = {}) {
    s.newShelfPrompt = true;
    s.pendingAssignAfterNewShelf = std::move(assignAfter);
    LayoutChildControls();
    if (s.editNewShelf) {
        SetWindowTextW(s.editNewShelf, L"");
        SetFocus(s.editNewShelf);
    }
    if (s.view) InvalidateRect(s.view, nullptr, FALSE);
}

void CommitNewShelfPrompt() {
    if (!s.newShelfPrompt) return;
    std::wstring name = s.editNewShelf ? WindowText(s.editNewShelf) : std::wstring();
    s.newShelfPrompt = false;
    auto pending = std::move(s.pendingAssignAfterNewShelf);
    LayoutChildControls();
    if (!name.empty()) {
        EnsureStoreLoaded();
        shelf::AddCustomShelf(s.store, name);
        s.store.groupBy = shelf::GroupBy::Custom;
        PersistStore();
        if (!pending.empty()) ShelfAssignTracksToShelf(pending, name);
        else ShowMessage(L"Created shelf \"" + name + L"\".");
        RebuildData(true);
    }
    if (s.view) {
        SetFocus(s.view);
        InvalidateRect(s.view, nullptr, FALSE);
    }
}

void CancelNewShelfPrompt() {
    s.newShelfPrompt = false;
    s.pendingAssignAfterNewShelf.clear();
    LayoutChildControls();
    if (s.view) {
        SetFocus(s.view);
        InvalidateRect(s.view, nullptr, FALSE);
    }
}

void CommitDiscTrayToShelf() {
    ReadTrayEditsIntoDraft();
    if (s.tray.draft.tracks.empty()) return;
    if (s.tray.draft.title.empty()) {
        ShowMessage(L"Enter an Album title in the Disc Tray before putting it on the shelf.");
        if (s.editAlbum) SetFocus(s.editAlbum);
        return;
    }
    if (s.tray.draft.artist.empty()) s.tray.draft.artist = L"Various Artists";
    if (!s.tray.shelfName.empty()) {
        EnsureStoreLoaded();
        if (shelf::AddCustomShelf(s.store, s.tray.shelfName)) PersistStore();
    }
    auto edits = shelf::BuildDiscTrayEdits(g_lib, s.tray);
    const std::wstring title = s.tray.draft.title;
    const std::wstring shelfName = s.tray.shelfName;
    const size_t nTracks = s.tray.draft.tracks.size();
    if (edits.empty()) {
        ShowMessage(L"\"" + title + L"\" is already up to date on the shelf.");
        return;
    }
    if (!SubmitTagWrites(edits, true, true)) return;
    s.discSpinVel = 0.28f;
    StartAnimTimer();
    std::wstring msg = L"Put \"" + title + L"\" on " + (shelfName.empty() ? L"the shelf" : L"shelf \"" + shelfName + L"\"") +
                       L" (" + std::to_wstring(nTracks) + L" tracks). Ctrl+Z undoes.";
    ShowMessage(msg);
    shelf::ClearDiscTray(s.tray);
    s.trayCoverPreview = {};
    SyncTrayEditsFromDraft();
    RebuildData(true);
    if (s.tab) InvalidateRect(s.tab, nullptr, FALSE);
    if (s.view) InvalidateRect(s.view, nullptr, FALSE);
}

void ShowShelfPickerPopup(POINT screenPt, const std::vector<TrackId>& ids, bool forTrayEdit) {
    EnsureStoreLoaded();
    const auto shelves = shelf::AllCustomShelves(g_lib, s.store);
    HMENU m = CreatePopupMenu();
    for (int i = 0; i < (int)shelves.size(); ++i)
        AppendMenuW(m, MF_STRING, 100 + i, shelves[i].c_str());
    if (!shelves.empty()) AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, 1, L"+ New shelf...");
    AppendMenuW(m, MF_STRING, 2, L"Remove from shelf (Unshelve)");
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, screenPt.x, screenPt.y, 0, s.view, nullptr);
    DestroyMenu(m);
    if (cmd == 1) {
        OpenNewShelfPrompt(forTrayEdit ? std::vector<TrackId>{} : ids);
    } else if (cmd == 2) {
        if (forTrayEdit) {
            s.tray.shelfName.clear();
            SyncTrayEditsFromDraft();
        } else {
            ShelfAssignTracksToShelf(ids, L"");
        }
    } else if (cmd >= 100 && cmd < 100 + (int)shelves.size()) {
        if (forTrayEdit) {
            s.tray.shelfName = shelves[cmd - 100];
            SyncTrayEditsFromDraft();
        } else {
            ShelfAssignTracksToShelf(ids, shelves[cmd - 100]);
        }
    }
}

void PickCoverForTray(POINT screenPt) {
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, 1, L"Choose &image file...");
    AppendMenuW(m, MF_STRING | (ClipboardMayHoldCover() ? MF_ENABLED : MF_GRAYED), 2, L"&Paste from clipboard");
    AppendMenuW(m, MF_STRING | (s.tray.draft.tracks.empty() ? MF_GRAYED : MF_ENABLED), 3, L"&Search online...");
    if (!s.trayCoverPreview.Empty() || (s.tray.draft.cover && !s.tray.draft.cover->empty())) {
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(m, MF_STRING, 4, L"&Remove cover");
    }
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, screenPt.x, screenPt.y, 0, s.view, nullptr);
    DestroyMenu(m);
    if (cmd == 1) {
        wchar_t path[MAX_PATH] = {};
        OPENFILENAMEW ofn{sizeof(ofn)};
        ofn.hwndOwner = g.hwnd;
        ofn.lpstrFilter = L"Images (*.jpg;*.jpeg;*.png;*.webp;*.bmp)\0*.jpg;*.jpeg;*.png;*.webp;*.bmp\0All files\0*.*\0";
        ofn.lpstrFile = path;
        ofn.nMaxFile = MAX_PATH;
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
        if (GetOpenFileNameW(&ofn)) {
            std::string bytes;
            if (ReadFileBytes(path, bytes) && !bytes.empty()) {
                s.tray.draft.cover = std::move(bytes);
                DecodeTrayCoverPreview();
                InvalidateRect(s.view, nullptr, FALSE);
            }
        }
    } else if (cmd == 2) {
        if (OpenClipboard(g.hwnd)) {
            if (HANDLE hd = GetClipboardData(CF_HDROP)) {
                wchar_t file[MAX_PATH] = {};
                if (DragQueryFileW((HDROP)hd, 0, file, MAX_PATH) && IsCoverImageFile(file)) {
                    std::string bytes;
                    if (ReadFileBytes(file, bytes) && !bytes.empty()) {
                        s.tray.draft.cover = std::move(bytes);
                        DecodeTrayCoverPreview();
                    }
                }
            } else if (HBITMAP bmp = (HBITMAP)GetClipboardData(CF_BITMAP)) {
                BITMAP bm{};
                if (GetObjectW(bmp, sizeof(bm), &bm) && bm.bmWidth > 0 && bm.bmHeight > 0) {
                    ArtImage img;
                    img.width = bm.bmWidth;
                    img.height = bm.bmHeight;
                    img.pixels.resize((size_t)img.width * img.height);
                    BITMAPINFO bi{};
                    bi.bmiHeader = {sizeof(bi.bmiHeader), img.width, -img.height, 1, 32, BI_RGB};
                    HDC dc = GetDC(nullptr);
                    if (GetDIBits(dc, bmp, 0, img.height, img.pixels.data(), &bi, DIB_RGB_COLORS)) {
                        std::string jpg = JpegBytes(img);
                        if (!jpg.empty()) {
                            s.tray.draft.cover = std::move(jpg);
                            DecodeTrayCoverPreview();
                        }
                    }
                    ReleaseDC(nullptr, dc);
                }
            }
            CloseClipboard();
            InvalidateRect(s.view, nullptr, FALSE);
        }
    } else if (cmd == 3 && !s.tray.draft.tracks.empty()) {
        ShowCoverSearch(s.tray.draft.tracks, [](const std::string& bytes) {
            s.tray.draft.cover = bytes;
            DecodeTrayCoverPreview();
            if (s.view) InvalidateRect(s.view, nullptr, FALSE);
        });
    } else if (cmd == 4) {
        s.tray.draft.cover = std::string();
        s.trayCoverPreview = {};
        InvalidateRect(s.view, nullptr, FALSE);
    }
}

void ShowCaseContextMenu(const shelf::ShelfDisc& disc, POINT screenPt) {
    EnsureStoreLoaded();
    const auto shelves = shelf::AllCustomShelves(g_lib, s.store);
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, 1, L"&Play album");
    AppendMenuW(m, MF_STRING, 2, L"&Open in Disc Tray");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    HMENU sh = CreatePopupMenu();
    for (int i = 0; i < (int)shelves.size(); ++i) {
        bool cur = textcase::SearchFold(shelves[i]) == textcase::SearchFold(disc.shelfName);
        AppendMenuW(sh, MF_STRING | (cur ? MF_CHECKED : 0), 200 + i, shelves[i].c_str());
    }
    if (!shelves.empty()) AppendMenuW(sh, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(sh, MF_STRING, 3, L"+ New shelf...");
    AppendMenuW(sh, MF_STRING | (disc.shelfName.empty() ? MF_GRAYED : MF_ENABLED), 4, L"Remove from shelf");
    AppendMenuW(m, MF_POPUP, (UINT_PTR)sh, L"Assign to &shelf");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, 5, L"Edit &tags...");
    AppendMenuW(m, MF_STRING, 6, L"Tag from MusicBrain&z...");
    AppendMenuW(m, MF_STRING, 7, L"&Clean track titles");
    AppendMenuW(m, MF_STRING, 8, L"Choose &cover image...");
    AppendMenuW(m, MF_STRING, 9, L"Search cover &online...");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, 10, L"&Organize files...");
    AppendMenuW(m, MF_STRING, 11, L"Con&vert...");
    AppendMenuW(m, MF_STRING, 12, L"Show in &Library");

    std::vector<TrackId> tracks = disc.tracks;
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, screenPt.x, screenPt.y, 0, s.view, nullptr);
    DestroyMenu(m);
    if (tracks.empty()) return;
    if (cmd == 1) PlayList(tracks, 0);
    else if (cmd == 2) {
        if (const auto* d = FindDiscByKey(disc.key)) {
            shelf::LoadDiscIntoTray(g_lib, s.tray, *d);
            s.store.showTray = true;
            PersistStore();
            DecodeTrayCoverPreview();
            SyncTrayEditsFromDraft();
            LayoutChildControls();
            InvalidateRect(s.view, nullptr, FALSE);
        }
    } else if (cmd == 3) OpenNewShelfPrompt(tracks);
    else if (cmd == 4) ShelfAssignTracksToShelf(tracks, L"");
    else if (cmd == 5) ShowTagEditor(tracks);
    else if (cmd == 6) ShowAlbumTagger(tracks);
    else if (cmd == 7) {
        auto edits = shelf::PlanCleanTitles(g_lib, tracks);
        if (edits.empty()) ShowMessage(L"Titles on this disc are already clean.");
        else if (SubmitTagWrites(edits, true, true)) ShowMessage(L"Cleaned " + std::to_wstring(edits.size()) + L" track titles.");
    } else if (cmd == 8) ChooseCoverFile(tracks);
    else if (cmd == 9) ShowCoverSearch(tracks);
    else if (cmd == 10) ShowOrganize(tracks);
    else if (cmd == 11) ShowConvert(tracks);
    else if (cmd == 12) {
        LeaveShelf();
        ActivatePlaylist(0);
        if (g.search) SetWindowTextW(g.search, (L"album:\"" + disc.title + L"\"").c_str());
    } else if (cmd >= 200 && cmd < 200 + (int)shelves.size()) {
        ShelfAssignTracksToShelf(tracks, shelves[cmd - 200]);
    }
}

void ShowShelfHeaderMenu(int rowIdx, POINT screenPt) {
    if (rowIdx < 0 || rowIdx >= (int)s.bookcase.rows.size()) return;
    const auto& row = s.bookcase.rows[rowIdx];
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING | (row.discs.empty() ? MF_GRAYED : MF_ENABLED), 1, L"&Play entire shelf");
    if (row.isCustom) {
        AppendMenuW(m, MF_STRING, 2, L"&Filter this shelf in Library");
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(m, MF_STRING, 3, L"&Remove custom shelf");
    }
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, screenPt.x, screenPt.y, 0, s.view, nullptr);
    DestroyMenu(m);
    if (cmd == 1) {
        std::vector<TrackId> all;
        for (const auto& d : row.discs) all.insert(all.end(), d.tracks.begin(), d.tracks.end());
        if (!all.empty()) PlayList(all, 0);
    } else if (cmd == 2 && row.isCustom) {
        std::wstring name = row.name;
        LeaveShelf();
        ActivatePlaylist(0);
        if (g.search) {
            std::wstring q = name.find(L' ') != std::wstring::npos ? (L"shelf:\"" + name + L"\"") : (L"shelf:" + name);
            SetWindowTextW(g.search, q.c_str());
        }
    } else if (cmd == 3 && row.isCustom) {
        std::wstring name = row.name;
        shelf::RemoveCustomShelf(s.store, name);
        PersistStore();
        std::vector<TrackId> all;
        for (const auto& d : row.discs) all.insert(all.end(), d.tracks.begin(), d.tracks.end());
        if (!all.empty()) ShelfAssignTracksToShelf(all, L"");
        RebuildData(true);
        InvalidateRect(s.view, nullptr, FALSE);
    }
}

void StepShowcase(int delta) {
    auto flat = FlatDiscs();
    if (flat.empty()) return;
    s.showcaseTarget = std::clamp(s.showcaseTarget + delta, 0, (int)flat.size() - 1);
    s.selectedKey = flat[s.showcaseTarget]->key;
    s.discSpinVel = 0.14f;
    StartAnimTimer();
    InvalidateRect(s.view, nullptr, FALSE);
}

void RunButtonClick(int id, POINT screenPt) {
    if (id == kBtnStyleCases || id == kBtnStyleSpines || id == kBtnStyleShowcase) {
        s.store.style = id == kBtnStyleCases    ? shelf::VisualStyle::Cases3D
                      : id == kBtnStyleSpines   ? shelf::VisualStyle::Spines3D
                                                : shelf::VisualStyle::Showcase3D;
        if (s.store.style == shelf::VisualStyle::Showcase3D) {
            auto flat = FlatDiscs();
            for (int i = 0; i < (int)flat.size(); ++i)
                if (flat[i]->key == s.selectedKey) { s.showcaseTarget = i; s.showcasePos = (float)i; break; }
        }
        PersistStore();
        InvalidateRect(s.view, nullptr, FALSE);
        return;
    }
    if (id >= kBtnGroup0 && id < kBtnGroup0 + (int)shelf::GroupBy::Count) {
        s.store.groupBy = (shelf::GroupBy)(id - kBtnGroup0);
        s.shelfScroll = s.shelfScrollTarget = 0;
        s.shelfScrollF = 0.0f;
        PersistStore();
        RebuildData(true);
        InvalidateRect(s.view, nullptr, FALSE);
        return;
    }
    if (id >= kBtnBucket0 && id < kBtnBucket0 + (int)shelf::CrateBucket::Count) {
        s.bucket = (shelf::CrateBucket)(id - kBtnBucket0);
        s.crateScroll = 0;
        s.crateSel.clear();
        RebuildData(true);
        InvalidateRect(s.view, nullptr, FALSE);
        return;
    }

    auto crateTargets = [&]() -> std::vector<TrackId> {
        if (!s.crateSel.empty()) {
            std::vector<TrackId> out;
            for (TrackId t : s.crateIds) if (s.crateSel.count(t)) out.push_back(t);
            return out;
        }
        return s.crateIds;
    };

    switch (id) {
        case kBtnNewShelf: OpenNewShelfPrompt(); break;
        case kBtnNewShelfOk: CommitNewShelfPrompt(); break;
        case kBtnNewShelfCancel: CancelNewShelfPrompt(); break;
        case kBtnToggleCrate:
            s.store.showCrate = !s.store.showCrate;
            PersistStore();
            LayoutChildControls();
            InvalidateRect(s.view, nullptr, FALSE);
            break;
        case kBtnToggleTray:
            s.store.showTray = !s.store.showTray;
            PersistStore();
            LayoutChildControls();
            InvalidateRect(s.view, nullptr, FALSE);
            break;
        case kBtnUndo:
            UndoLastTagEdit();
            RebuildData(true);
            InvalidateRect(s.view, nullptr, FALSE);
            break;
        case kBtnTools: {
            HMENU m = CreatePopupMenu();
            AppendMenuW(m, MF_STRING, 1, L"&Lint my library...");
            AppendMenuW(m, MF_STRING, 2, L"Find &duplicates...");
            AppendMenuW(m, MF_STRING, 3, L"Fetch missing &covers...");
            AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(m, MF_STRING, 4, L"Rip C&D...");
            AppendMenuW(m, MF_STRING, 5, L"&Organize files...");
            AppendMenuW(m, MF_STRING, 6, L"Con&vert...");
            int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, screenPt.x, screenPt.y, 0, s.view, nullptr);
            DestroyMenu(m);
            if (cmd == 1) ShowLint();
            else if (cmd == 2) ShowDuplicates();
            else if (cmd == 3) FetchMissingCovers();
            else if (cmd == 4) ShowRipCd();
            else if (cmd == 5) ShowOrganize(crateTargets());
            else if (cmd == 6) ShowConvert(crateTargets());
            break;
        }
        case kBtnExit: ActivatePlaylist(g.active); break;
        case kBtnShowPrev: StepShowcase(-1); break;
        case kBtnShowNext: StepShowcase(+1); break;
        case kBtnShowPlay: {
            auto flat = FlatDiscs();
            int i = std::clamp(s.showcaseTarget, 0, std::max(0, (int)flat.size() - 1));
            if (i < (int)flat.size() && !flat[i]->tracks.empty()) PlayList(flat[i]->tracks, 0);
            break;
        }
        case kBtnShowTray: {
            auto flat = FlatDiscs();
            int i = std::clamp(s.showcaseTarget, 0, std::max(0, (int)flat.size() - 1));
            if (i < (int)flat.size()) {
                shelf::LoadDiscIntoTray(g_lib, s.tray, *flat[i]);
                s.store.showTray = true;
                PersistStore();
                DecodeTrayCoverPreview();
                SyncTrayEditsFromDraft();
                LayoutChildControls();
                InvalidateRect(s.view, nullptr, FALSE);
            }
            break;
        }
        case kBtnCrateAdd: {
            auto ids = crateTargets();
            if (!ids.empty()) ShelfSendToDiscTray(ids, false);
            break;
        }
        case kBtnCrateSimilar: {
            if (s.crateIds.empty()) break;
            TrackId seed = !s.crateSel.empty() ? *s.crateSel.begin() : s.crateIds.front();
            auto sim = shelf::FindSimilarCrateTracks(g_lib, seed, s.crateIds);
            s.crateSel.clear();
            for (TrackId t : sim) s.crateSel.insert(t);
            ShowMessage(L"Selected " + std::to_wstring(sim.size()) + L" similar tracks in the Crate.");
            InvalidateRect(s.view, nullptr, FALSE);
            break;
        }
        case kBtnCrateClean: {
            auto edits = shelf::PlanCleanTitles(g_lib, crateTargets());
            if (edits.empty()) ShowMessage(L"No junk suffixes found in these titles.");
            else if (SubmitTagWrites(edits, true, true)) ShowMessage(L"Cleaned " + std::to_wstring(edits.size()) + L" track titles.");
            break;
        }
        case kBtnCrateSplit: {
            auto edits = shelf::PlanSmartSplit(g_lib, crateTargets());
            if (edits.empty()) ShowMessage(L"No 'Artist - Title' or 'Track - Title' patterns matched.");
            else if (SubmitTagWrites(edits, true, true)) ShowMessage(L"Split tags for " + std::to_wstring(edits.size()) + L" tracks.");
            break;
        }
        case kBtnInspClose:
            s.showInspector = false;
            LayoutChildControls();
            InvalidateRect(s.view, nullptr, FALSE);
            break;
        case kBtnInspPlay:
            if (const auto* d = FindDiscByKey(s.selectedKey); d && !d->tracks.empty()) PlayList(d->tracks, 0);
            break;
        case kBtnInspToTray:
            if (const auto* d = FindDiscByKey(s.selectedKey)) {
                shelf::LoadDiscIntoTray(g_lib, s.tray, *d);
                s.store.showTray = true;
                PersistStore();
                DecodeTrayCoverPreview();
                SyncTrayEditsFromDraft();
                LayoutChildControls();
                InvalidateRect(s.view, nullptr, FALSE);
            }
            break;
        case kBtnInspTags:
            if (const auto* d = FindDiscByKey(s.selectedKey)) ShowTagEditor(d->tracks);
            break;
        case kBtnInspMb:
            if (const auto* d = FindDiscByKey(s.selectedKey)) ShowAlbumTagger(d->tracks);
            break;
        case kBtnInspCover:
            if (const auto* d = FindDiscByKey(s.selectedKey)) ShowCoverMenuForTrack(d->coverTrack, screenPt);
            break;
        case kBtnInspShelf:
            if (const auto* d = FindDiscByKey(s.selectedKey)) ShowShelfPickerPopup(screenPt, d->tracks, false);
            break;
        case kBtnInspClean:
            if (const auto* d = FindDiscByKey(s.selectedKey)) {
                auto edits = shelf::PlanCleanTitles(g_lib, d->tracks);
                if (edits.empty()) ShowMessage(L"Titles on this disc are already clean.");
                else if (SubmitTagWrites(edits, true, true)) ShowMessage(L"Cleaned " + std::to_wstring(edits.size()) + L" track titles.");
            }
            break;
        case kBtnInspOrganize:
            if (const auto* d = FindDiscByKey(s.selectedKey)) ShowOrganize(d->tracks);
            break;
        case kBtnInspConvert:
            if (const auto* d = FindDiscByKey(s.selectedKey)) ShowConvert(d->tracks);
            break;
        case kBtnInspShowLib:
            if (const auto* d = FindDiscByKey(s.selectedKey)) {
                std::wstring title = d->title;
                LeaveShelf();
                ActivatePlaylist(0);
                if (g.search) SetWindowTextW(g.search, (L"album:\"" + title + L"\"").c_str());
            }
            break;
        case kBtnTrayPut: CommitDiscTrayToShelf(); break;
        case kBtnTrayUp:
            if (s.traySel > 0 && s.traySel < (int)s.tray.draft.tracks.size()) {
                auto moved = MoveAlbumTracks(s.tray.draft, {(size_t)s.traySel}, -1);
                if (!moved.empty()) s.traySel = (int)moved.front();
                InvalidateRect(s.view, nullptr, FALSE);
            }
            break;
        case kBtnTrayDown:
            if (s.traySel >= 0 && s.traySel + 1 < (int)s.tray.draft.tracks.size()) {
                auto moved = MoveAlbumTracks(s.tray.draft, {(size_t)s.traySel}, +1);
                if (!moved.empty()) s.traySel = (int)moved.front();
                InvalidateRect(s.view, nullptr, FALSE);
            }
            break;
        case kBtnTrayOrder: {
            HMENU m = CreatePopupMenu();
            AppendMenuW(m, MF_STRING, 1, L"By &track number");
            AppendMenuW(m, MF_STRING, 2, L"By &title");
            AppendMenuW(m, MF_STRING, 3, L"By &file name");
            AppendMenuW(m, MF_STRING, 4, L"&Reverse order");
            int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, screenPt.x, screenPt.y, 0, s.view, nullptr);
            DestroyMenu(m);
            if (cmd >= 1 && cmd <= 4) {
                OrderAlbum(g_lib, s.tray.draft, (AlbumOrder)(cmd - 1));
                InvalidateRect(s.view, nullptr, FALSE);
            }
            break;
        }
        case kBtnTrayClear:
            shelf::ClearDiscTray(s.tray);
            s.trayCoverPreview = {};
            s.traySel = -1;
            SyncTrayEditsFromDraft();
            if (s.tab) InvalidateRect(s.tab, nullptr, FALSE);
            InvalidateRect(s.view, nullptr, FALSE);
            break;
        case kBtnTrayClean: {
            auto edits = shelf::PlanCleanTitles(g_lib, s.tray.draft.tracks);
            if (edits.empty()) ShowMessage(L"Disc Tray track titles are already clean.");
            else if (SubmitTagWrites(edits, true, true)) ShowMessage(L"Cleaned " + std::to_wstring(edits.size()) + L" track titles.");
            break;
        }
        case kBtnTraySplit: {
            auto edits = shelf::PlanSmartSplit(g_lib, s.tray.draft.tracks);
            if (edits.empty()) ShowMessage(L"No 'Artist - Title' patterns matched in the Disc Tray.");
            else if (SubmitTagWrites(edits, true, true)) ShowMessage(L"Split tags for " + std::to_wstring(edits.size()) + L" tracks.");
            break;
        }
        case kBtnTrayShelfPick: ShowShelfPickerPopup(screenPt, {}, true); break;
        case kBtnTrayCover: PickCoverForTray(screenPt); break;
        case kBtnTrayDiscCap:
            s.tray.capacityMin = s.tray.capacityMin == 80 ? 74 : s.tray.capacityMin == 74 ? 0 : 80;
            shelf::SyncDiscTrayMetrics(g_lib, s.tray);
            PersistStore();
            s.discSpinVel = 0.16f;
            StartAnimTimer();
            InvalidateRect(s.view, nullptr, FALSE);
            break;
        case kBtnTrayOrganize: ShowOrganize(s.tray.draft.tracks); break;
        case kBtnTrayConvert: ShowConvert(s.tray.draft.tracks); break;
        case kBtnTrayMb: ShowAlbumTagger(s.tray.draft.tracks); break;
    }
}

void CompleteDrop(POINT pt) {
    if (!s.dragActive) return;
    const auto kind = s.dragKind;
    auto tracks = std::move(s.dragTracks);
    std::wstring caseKey = std::move(s.dragCaseKey);
    const bool onTray = s.dropOnTray;
    const std::wstring targetCaseKey = s.dropCaseKey;
    const int targetRow = s.dropShelfRow;

    s.dragKind = ShelfState::DragKind::None;
    s.dragActive = false;
    s.dropOnTray = false;
    s.dropCaseKey.clear();
    s.dropShelfRow = -1;

    if (tracks.empty()) return;

    if (onTray) {
        ShelfSendToDiscTray(tracks, false);
        return;
    }
    if (!targetCaseKey.empty() && targetCaseKey != caseKey) {
        if (const auto* target = FindDiscByKey(targetCaseKey)) {
            if (kind == ShelfState::DragKind::ShelfCase) {
                POINT sp = pt;
                ClientToScreen(s.view, &sp);
                HMENU m = CreatePopupMenu();
                AppendMenuW(m, MF_STRING, 1, (L"Merge tracks into \"" + target->title + L"\"").c_str());
                AppendMenuW(m, MF_STRING, 2, L"Open both in Disc Tray");
                int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, sp.x, sp.y, 0, s.view, nullptr);
                DestroyMenu(m);
                if (cmd == 1) {
                    auto edits = shelf::BuildMergeIntoDiscEdits(g_lib, tracks, *target);
                    if (!edits.empty() && SubmitTagWrites(edits, true, true))
                        ShowMessage(L"Merged " + std::to_wstring(edits.size()) + L" tracks into \"" + target->title + L"\".");
                } else if (cmd == 2) {
                    std::vector<TrackId> combined = target->tracks;
                    combined.insert(combined.end(), tracks.begin(), tracks.end());
                    ShelfSendToDiscTray(combined, false);
                }
            } else {
                auto edits = shelf::BuildMergeIntoDiscEdits(g_lib, tracks, *target);
                if (!edits.empty() && SubmitTagWrites(edits, true, true))
                    ShowMessage(L"Added " + std::to_wstring(edits.size()) + L" tracks into \"" + target->title + L"\".");
            }
            RebuildData(true);
            InvalidateRect(s.view, nullptr, FALSE);
            return;
        }
    }
    if (targetRow >= 0 && targetRow < (int)s.bookcase.rows.size()) {
        const auto& row = s.bookcase.rows[targetRow];
        auto edits = shelf::BuildDropOnShelfEdits(g_lib, tracks, s.store.groupBy, row.targetTag);
        if (!edits.empty() && SubmitTagWrites(edits, true, true)) {
            ShowMessage(L"Moved " + std::to_wstring(edits.size()) + L" tracks to \"" + row.name + L"\". Ctrl+Z undoes.");
            RebuildData(true);
            InvalidateRect(s.view, nullptr, FALSE);
        }
    }
}

void StepAnimations() {
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    float dt = 0.016f;
    if (s.animQpcFreq.QuadPart > 0 && s.animLastQpc.QuadPart > 0) {
        dt = (float)((double)(now.QuadPart - s.animLastQpc.QuadPart) / (double)s.animQpcFreq.QuadPart);
        dt = std::clamp(dt, 0.001f, 0.050f);
    }
    s.animLastQpc = now;

    auto damp = [dt](float speed) -> float { return 1.0f - std::exp(-speed * dt); };

    bool moving = false;
    bool spinMoved = false;
    if (s.discSpinVel > 0.002f) {
        s.discSpin += s.discSpinVel * (dt * 60.0f);
        s.discSpinVel *= std::pow(0.92f, dt * 60.0f);
        moving = true;
        spinMoved = true;
    } else {
        s.discSpinVel = 0.0f;
    }

    // Smooth Showcase Cover Flow glide
    if (s.store.style == shelf::VisualStyle::Showcase3D) {
        float diff = (float)s.showcaseTarget - s.showcasePos;
        if (std::fabs(diff) > 0.003f) {
            s.showcasePos += diff * damp(12.5f);
            moving = true;
        } else {
            s.showcasePos = (float)s.showcaseTarget;
        }
    } else {
        // Silky smooth bookcase scroll
        float sdiff = (float)s.shelfScrollTarget - s.shelfScrollF;
        if (std::fabs(sdiff) > 0.4f) {
            s.shelfScrollF += sdiff * damp(16.0f);
            s.shelfScroll = (int)std::lround(s.shelfScrollF);
            moving = true;
        } else if (s.shelfScroll != s.shelfScrollTarget) {
            s.shelfScrollF = (float)s.shelfScrollTarget;
            s.shelfScroll = s.shelfScrollTarget;
            moving = true;
        }
    }

    // Smooth damped 3D hover tilt (zero mouse-polling jitter!)
    float txTarget = s.hoveredKey.empty() ? 0.5f : s.hoverRelX;
    float tyTarget = s.hoveredKey.empty() ? 0.5f : s.hoverRelY;
    float tiltK = damp(15.0f);
    if (std::fabs(txTarget - s.hoverTiltX) > 0.003f || std::fabs(tyTarget - s.hoverTiltY) > 0.003f) {
        s.hoverTiltX += (txTarget - s.hoverTiltX) * tiltK;
        s.hoverTiltY += (tyTarget - s.hoverTiltY) * tiltK;
        moving = true;
    } else {
        s.hoverTiltX = txTarget;
        s.hoverTiltY = tyTarget;
    }

    const float pullK = damp(14.0f);
    const float peekK = damp(12.0f);
    for (const auto& r : s.bookcase.rows) {
        for (const auto& d : r.discs) {
            float wantPull = (d.key == s.hoveredKey || d.key == s.selectedKey) ? 1.0f : 0.0f;
            float wantPeek = (d.key == s.selectedKey) ? 1.0f : 0.0f;
            auto it = s.anims.find(d.key);
            if (it == s.anims.end() && wantPull == 0.0f && wantPeek == 0.0f) continue;
            AnimVal& a = s.anims[d.key];
            a.pull += (wantPull - a.pull) * pullK;
            a.peek += (wantPeek - a.peek) * peekK;
            if (std::fabs(wantPull - a.pull) < 0.006f) a.pull = wantPull;
            else moving = true;
            if (std::fabs(wantPeek - a.peek) < 0.006f) a.peek = wantPeek;
            else moving = true;
        }
    }

    if (s.view) {
        // Dirty-rect invalidation: repaint ONLY the 3D stage (and tray/inspector if spinning)!
        if (!IsRectEmpty(&s.rcShelf)) InvalidateRect(s.view, &s.rcShelf, FALSE);
        if (spinMoved) {
            if (s.store.showTray && !IsRectEmpty(&s.rcTray)) InvalidateRect(s.view, &s.rcTray, FALSE);
            if (s.showInspector && !IsRectEmpty(&s.rcInspector)) InvalidateRect(s.view, &s.rcInspector, FALSE);
        }
    }
    if (!moving) StopAnimTimer();
}

LRESULT CALLBACK ShelfTabSubclass(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
    if (msg == WM_MBUTTONUP && s.open) {
        ActivatePlaylist(g.active);
        return 0;
    }
    if (msg == WM_NCDESTROY) RemoveWindowSubclass(h, ShelfTabSubclass, 0);
    return DefSubclassProc(h, msg, wp, lp);
}

LRESULT CALLBACK EditEnterSubclass(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
    if (msg == WM_SETFOCUS || msg == WM_KILLFOCUS) {
        if (s.view) InvalidateRect(s.view, nullptr, FALSE);
    }
    if (msg == WM_KEYDOWN) {
        if (wp == VK_RETURN) {
            if (h == s.editNewShelf) { CommitNewShelfPrompt(); return 0; }
            CommitDiscTrayToShelf();
            return 0;
        }
        if (wp == VK_ESCAPE && h == s.editNewShelf) {
            CancelNewShelfPrompt();
            return 0;
        }
    }
    if (msg == WM_NCDESTROY) RemoveWindowSubclass(h, EditEnterSubclass, 0);
    return DefSubclassProc(h, msg, wp, lp);
}

LRESULT CALLBACK ShelfProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE: {
            // Borderless native edits (no white WS_EX_CLIENTEDGE box!) framed cleanly in DrawStudio.
            auto mkEdit = [&](int id, const wchar_t* cue) {
                HWND e = CreateWindowExW(0, WC_EDITW, L"", WS_CHILD | ES_AUTOHSCROLL | WS_TABSTOP,
                                         0, 0, 0, 0, h, (HMENU)(INT_PTR)id, g.inst, nullptr);
                SendMessageW(e, WM_SETFONT, (WPARAM)g.font, FALSE);
                SendMessageW(e, EM_SETCUEBANNER, TRUE, (LPARAM)cue);
                SetWindowSubclass(e, EditEnterSubclass, 0, 0);
                return e;
            };
            s.editAlbum = mkEdit(kEditAlbum, L"Album title");
            s.editArtist = mkEdit(kEditArtist, L"Album artist");
            s.editYear = mkEdit(kEditYear, L"Year");
            s.editGenre = mkEdit(kEditGenre, L"Genre");
            s.editShelf = mkEdit(kEditShelf, L"Shelf (optional)");
            s.editNewShelf = mkEdit(kEditNewShelf, L"New shelf name...");
            CreateSpineFont();
            return 0;
        }
        case WM_SIZE:
            LayoutChildControls();
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        case WM_ERASEBKGND: return 1;
        case WM_PAINT:
            DoubleBufferedPaint(h, DrawStudio);
            return 0;
        case WM_CTLCOLOREDIT:
            return FieldControlColor((HDC)wp);
        case WM_COMMAND:
            if (HIWORD(wp) == EN_CHANGE && !s.syncingEdits) {
                int id = LOWORD(wp);
                if (id >= kEditAlbum && id <= kEditShelf) {
                    ReadTrayEditsIntoDraft();
                    InvalidateRect(h, &s.rcTray, FALSE);
                }
            }
            return 0;
        case WM_TIMER:
            if (wp == kShelfAnimTimer) { StepAnimations(); return 0; }
            break;
        case WM_MOUSEWHEEL: {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ScreenToClient(h, &pt);
            int steps = GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA;
            int delta = -steps * S(64);
            if (s.store.showCrate && PtInRect(&s.rcCrateList, pt)) {
                s.crateScroll += delta;
                InvalidateRect(h, &s.rcCrate, FALSE);
            } else if (s.showInspector && PtInRect(&s.rcInspList, pt)) {
                s.inspScroll += delta;
                InvalidateRect(h, &s.rcInspector, FALSE);
            } else if (s.store.showTray && PtInRect(&s.rcTrayList, pt)) {
                s.trayScroll += delta;
                InvalidateRect(h, &s.rcTray, FALSE);
            } else if (s.store.style == shelf::VisualStyle::Showcase3D) {
                StepShowcase(steps > 0 ? -1 : +1);
            } else {
                const int shelfH = s.rcShelf.bottom - s.rcShelf.top;
                const int maxSc = std::max(0, s.shelfContentH - shelfH);
                s.shelfScrollTarget = std::clamp(s.shelfScrollTarget + delta, 0, maxSc);
                StartAnimTimer();
            }
            return 0;
        }
        case WM_MOUSEMOVE: {
            if (!s.mouseTracked) {
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, h, 0};
                s.mouseTracked = TrackMouseEvent(&tme) != 0;
            }
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            if (s.dragKind != ShelfState::DragKind::None) {
                s.dragPt = pt;
                if (!s.dragActive && (std::abs(pt.x - s.dragStart.x) > S(6) || std::abs(pt.y - s.dragStart.y) > S(6))) {
                    s.dragActive = true;
                    SetCapture(h);
                }
                if (s.dragActive) {
                    s.dropOnTray = s.store.showTray && PtInRect(&s.rcTray, pt);
                    s.dropCaseKey.clear();
                    s.dropShelfRow = -1;
                    if (!s.dropOnTray && PtInRect(&s.rcShelf, pt)) {
                        for (const auto& ch : s.caseHits)
                            if (PtInRect(&ch.caseRc, pt)) { s.dropCaseKey = ch.key; break; }
                        if (s.dropCaseKey.empty()) {
                            for (const auto& sh : s.shelfHits)
                                if (PtInRect(&sh.rc, pt)) { s.dropShelfRow = sh.rowIdx; break; }
                        }
                    }
                    InvalidateRect(h, nullptr, FALSE);
                    return 0;
                }
            }

            int nextBtn = 0, nextCrate = -1, nextTray = -1, nextInsp = -1;
            std::wstring nextCase;
            float nextRelX = 0.5f, nextRelY = 0.5f;
            for (const auto& b : s.buttons)
                if (!b.disabled && PtInRect(&b.rc, pt)) { nextBtn = b.id; break; }
            if (!nextBtn && s.store.showTray && PtInRect(&s.rcTrayLid, pt)) nextBtn = kBtnTrayCover;
            if (!nextBtn && PtInRect(&s.rcShelf, pt)) {
                // Reverse iterate so frontmost case in Showcase wins!
                for (int i = (int)s.caseHits.size() - 1; i >= 0; --i) {
                    const auto& ch = s.caseHits[i];
                    if (PtInRect(&ch.rc, pt)) {
                        nextCase = ch.key;
                        nextRelX = std::clamp((float)(pt.x - ch.caseRc.left) / std::max(1.0f, (float)(ch.caseRc.right - ch.caseRc.left)), 0.0f, 1.0f);
                        nextRelY = std::clamp((float)(pt.y - ch.caseRc.top) / std::max(1.0f, (float)(ch.caseRc.bottom - ch.caseRc.top)), 0.0f, 1.0f);
                        break;
                    }
                }
            }
            if (s.store.showCrate && PtInRect(&s.rcCrateList, pt)) {
                for (const auto& cr : s.crateHits)
                    if (PtInRect(&cr.rc, pt)) { nextCrate = (int)cr.idx; break; }
            }
            if (s.store.showTray && PtInRect(&s.rcTrayList, pt)) {
                for (const auto& tr : s.trayHits)
                    if (PtInRect(&tr.rc, pt)) { nextTray = (int)tr.idx; break; }
            }
            if (s.showInspector && PtInRect(&s.rcInspList, pt)) {
                for (const auto& ir : s.inspHits)
                    if (PtInRect(&ir.rc, pt)) { nextInsp = (int)ir.idx; break; }
            }
            bool tiltMoved = !nextCase.empty() &&
                             (std::fabs(nextRelX - s.hoverRelX) > 0.01f || std::fabs(nextRelY - s.hoverRelY) > 0.01f);
            bool chromeDirty = nextBtn != s.hoverBtn || nextCrate != s.hoverCrateRow ||
                               nextTray != s.hoverTrayRow || nextInsp != s.hoverInspRow;
            bool caseChanged = nextCase != s.hoveredKey;
            s.hoverBtn = nextBtn;
            s.hoverCrateRow = nextCrate;
            s.hoverTrayRow = nextTray;
            s.hoverInspRow = nextInsp;
            s.hoverRelX = nextRelX;
            s.hoverRelY = nextRelY;
            if (caseChanged) {
                s.hoveredKey = nextCase;
                StartAnimTimer();
            } else if (tiltMoved) {
                // Smoothly damp 3D tilt at animation cadence instead of hammering repaints per raw mouse packet!
                StartAnimTimer();
            }
            if (chromeDirty) InvalidateRect(h, nullptr, FALSE);
            else if (caseChanged && !IsRectEmpty(&s.rcShelf)) InvalidateRect(h, &s.rcShelf, FALSE);
            return 0;
        }
        case WM_MOUSELEAVE:
            s.mouseTracked = false;
            s.hoverBtn = 0;
            s.hoverCrateRow = s.hoverTrayRow = s.hoverInspRow = -1;
            s.hoverRelX = s.hoverRelY = 0.5f;
            if (!s.hoveredKey.empty()) {
                s.hoveredKey.clear();
                StartAnimTimer();
            }
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        case WM_LBUTTONDOWN: {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            POINT spt = pt;
            ClientToScreen(h, &spt);
            SetFocus(h);
            for (const auto& b : s.buttons) {
                if (!b.disabled && PtInRect(&b.rc, pt)) {
                    RunButtonClick(b.id, spt);
                    return 0;
                }
            }
            if (s.store.showTray) {
                if (PtInRect(&s.rcTrayLid, pt)) { PickCoverForTray(spt); return 0; }
                if (PtInRect(&s.rcTrayDisc, pt)) { RunButtonClick(kBtnTrayDiscCap, spt); return 0; }
                for (const auto& tr : s.trayHits) {
                    if (PtInRect(&tr.rc, pt)) {
                        if (PtInRect(&tr.delRc, pt)) {
                            if (tr.idx < s.tray.draft.tracks.size()) {
                                s.tray.draft.tracks.erase(s.tray.draft.tracks.begin() + (ptrdiff_t)tr.idx);
                                shelf::SyncDiscTrayMetrics(g_lib, s.tray);
                                if (s.traySel >= (int)s.tray.draft.tracks.size()) s.traySel = (int)s.tray.draft.tracks.size() - 1;
                                if (s.tab) InvalidateRect(s.tab, nullptr, FALSE);
                            }
                        } else {
                            s.traySel = (int)tr.idx;
                        }
                        InvalidateRect(h, nullptr, FALSE);
                        return 0;
                    }
                }
            }
            if (s.store.showCrate && PtInRect(&s.rcCrateList, pt)) {
                for (const auto& cr : s.crateHits) {
                    if (!PtInRect(&cr.rc, pt)) continue;
                    if (PtInRect(&cr.playRc, pt)) { PlayList({cr.id}, 0); return 0; }
                    if (PtInRect(&cr.addRc, pt)) { ShelfSendToDiscTray({cr.id}, false); return 0; }
                    bool ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0;
                    if (shift && s.crateAnchor >= 0) {
                        int a = std::min(s.crateAnchor, (int)cr.idx), b = std::max(s.crateAnchor, (int)cr.idx);
                        if (!ctrl) s.crateSel.clear();
                        for (int k = a; k <= b && k < (int)s.crateIds.size(); ++k) s.crateSel.insert(s.crateIds[k]);
                    } else if (ctrl) {
                        if (s.crateSel.count(cr.id)) s.crateSel.erase(cr.id);
                        else s.crateSel.insert(cr.id);
                        s.crateAnchor = (int)cr.idx;
                    } else {
                        if (!s.crateSel.count(cr.id)) {
                            s.crateSel.clear();
                            s.crateSel.insert(cr.id);
                        }
                        s.crateAnchor = (int)cr.idx;
                    }
                    s.dragKind = ShelfState::DragKind::CrateTracks;
                    s.dragActive = false;
                    s.dragStart = s.dragPt = pt;
                    s.dragTracks.clear();
                    for (TrackId t : s.crateIds) if (s.crateSel.count(t)) s.dragTracks.push_back(t);
                    s.dragLabel = s.dragTracks.size() == 1 ? L"1 track" : std::to_wstring(s.dragTracks.size()) + L" tracks";
                    InvalidateRect(h, nullptr, FALSE);
                    return 0;
                }
            }
            if (s.showInspector && PtInRect(&s.rcInspList, pt)) {
                for (const auto& ir : s.inspHits) {
                    if (PtInRect(&ir.rc, pt)) {
                        if (const auto* d = FindDiscByKey(s.selectedKey)) PlayList(d->tracks, (int)ir.idx);
                        return 0;
                    }
                }
            }
            if (PtInRect(&s.rcShelf, pt)) {
                for (int i = (int)s.caseHits.size() - 1; i >= 0; --i) {
                    const auto& ch = s.caseHits[i];
                    if (!PtInRect(&ch.rc, pt)) continue;
                    if (s.store.style == shelf::VisualStyle::Showcase3D && ch.flatIdx >= 0) {
                        s.showcaseTarget = ch.flatIdx;
                        s.discSpinVel = 0.14f;
                    }
                    s.selectedKey = ch.key;
                    s.showInspector = true;
                    s.inspScroll = 0;
                    LayoutChildControls();
                    StartAnimTimer();
                    if (const auto* d = FindDiscByKey(ch.key)) {
                        s.dragKind = ShelfState::DragKind::ShelfCase;
                        s.dragActive = false;
                        s.dragStart = s.dragPt = pt;
                        s.dragCaseKey = d->key;
                        s.dragTracks = d->tracks;
                        s.dragLabel = d->title;
                    }
                    InvalidateRect(h, nullptr, FALSE);
                    return 0;
                }
            }
            return 0;
        }
        case WM_LBUTTONDBLCLK: {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            if (s.store.showCrate && PtInRect(&s.rcCrateList, pt)) {
                for (const auto& cr : s.crateHits)
                    if (PtInRect(&cr.rc, pt)) { PlayList({cr.id}, 0); return 0; }
            }
            if (s.store.showTray && PtInRect(&s.rcTrayList, pt)) {
                for (const auto& tr : s.trayHits)
                    if (PtInRect(&tr.rc, pt)) { PlayList(s.tray.draft.tracks, (int)tr.idx); return 0; }
            }
            if (PtInRect(&s.rcShelf, pt)) {
                for (int i = (int)s.caseHits.size() - 1; i >= 0; --i) {
                    const auto& ch = s.caseHits[i];
                    if (PtInRect(&ch.rc, pt)) {
                        if (const auto* d = FindDiscByKey(ch.key); d && !d->tracks.empty()) PlayList(d->tracks, 0);
                        return 0;
                    }
                }
            }
            return 0;
        }
        case WM_LBUTTONUP: {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            if (s.dragActive) {
                ReleaseCapture();
                CompleteDrop(pt);
                InvalidateRect(h, nullptr, FALSE);
            } else {
                s.dragKind = ShelfState::DragKind::None;
            }
            return 0;
        }
        case WM_CAPTURECHANGED:
            s.dragKind = ShelfState::DragKind::None;
            s.dragActive = false;
            s.dropOnTray = false;
            s.dropCaseKey.clear();
            s.dropShelfRow = -1;
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        case WM_RBUTTONUP: {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            POINT spt = pt;
            ClientToScreen(h, &spt);
            if (PtInRect(&s.rcShelf, pt)) {
                for (int i = (int)s.caseHits.size() - 1; i >= 0; --i) {
                    const auto& ch = s.caseHits[i];
                    if (PtInRect(&ch.rc, pt)) {
                        s.selectedKey = ch.key;
                        if (const auto* d = FindDiscByKey(ch.key)) ShowCaseContextMenu(*d, spt);
                        return 0;
                    }
                }
                for (const auto& sh : s.shelfHits) {
                    if (PtInRect(&sh.headerRc, pt)) {
                        ShowShelfHeaderMenu(sh.rowIdx, spt);
                        return 0;
                    }
                }
            }
            return 0;
        }
        case WM_KEYDOWN: {
            if (wp == VK_LEFT && s.store.style == shelf::VisualStyle::Showcase3D) { StepShowcase(-1); return 0; }
            if (wp == VK_RIGHT && s.store.style == shelf::VisualStyle::Showcase3D) { StepShowcase(+1); return 0; }
            if (wp == VK_ESCAPE) {
                if (s.newShelfPrompt) CancelNewShelfPrompt();
                else if (s.showInspector) { s.showInspector = false; LayoutChildControls(); InvalidateRect(h, nullptr, FALSE); }
                else ActivatePlaylist(g.active);
                return 0;
            }
            if (wp == VK_SPACE) {
                if (!s.crateSel.empty()) PlayList({*s.crateSel.begin()}, 0);
                else if (const auto* d = FindDiscByKey(s.selectedKey); d && !d->tracks.empty()) PlayList(d->tracks, 0);
                else TogglePause();
                return 0;
            }
            break;
        }
    }
    return DefWindowProcW(h, msg, wp, lp);
}

}  // namespace

void CreateShelf(HWND parent) {
    s.open = false;
    s.tabOpen = true;
    RegisterAppClass(kShelfClass, ShelfProc, CS_DBLCLKS, false);
    s.tab = CreateWindowExW(0, WC_BUTTONW, L"Shelf", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                            0, 0, 0, 0, parent, (HMENU)(INT_PTR)IDC_SHELF_TAB, g.inst, nullptr);
    SetWindowSubclass(s.tab, ShelfTabSubclass, 0, 0);
    s.view = CreateWindowExW(0, kShelfClass, L"Shelf — 3D Library Studio", WS_CHILD | WS_TABSTOP | WS_CLIPCHILDREN,
                             0, 0, 0, 0, parent, nullptr, g.inst, nullptr);
}

void DestroyShelf() {
    StopAnimTimer();
    ShelfUnloadVisuals();
    s.thumbs.Stop();
    s.thumbsStarted = false;
    if (s.spineFont) {
        DeleteObject(s.spineFont);
        s.spineFont = nullptr;
    }
    s.open = false;
}

HWND ShelfTab() { return s.tab; }
HWND ShelfView() { return s.view; }
bool ShelfActive() { return s.open; }
bool ShelfTabOpen() { return s.tabOpen; }
size_t ShelfDiscCount() { return s.bookcase.stats.totalDiscs; }
size_t ShelfTrayCount() { return s.tray.draft.tracks.size(); }

void ShelfUnloadVisuals() {
    StopAnimTimer();
    s.thumbs.DropPending();
    s.canvas3d.Release();
    s.showcaseBg.Release();
    s.showcaseBgW = s.showcaseBgH = 0;
    s.covers.clear();
    s.anims.clear();
}

void ActivateShelf() {
    s.tabOpen = true;
    if (g.size >= ViewSize::Spotlight) SetViewSize(ViewSize::Normal);
    LeaveRadio();
    LeaveOnlineBrowse();
    if (s.open) {
        if (s.view) SetFocus(s.view);
        return;
    }
    CapturePlaylistPosition();
    s.open = true;
    TabCtrl_SetCurSel(g.tabs, -1);
    g.restoringView = true;
    SetTextIfChanged(g.search, s.query);
    g.restoringView = false;
    UpdateSearchCue();
    RebuildData(true);
    DecodeTrayCoverPreview();
    SyncTrayEditsFromDraft();
    Layout();
    LayoutChildControls();
    UpdateStatus();
    InvalidateRect(g.tabs, nullptr, FALSE);
    if (s.tab) InvalidateRect(s.tab, nullptr, FALSE);
    if (s.view) {
        InvalidateRect(s.view, nullptr, FALSE);
        SetFocus(s.view);
    }
}

void LeaveShelf() {
    if (!s.open) return;
    ReadTrayEditsIntoDraft();
    s.query = WindowText(g.search);
    s.open = false;
    s.newShelfPrompt = false;
    ShelfUnloadVisuals();
    g.statsDirty = true;
    if (s.tab) InvalidateRect(s.tab, nullptr, FALSE);
}

void ToggleShelf() {
    if (s.open) ActivatePlaylist(g.active);
    else ActivateShelf();
}

void ShelfSendToDiscTray(const std::vector<TrackId>& ids, bool openShelf) {
    if (ids.empty()) return;
    EnsureStoreLoaded();
    const size_t added = shelf::AddTracksToTray(g_lib, s.tray, ids);
    s.store.showTray = true;
    PersistStore();
    if (s.open) {
        DecodeTrayCoverPreview();
        SyncTrayEditsFromDraft();
        LayoutChildControls();
        s.discSpinVel = 0.22f;
        StartAnimTimer();
        InvalidateRect(s.view, nullptr, FALSE);
    }
    if (s.tab) InvalidateRect(s.tab, nullptr, FALSE);
    if (openShelf) {
        ActivateShelf();
    } else if (added > 0) {
        ShowMessage(L"Added " + std::to_wstring(added) + (added == 1 ? L" track" : L" tracks") +
                    L" to the Disc Tray (" + std::to_wstring(s.tray.draft.tracks.size()) + L" ready on Shelf).");
    } else {
        ShowMessage(L"Those tracks are already in the Disc Tray.");
    }
}

void ShelfShowTrackOnShelf(TrackId id) {
    if (!g_lib.Contains(id)) return;
    ActivateShelf();
    RebuildData(true);
    for (const auto& r : s.bookcase.rows) {
        for (const auto& d : r.discs) {
            if (std::find(d.tracks.begin(), d.tracks.end(), id) != d.tracks.end()) {
                s.selectedKey = d.key;
                s.showInspector = true;
                LayoutChildControls();
                StartAnimTimer();
                InvalidateRect(s.view, nullptr, FALSE);
                return;
            }
        }
    }
    s.store.showCrate = true;
    s.bucket = shelf::CrateBucket::Loose;
    s.crateSel = {id};
    RebuildData(true);
    LayoutChildControls();
    InvalidateRect(s.view, nullptr, FALSE);
    ShowMessage(L"This loose track is waiting in the Crate — drag it to the Disc Tray to put it on a shelf.");
}

void ShelfAssignTracksToShelf(const std::vector<TrackId>& ids, const std::wstring& shelfName) {
    if (ids.empty()) return;
    EnsureStoreLoaded();
    if (!shelfName.empty() && shelf::AddCustomShelf(s.store, shelfName)) PersistStore();
    auto edits = shelf::BuildAssignShelfEdits(g_lib, ids, shelfName);
    if (edits.empty()) {
        ShowMessage(shelfName.empty() ? L"Those tracks are already unshelved."
                                      : L"Those tracks are already on shelf \"" + shelfName + L"\".");
        return;
    }
    if (SubmitTagWrites(edits, true, true)) {
        ShowMessage(shelfName.empty()
                        ? L"Removed " + std::to_wstring(edits.size()) + L" tracks from their shelf. Ctrl+Z undoes."
                        : L"Assigned " + std::to_wstring(edits.size()) + L" tracks to shelf \"" + shelfName + L"\". Ctrl+Z undoes.");
        if (s.open) {
            RebuildData(true);
            InvalidateRect(s.view, nullptr, FALSE);
        }
    }
}

void ShelfPromptNewShelfAndAssign(const std::vector<TrackId>& ids) {
    ActivateShelf();
    OpenNewShelfPrompt(ids);
}

std::vector<std::wstring> ShelfCustomNames() {
    EnsureStoreLoaded();
    return shelf::AllCustomShelves(g_lib, s.store);
}

void DrawShelfTab(const DRAWITEMSTRUCT* di) {
    HDC dc = di->hDC;
    RECT r = di->rcItem;
    const Palette& pal = P();
    FillSolid(dc, r, Ref(s.open ? pal.surface2 : pal.surface));
    FillSolid(dc, {r.left, r.bottom - 1, r.right, r.bottom}, Ref(pal.border));
    FillSolid(dc, {r.left, r.top + S(5), 1, r.bottom - S(5)}, Ref(pal.border));
    if (s.open) FillSolid(dc, {r.left + S(6), r.bottom - S(2), r.right - S(6), r.bottom}, Ref(pal.accent));
    const size_t trayN = s.tray.draft.tracks.size();
    const int gx = r.left + S(6), gy = (r.top + r.bottom - S(8)) / 2;
    const COLORREF barCol = Ref(s.open || trayN > 0 ? pal.accent : pal.faint);
    FillSolid(dc, {gx, gy + S(1), gx + S(2), gy + S(8)}, barCol);
    FillSolid(dc, {gx + S(3), gy, gx + S(5), gy + S(8)}, barCol);
    FillSolid(dc, {gx + S(6), gy + S(2), gx + S(8), gy + S(8)}, barCol);

    SetBkMode(dc, TRANSPARENT);
    HGDIOBJ old = SelectObject(dc, s.open ? g.fontBold : g.font);
    if (trayN > 0) {
        // Compact right-aligned tray count pill so "Shelf" + "10" never truncates inside 74px!
        std::wstring badge = trayN > 99 ? L"99+" : std::to_wstring(trayN);
        RECT br{};
        DrawTextW(dc, badge.c_str(), -1, &br, DT_CALCRECT | DT_SINGLELINE | DT_NOPREFIX);
        int pillW = std::max(S(16), (int)br.right + S(8));
        int pillH = S(14);
        int pillX = r.right - pillW - S(4);
        int pillY = (r.top + r.bottom - pillH) / 2;
        RECT tr{gx + S(11), r.top, pillX - S(2), r.bottom};
        SetTextColor(dc, Ref(s.open ? pal.text : pal.accent));
        DrawTextW(dc, L"Shelf", -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

        HGDIOBJ ob = SelectObject(dc, GetStockObject(DC_BRUSH));
        HGDIOBJ op = SelectObject(dc, GetStockObject(NULL_PEN));
        SetDCBrushColor(dc, Ref(pal.accent));
        RoundRect(dc, pillX, pillY, pillX + pillW + 1, pillY + pillH + 1, S(7), S(7));
        SelectObject(dc, ob);
        SelectObject(dc, op);
        SetTextColor(dc, Ref(TextOn(pal.accent)));
        RECT pr{pillX, pillY, pillX + pillW, pillY + pillH};
        DrawTextW(dc, badge.c_str(), -1, &pr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    } else {
        SetTextColor(dc, Ref(s.open ? pal.text : pal.sub));
        RECT tr{gx + S(11), r.top, r.right - S(4), r.bottom};
        DrawTextW(dc, L"Shelf", -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    }
    SelectObject(dc, old);
}

void ShelfSearchChanged() {
    if (!s.open) return;
    s.query = WindowText(g.search);
    s.shelfScroll = s.shelfScrollTarget = s.crateScroll = 0;
    s.shelfScrollF = 0.0f;
    RebuildData(true);
    UpdateStatus();
    if (s.view) InvalidateRect(s.view, nullptr, FALSE);
}

void ShelfFonts() {
    CreateSpineFont();
    for (HWND h : {s.tab, s.editAlbum, s.editArtist, s.editYear, s.editGenre, s.editShelf, s.editNewShelf})
        if (h) SendMessageW(h, WM_SETFONT, (WPARAM)g.font, TRUE);
    if (s.view && s.open) InvalidateRect(s.view, nullptr, FALSE);
}

void ShelfThemeChanged() {
    if (s.tab) InvalidateRect(s.tab, nullptr, FALSE);
    if (s.view && s.open) InvalidateRect(s.view, nullptr, FALSE);
}

void ShelfTick() {
    if (!s.open) return;
    const auto inbox = InboxTracks();
    if (s.builtRevision != g_lib.Revision() || s.builtInboxHash != HashIds(inbox)) {
        RebuildData(true);
        if (s.view) InvalidateRect(s.view, nullptr, FALSE);
    }
}

void OnShelfArtMessage() {
    bool any = false;
    while (auto res = s.thumbs.TakeResult()) {
        if (!s.open) continue;
        auto& entry = s.covers[res->key];
        entry.attempted = true;
        if (!res->image.Empty()) {
            entry.img = std::move(res->image);
            shelf3d::TextureView tv{entry.img.pixels.data(), entry.img.width, entry.img.height};
            entry.spineColor = shelf3d::ExtractCoverColor(tv, P().dark);
            any = true;
        }
    }
    if (any && s.open && s.view) InvalidateRect(s.view, nullptr, FALSE);
}

bool ShelfDropFiles(HDROP drop, POINT mainClientPt) {
    if (!s.open || !s.view) return false;
    POINT pt = mainClientPt;
    MapWindowPoints(g.hwnd, s.view, &pt, 1);
    const UINT count = DragQueryFileW(drop, UINT_MAX, nullptr, 0);
    if (count == 0) return false;
    wchar_t first[MAX_PATH] = {};
    if (!DragQueryFileW(drop, 0, first, MAX_PATH)) return false;

    if (IsCoverImageFile(first)) {
        if (s.store.showTray && PtInRect(&s.rcTray, pt)) {
            std::string bytes;
            if (ReadFileBytes(first, bytes) && !bytes.empty()) {
                s.tray.draft.cover = std::move(bytes);
                DecodeTrayCoverPreview();
                InvalidateRect(s.view, nullptr, FALSE);
                ShowMessage(L"Set cover art on the Disc Tray.");
            }
            return true;
        }
        for (int i = (int)s.caseHits.size() - 1; i >= 0; --i) {
            const auto& ch = s.caseHits[i];
            if (PtInRect(&ch.rc, pt)) {
                if (const auto* d = FindDiscByKey(ch.key)) {
                    SetCoverFromFile(d->tracks, first);
                    s.covers.clear();
                    InvalidateRect(s.view, nullptr, FALSE);
                }
                return true;
            }
        }
    }
    return false;
}

bool ShelfDialogMessage(MSG* msg) {
    if (!s.open || !s.view) return false;
    if (msg->message == WM_KEYDOWN && msg->wParam == VK_TAB) {
        if (msg->hwnd == s.editAlbum || msg->hwnd == s.editArtist || msg->hwnd == s.editYear ||
            msg->hwnd == s.editGenre || msg->hwnd == s.editShelf) {
            HWND order[] = {s.editAlbum, s.editArtist, s.editYear, s.editGenre, s.editShelf};
            int cur = 0;
            for (int i = 0; i < 5; ++i) if (order[i] == msg->hwnd) cur = i;
            int step = GetKeyState(VK_SHIFT) < 0 ? -1 : 1;
            SetFocus(order[(cur + step + 5) % 5]);
            return true;
        }
    }
    return false;
}

void ShelfFocus() {
    if (s.view) SetFocus(s.view);
}

bool ShelfPlayerCoverDisc() {
    return g.coverDisc;
}

void ShelfSetPlayerCoverDisc(bool on) {
    if (g.coverDisc == on) return;
    g.coverDisc = on;
    SaveTweaks();
}

bool ShelfPaintPlayerCoverDisc(uint32_t* bgraBits, int bufW, int bufH, RECT coverRect, const ArtImage& art,
                               Rgb fallbackTileColor, float spinAngle, bool active, bool scratching) {
    if (!bgraBits || bufW <= 0 || bufH <= 0) return false;
    const int cw = coverRect.right - coverRect.left;
    const int ch = coverRect.bottom - coverRect.top;
    const int side = std::min(cw, ch);
    if (side < 24) return false;

    const float sc = (float)g.dpi / 96.0f;
    const int margin = std::max(3, (int)(4.5f * sc));
    shelf3d::PrintedDiscParams dp{};
    dp.cx = coverRect.left + cw / 2;
    dp.cy = coverRect.top + ch / 2 - std::max(1, (int)(1.0f * sc));
    dp.radius = std::max(10, side / 2 - margin);
    dp.spinAngle = spinAngle;
    dp.fallbackColor = fallbackTileColor ? fallbackTileColor : P().surface2;
    dp.drawShadow = true;
    dp.active = active;
    dp.scratching = scratching;

    shelf3d::TextureView tex{};
    if (!art.Empty()) tex = {art.pixels.data(), art.width, art.height};
    shelf3d::DrawPrintedDiscToBuffer(bgraBits, bufW, bufH, dp, tex, P(), sc);
    return true;
}

}  // namespace app
