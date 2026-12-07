// Linux 3D Bookshelf, Crate, and Disc Tray studio (shelf_ui.h).
#include "shelf_ui.h"
#include "search_online_ui.h"
#include "shelf.h"
#include "shelf_render.h"
#include "textcase.h"

#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <unordered_set>

namespace lx {

namespace {

struct LxBtn {
    Rect r{};
    int id = 0;
    std::string label;
    bool active = false;
    bool primary = false;
    bool disabled = false;
};

enum LxBtnId : int {
    kStyleCases = 1, kStyleSpines, kStyleShowcase,
    kGroup0 = 10,
    kNewShelf = 30, kToggleCrate, kToggleTray, kUndo, kShelfExit,
    kBucket0 = 40,
    kCrateAdd = 50, kCrateSimilar, kCrateClean, kCrateSplit,
    kInspClose = 60, kInspPlay, kInspToTray, kInspClean, kInspTags,
    kTrayPut = 80, kTrayClear, kTrayClean, kTraySplit, kTrayCap,
    kNewShelfOk = 90, kNewShelfCancel,
};

struct LxCaseHit {
    int rowIdx = -1, discIdx = -1;
    Rect rc{};
    std::wstring key;
};

struct LxCrateHit {
    size_t idx = 0;
    TrackId id = kInvalidTrack;
    Rect rc{}, playRc{}, addRc{};
};

struct LxTrayHit {
    size_t idx = 0;
    TrackId id = kInvalidTrack;
    Rect rc{}, delRc{};
};

struct LxShelfState {
    bool open = false;
    bool tabOpen = true;
    bool storeLoaded = false;
    shelf::ShelfStore store;
    shelf::Bookcase bookcase;
    shelf::CrateBucket bucket = shelf::CrateBucket::Loose;
    shelf::CrateCounts crateCounts;
    std::vector<TrackId> crateIds;
    std::unordered_set<TrackId> crateSel;
    shelf::DiscTray tray;
    std::wstring query;
    uint32_t builtRev = UINT32_MAX;

    float shelfScroll = 0, crateScroll = 0, trayScroll = 0;
    float shelfContentH = 0;
    int showcaseIdx = 0;
    std::wstring selectedKey, hoveredKey;
    bool showInspector = false;
    float discSpin = 0.35f;

    // Inline text fields for Tray (0=none, 1=album, 2=artist, 3=year, 4=shelf, 5=newShelf)
    int focusField = 0;
    bool newShelfPrompt = false;
    std::wstring newShelfText;

    Rect rcToolbar{}, rcCrate{}, rcCrateList{}, rcShelf{}, rcInspector{}, rcTray{}, rcTrayList{}, rcTrayDisc{};
    Rect rcFieldAlbum{}, rcFieldArtist{}, rcFieldYear{}, rcFieldShelf{}, rcFieldNewShelf{};
    std::vector<LxBtn> buttons;
    std::vector<LxCaseHit> caseHits;
    std::vector<LxCrateHit> crateHits;
    std::vector<LxTrayHit> trayHits;

    shelf3d::Canvas canvas3d;
    SDL_Texture* tex = nullptr;
    int texW = 0, texH = 0;
};

LxShelfState st;

void EnsureStore() {
    if (st.storeLoaded) return;
    st.store = shelf::LoadStore(g.dataDir);
    st.tray.capacityMin = st.store.trayCapacityMin;
    st.storeLoaded = true;
}

void Persist() {
    EnsureStore();
    st.store.trayCapacityMin = st.tray.capacityMin;
    shelf::SaveStore(g.dataDir, st.store);
}

std::vector<TrackId> InboxIds() {
    for (const auto& pl : g.playlists)
        if (pl.kind == PlaylistKind::Inbox) return pl.items;
    return {};
}

const shelf::ShelfDisc* FindDisc(const std::wstring& key) {
    for (const auto& r : st.bookcase.rows)
        for (const auto& d : r.discs)
            if (d.key == key) return &d;
    return nullptr;
}

void Rebuild(bool force = false) {
    EnsureStore();
    if (!force && st.builtRev == g_lib.Revision()) return;
    st.builtRev = g_lib.Revision();
    auto inbox = InboxIds();
    st.bookcase = shelf::BuildBookcase(g_lib, st.store, st.query, inbox);
    st.crateCounts = shelf::CountCrateBuckets(g_lib, inbox);
    st.crateIds = shelf::BuildCrate(g_lib, st.bucket, st.query, inbox);
    std::erase_if(st.tray.draft.tracks, [](TrackId id) { return !g_lib.Contains(id); });
    shelf::SyncDiscTrayMetrics(g_lib, st.tray);
    if (!st.selectedKey.empty() && !FindDisc(st.selectedKey)) {
        st.selectedKey.clear();
        st.showInspector = false;
    }
}

void DrawPillLx(const Rect& r, const std::string& lbl, const Palette& p, bool active, bool hot, bool primary, bool dis) {
    uint32_t bg = dis ? p.surface : primary ? p.accent : active ? p.surface2 : hot ? p.hover : p.surface2;
    uint32_t br = dis ? p.border : (primary || active) ? p.accent : p.border;
    uint32_t fg = dis ? p.faint : primary ? TextOn(bg) : active ? p.accent : p.text;
    Fill(r, bg);
    Frame(r, br);
    if (active && !primary && !dis) Fill({r.x + S(4), r.B() - S(2), std::max(0.f, r.w - S(8)), S(2)}, p.accent);
    DrawText(primary || active ? Font::Bold : Font::Normal, lbl, r.x + S(4), TextY(r), fg, std::max(0.f, r.w - S(8)), 1);
}

void DrawFieldLx(const Rect& r, const std::wstring& val, const char* cue, bool focused, const Palette& p) {
    Fill(r, p.surface2);
    Frame(r, focused ? p.accent : p.border);
    std::string shown = val.empty() ? std::string(cue) : Utf8(val);
    uint32_t col = val.empty() ? p.faint : p.text;
    DrawText(Font::Normal, shown, r.x + S(6), TextY(r), col, std::max(0.f, r.w - S(12)));
}

void CommitTray() {
    if (st.tray.draft.tracks.empty()) return;
    if (st.tray.draft.title.empty()) {
        ShowMessage(L"Enter an Album title in the Disc Tray first.");
        st.focusField = 1;
        return;
    }
    if (st.tray.draft.artist.empty()) st.tray.draft.artist = L"Various Artists";
    if (!st.tray.shelfName.empty()) {
        EnsureStore();
        if (shelf::AddCustomShelf(st.store, st.tray.shelfName)) Persist();
    }
    auto edits = shelf::BuildDiscTrayEdits(g_lib, st.tray);
    if (edits.empty()) {
        ShowMessage(L"This disc is already up to date on the shelf.");
        return;
    }
    if (SubmitTagWrites(edits, true)) {
        st.discSpin += 0.8f;
        ShowMessage(L"Put \"" + st.tray.draft.title + L"\" on the shelf.");
        shelf::ClearDiscTray(st.tray);
        Rebuild(true);
        g.redraw = true;
    }
}

void PlayTracksLx(const std::vector<TrackId>& tracks, int index) {
    if (tracks.empty() || index < 0 || index >= (int)tracks.size()) return;
    g.queue.assign(tracks.begin(), tracks.end());
    PlayFromQueue(index);
}

}  // namespace

bool ShelfActive() { return st.open; }
bool ShelfTabOpen() { return st.tabOpen; }
size_t ShelfDiscCount() { return st.bookcase.stats.totalDiscs; }
size_t ShelfTrayCount() { return st.tray.draft.tracks.size(); }

std::vector<std::wstring> ShelfCustomNames() {
    EnsureStore();
    return shelf::AllCustomShelves(g_lib, st.store);
}

void ShelfUnloadVisuals() {
    st.canvas3d.Release();
    if (st.tex) {
        SDL_DestroyTexture(st.tex);
        st.tex = nullptr;
        st.texW = st.texH = 0;
    }
}

void OpenShelf() {
    st.tabOpen = true;
    if (g.settings.size >= ViewSize::Spotlight) SetViewSize(ViewSize::Normal);
    LeaveRadio();
    LeaveOnlineBrowse();
    st.open = true;
    g.search = st.query;
    Rebuild(true);
    g.redraw = true;
}

void LeaveShelf() {
    if (!st.open) return;
    st.query = g.search;
    st.open = false;
    st.focusField = 0;
    st.newShelfPrompt = false;
    ShelfUnloadVisuals();
    g.redraw = true;
}

void ToggleShelf() {
    if (st.open) SetActiveTab(g.active);
    else OpenShelf();
}

void ShelfSearchChanged() {
    if (!st.open) return;
    st.query = g.search;
    st.shelfScroll = st.crateScroll = 0;
    Rebuild(true);
    g.redraw = true;
}

void ShelfSendToDiscTray(const std::vector<TrackId>& ids, bool openShelf) {
    if (ids.empty()) return;
    EnsureStore();
    size_t added = shelf::AddTracksToTray(g_lib, st.tray, ids);
    st.store.showTray = true;
    Persist();
    st.discSpin += 0.5f;
    if (openShelf) OpenShelf();
    else if (added > 0) ShowMessage(L"Added " + std::to_wstring(added) + L" track(s) to the Disc Tray.");
    g.redraw = true;
}

void ShelfShowTrackOnShelf(TrackId id) {
    if (!g_lib.Contains(id)) return;
    OpenShelf();
    for (const auto& r : st.bookcase.rows) {
        for (const auto& d : r.discs) {
            if (std::find(d.tracks.begin(), d.tracks.end(), id) != d.tracks.end()) {
                st.selectedKey = d.key;
                st.showInspector = true;
                g.redraw = true;
                return;
            }
        }
    }
    st.store.showCrate = true;
    st.bucket = shelf::CrateBucket::Loose;
    st.crateSel = {id};
    Rebuild(true);
    g.redraw = true;
}

void ShelfAssignTracksToShelf(const std::vector<TrackId>& ids, const std::wstring& shelfName) {
    if (ids.empty()) return;
    EnsureStore();
    if (!shelfName.empty() && shelf::AddCustomShelf(st.store, shelfName)) Persist();
    auto edits = shelf::BuildAssignShelfEdits(g_lib, ids, shelfName);
    if (!edits.empty() && SubmitTagWrites(edits, true)) {
        ShowMessage(shelfName.empty() ? L"Removed tracks from shelf." : L"Assigned tracks to shelf \"" + shelfName + L"\".");
        Rebuild(true);
        g.redraw = true;
    }
}

void DrawShelfStudio(const Rect& area, const Palette& pal, float mx, float my) {
    Rebuild();
    const int W = std::max(1, (int)area.w), H = std::max(1, (int)area.h);
    const float sc = Density();
    st.buttons.clear();
    st.caseHits.clear();
    st.crateHits.clear();
    st.trayHits.clear();

    const float toolH = S(38);
    const float trayH = st.store.showTray ? std::min(S(210), std::max(S(145), (area.h - toolH) * 0.42f)) : 0.f;
    const float bodyH = std::max(0.f, area.h - toolH - trayH);
    const float crateW = st.store.showCrate ? std::min(S(268), std::max(S(180), area.w * 0.24f)) : 0.f;
    const float inspW = st.showInspector && !st.selectedKey.empty() ? std::min(S(268), std::max(S(190), area.w * 0.24f)) : 0.f;

    st.rcToolbar = {area.x, area.y, area.w, toolH};
    st.rcCrate = {area.x, area.y + toolH, crateW, bodyH};
    st.rcInspector = {area.R() - inspW, area.y + toolH, inspW, bodyH};
    st.rcShelf = {area.x + crateW, area.y + toolH, std::max(0.f, area.w - crateW - inspW), bodyH};
    st.rcTray = {area.x, area.B() - trayH, area.w, trayH};

    // 1. Render 3D bookshelf + optical disc into portable BGRA canvas3d
    st.canvas3d.Resize(W, H);
    st.canvas3d.Clear(pal.bg);

    const int sx = (int)(st.rcShelf.x - area.x), sy = (int)(st.rcShelf.y - area.y);
    const int sw = (int)st.rcShelf.w, sh = (int)st.rcShelf.h;
    const int marginX = (int)S(16), innerW = std::max((int)S(100), sw - 2 * marginX);
    const int headerH = (int)S(26), ledgeH = (int)S(10);
    const int captionH = st.store.style == shelf::VisualStyle::Cases3D ? (int)S(38) : (int)S(14);
    const int caseSize = (int)S(120), caseStepX = (int)S(178), spineH = (int)S(138);

    struct OverlayText { Rect r; std::string text; uint32_t col; bool bold; int align; };
    std::vector<OverlayText> texts;

    float cy = (float)sy + S(12) - st.shelfScroll;
    float totalH = S(24);
    const float vanishX = (float)(sx + sw / 2);
    if (st.store.style == shelf::VisualStyle::Showcase3D) {
        std::vector<const shelf::ShelfDisc*> flat;
        for (const auto& r : st.bookcase.rows) for (const auto& d : r.discs) flat.push_back(&d);
        int cnt = (int)flat.size();
        int cur = cnt > 0 ? std::clamp(st.showcaseIdx, 0, cnt - 1) : 0;
        Rgb amb = cnt > 0 && flat[cur]->accentColor ? flat[cur]->accentColor : pal.accent;
        shelf3d::DrawShowcaseStage(st.canvas3d, sx, sy, sw, sh, amb, pal, sc);
        if (cnt > 0) {
            int heroSz = std::clamp(std::min(sw / 3, sh * 46 / 100), (int)S(120), (int)S(220));
            int floorY = sy + (int)(sh * 0.67f);
            std::vector<int> order;
            for (int dist = 4; dist >= 1; --dist) {
                if (cur - dist >= 0) order.push_back(cur - dist);
                if (cur + dist < cnt) order.push_back(cur + dist);
            }
            order.push_back(cur);
            for (int idx : order) {
                const auto* disc = flat[idx];
                int rel = idx - cur;
                int absR = std::abs(rel);
                float sign = rel < 0 ? -1.f : rel > 0 ? 1.f : 0.f;
                int ox = rel == 0 ? 0 : (int)(sign * (heroSz * 1.14f + (absR - 1) * heroSz * 0.62f));
                int sz = idx == cur ? heroSz : (int)(heroSz * 0.72f);
                shelf3d::CaseParams cp{};
                cp.cx = sx + sw / 2 + ox; cp.floorY = floorY - absR * (int)S(7); cp.size = sz;
                cp.discCount = (int)disc->discCount; cp.yawDeg = -sign * 46.f; cp.pitchDeg = -4.5f;
                cp.pull = idx == cur ? 0.62f : 0.f; cp.discPeek = idx == cur ? 0.85f : 0.f;
                cp.spinAngle = st.discSpin;
                cp.spineColor = disc->accentColor ? disc->accentColor : shelf::FallbackSpineColor(disc->title, pal.dark);
                cp.selected = idx == cur; cp.drawReflection = true; cp.drawShadow = true; cp.printedDisc = true;
                shelf3d::DrawCase3D(st.canvas3d, cp, {}, pal, sc);
                st.caseHits.push_back({-1, idx, {area.x + cp.cx - sz / 2, area.y + cp.floorY - sz, (float)sz, (float)sz}, disc->key});
            }
            texts.push_back({{area.x + sx + S(16), area.y + floorY + heroSz * 0.28f + S(8), (float)sw - S(32), S(20)},
                             Utf8(flat[cur]->title), pal.text, true, 1});
            texts.push_back({{area.x + sx + S(16), area.y + floorY + heroSz * 0.28f + S(28), (float)sw - S(32), S(18)},
                             flat[cur]->artist.empty() ? std::to_string(flat[cur]->tracks.size()) + " tracks" : Utf8(flat[cur]->artist),
                             pal.sub, false, 1});
        }
    } else for (int rIdx = 0; rIdx < (int)st.bookcase.rows.size(); ++rIdx) {
        const auto& row = st.bookcase.rows[rIdx];
        const int perTier = st.store.style == shelf::VisualStyle::Cases3D
                          ? std::max(1, (innerW - (int)S(56)) / caseStepX)
                          : std::max(1, (innerW - (int)S(56)) / (int)S(30));
        const int numTiers = std::max(1, (int)((row.discs.size() + perTier - 1) / perTier));
        const int bayH = st.store.style == shelf::VisualStyle::Cases3D ? (caseSize + (int)S(44)) : (spineH + (int)S(38));
        const int tierH = bayH + ledgeH + captionH + (int)S(12);

        if (cy + headerH >= sy && cy <= sy + sh) {
            texts.push_back({{area.x + sx + marginX + S(4), area.y + cy, (float)(innerW - S(80)), (float)headerH},
                             Utf8(row.name), pal.text, true, 0});
            texts.push_back({{area.x + sx + marginX + innerW - S(76), area.y + cy, S(72), (float)headerH},
                             std::to_string(row.discs.size()) + " discs", pal.sub, false, 2});
        }
        cy += headerH;
        totalH += headerH;

        for (int t = 0; t < numTiers; ++t) {
            int bayY = (int)cy;
            if (bayY + tierH >= sy && bayY <= sy + sh) {
                shelf3d::DrawShelfTier(st.canvas3d, sx + marginX, bayY, innerW, bayH, ledgeH, pal, false, sc);
                int startIdx = t * perTier, endIdx = std::min((int)row.discs.size(), startIdx + perTier);
                int cx = sx + marginX + (int)S(34);
                int floorY = bayY + bayH - (int)S(14);
                for (int dIdx = startIdx; dIdx < endIdx; ++dIdx) {
                    const auto& disc = row.discs[dIdx];
                    Rgb scol = disc.accentColor ? disc.accentColor : shelf::FallbackSpineColor(disc.title, pal.dark);
                    bool isSel = disc.key == st.selectedKey;
                    Rect hitRc;
                    if (st.store.style == shelf::VisualStyle::Cases3D) {
                        int cCenterX = cx + caseSize / 2;
                        hitRc = {area.x + cx, area.y + floorY - caseSize, (float)caseStepX - S(10), (float)(caseSize + ledgeH + captionH)};
                        bool isHov = hitRc.In(mx, my);
                        float frac = ((float)cCenterX - vanishX) / std::max(1.f, (float)innerW * 0.5f);
                        shelf3d::CaseParams cp{};
                        cp.cx = cCenterX; cp.floorY = floorY; cp.size = caseSize; cp.discCount = (int)disc.discCount;
                        cp.yawDeg = (isSel || isHov) ? 6.f : (23.f - frac * 6.f);
                        cp.pitchDeg = -6.f;
                        cp.pull = (isSel || isHov) ? 1.0f : 0.0f;
                        cp.discPeek = isSel ? 0.9f : 0.0f;
                        cp.spinAngle = st.discSpin;
                        cp.spineColor = scol;
                        cp.selected = isSel; cp.hovered = isHov; cp.drawReflection = true; cp.drawShadow = true;
                        shelf3d::DrawCase3D(st.canvas3d, cp, {}, pal, sc);
                        float capY = area.y + bayY + bayH + ledgeH + S(4);
                        texts.push_back({{area.x + cx, capY, (float)caseStepX - S(12), S(16)}, Utf8(disc.title),
                                         isSel ? pal.accent : pal.text, isSel || isHov, 0});
                        texts.push_back({{area.x + cx, capY + S(16), (float)caseStepX - S(12), S(15)},
                                         disc.artist.empty() ? std::to_string(disc.tracks.size()) + " tracks" : Utf8(disc.artist),
                                         pal.sub, false, 0});
                        cx += caseStepX;
                    } else {
                        int spW = disc.discCount > 1 ? (int)S(32) : (int)S(26);
                        hitRc = {area.x + cx, area.y + floorY - spineH - S(12), (float)spW + S(2), (float)spineH + S(16)};
                        bool isHov = hitRc.In(mx, my);
                        shelf3d::SpineParams sp{};
                        sp.x = cx; sp.floorY = floorY; sp.width = spW; sp.height = spineH;
                        sp.vanishX = vanishX;
                        sp.pull = (isSel || isHov) ? 1.0f : 0.0f;
                        sp.color = scol; sp.selected = isSel; sp.hovered = isHov; sp.multiDisc = disc.discCount > 1;
                        shelf3d::DrawSpine3D(st.canvas3d, sp, pal, sc);
                        cx += spW + (int)S(3);
                    }
                    st.caseHits.push_back({rIdx, dIdx, hitRc, disc.key});
                }
            }
            cy += tierH;
            totalH += tierH;
        }
    }
    st.shelfContentH = totalH;
    st.shelfScroll = std::clamp(st.shelfScroll, 0.f, std::max(0.f, st.shelfContentH - st.rcShelf.h));

    // Panels + Open 3D Disc in Tray
    shelf3d::FillRectAlpha(st.canvas3d, 0, 0, W, (int)toolH, pal.surface, 255);
    shelf3d::FillRectAlpha(st.canvas3d, 0, (int)toolH - 1, W, 1, pal.border, 255);
    if (crateW > 0) {
        shelf3d::FillRectAlpha(st.canvas3d, 0, (int)toolH, (int)crateW, (int)bodyH, pal.surface, 255);
        shelf3d::FillRectAlpha(st.canvas3d, (int)crateW - 1, (int)toolH, 1, (int)bodyH, pal.border, 255);
    }
    if (inspW > 0) {
        shelf3d::FillRectAlpha(st.canvas3d, W - (int)inspW, (int)toolH, (int)inspW, (int)bodyH, pal.surface, 255);
        shelf3d::FillRectAlpha(st.canvas3d, W - (int)inspW, (int)toolH, 1, (int)bodyH, pal.border, 255);
    }
    if (trayH > 0) {
        int ty = H - (int)trayH;
        shelf3d::FillGradV(st.canvas3d, 0, ty, W, (int)trayH, pal.surface, pal.surface2, 255);
        shelf3d::FillRectAlpha(st.canvas3d, 0, ty, W, 1, pal.border, 255);
        int cw = (int)S(200), ch = std::min((int)S(100), (int)trayH - (int)S(52));
        int dcX = (int)S(14), dcY = ty + (int)S(12);
        Rgb tint = st.tray.draft.title.empty() ? pal.surface2 : shelf::FallbackSpineColor(st.tray.draft.title, pal.dark);
        shelf3d::DrawOpenJewelCase3D(st.canvas3d, dcX, dcY, cw, ch, {}, tint, st.tray.fillRatio, st.discSpin,
                                     st.tray.capacityMin > 0 && st.tray.fillRatio > 1.0f,
                                     !st.tray.draft.tracks.empty(), false, pal, sc);
        st.rcTrayDisc = {area.x + dcX, area.y + dcY, (float)cw, (float)ch};
    }

    // Upload canvas3d to SDL texture and blit
    if (!st.tex || st.texW != W || st.texH != H) {
        if (st.tex) SDL_DestroyTexture(st.tex);
        st.tex = SDL_CreateTexture(g.renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, W, H);
        st.texW = W; st.texH = H;
    }
    if (st.tex && !st.canvas3d.Empty()) {
        SDL_UpdateTexture(st.tex, nullptr, st.canvas3d.pixels.data(), W * 4);
        SDL_FRect dst{area.x, area.y, (float)W, (float)H};
        SDL_RenderTexture(g.renderer, st.tex, nullptr, &dst);
    }

    auto addBtn = [&](int id, const Rect& r, const std::string& lbl, bool active = false, bool primary = false, bool dis = false) {
        st.buttons.push_back({r, id, lbl, active, primary, dis});
        DrawPillLx(r, lbl, pal, active, !dis && r.In(mx, my), primary, dis);
    };

    // Clip and draw shelf texts
    SDL_Rect sclip{(int)st.rcShelf.x, (int)st.rcShelf.y, (int)st.rcShelf.w, (int)st.rcShelf.h};
    SDL_SetRenderClipRect(g.renderer, &sclip);
    for (const auto& t : texts)
        DrawText(t.bold ? Font::Bold : Font::Normal, t.text, t.r.x, TextY(t.r), t.col, t.r.w, t.align);
    SDL_SetRenderClipRect(g.renderer, nullptr);

    // Toolbar controls
    float tx = area.x + S(10), by = area.y + S(7), bh = S(24), gap = S(4);
    auto placeL = [&](int id, const std::string& lbl, bool act = false) {
        float w = TextWidth(Font::Bold, lbl) + S(16);
        if (tx + w < area.R() - S(220)) addBtn(id, {tx, by, w, bh}, lbl, act);
        tx += w + gap;
    };
    placeL(kStyleCases, "3D Shelf", st.store.style == shelf::VisualStyle::Cases3D);
    placeL(kStyleSpines, "3D Spines", st.store.style == shelf::VisualStyle::Spines3D);
    placeL(kStyleShowcase, "3D Showcase", st.store.style == shelf::VisualStyle::Showcase3D);
    tx += S(6);
    for (int i = 0; i < (int)shelf::GroupBy::Count; ++i)
        placeL(kGroup0 + i, Utf8(shelf::kGroupByLabels[i]), (int)st.store.groupBy == i);
    if (st.newShelfPrompt) {
        st.rcFieldNewShelf = {tx, by, S(130), bh};
        DrawFieldLx(st.rcFieldNewShelf, st.newShelfText, "Shelf name...", st.focusField == 5, pal);
        tx += S(134);
        addBtn(kNewShelfOk, {tx, by, S(54), bh}, "Create", false, true);
        tx += S(58);
        addBtn(kNewShelfCancel, {tx, by, S(52), bh}, "Cancel");
    } else {
        placeL(kNewShelf, "+ Shelf");
    }

    float rx = area.R() - S(10);
    auto placeR = [&](int id, const std::string& lbl, bool act = false, bool pri = false) {
        float w = TextWidth(Font::Bold, lbl) + S(16);
        rx -= w;
        addBtn(id, {rx, by, w, bh}, lbl, act, pri);
        rx -= gap;
    };
    placeR(kShelfExit, "Player");
    placeR(kToggleTray, st.tray.draft.tracks.empty() ? "Disc Tray" : "Disc Tray (" + std::to_string(st.tray.draft.tracks.size()) + ")", st.store.showTray);
    placeR(kToggleCrate, "Crate (" + std::to_string(st.crateCounts.counts[(size_t)shelf::CrateBucket::Loose]) + ")", st.store.showCrate);

    // Crate panel
    if (crateW > 0) {
        float y = st.rcCrate.y + S(10);
        DrawText(Font::Bold, "THE CRATE", st.rcCrate.x + S(10), y, pal.text, crateW - S(20));
        y += S(22);
        float pad = S(8), bw = (crateW - 2 * pad - 2 * gap) / 3.f, bbh = S(21);
        for (int i = 0; i < (int)shelf::CrateBucket::Count; ++i) {
            Rect br{st.rcCrate.x + pad + (i % 3) * (bw + gap), y + (i / 3) * (bbh + gap), bw, bbh};
            addBtn(kBucket0 + i, br, Utf8(shelf::kCrateLabels[i]), (int)st.bucket == i);
        }
        y += 2 * (bbh + gap) + S(6);
        float footH = S(58);
        st.rcCrateList = {st.rcCrate.x, y, crateW - 1, std::max(0.f, st.rcCrate.B() - footH - y)};
        SDL_Rect cclip{(int)st.rcCrateList.x, (int)st.rcCrateList.y, (int)st.rcCrateList.w, (int)st.rcCrateList.h};
        SDL_SetRenderClipRect(g.renderer, &cclip);
        float rowH = S(24);
        st.crateScroll = std::clamp(st.crateScroll, 0.f, std::max(0.f, st.crateIds.size() * rowH - st.rcCrateList.h));
        for (size_t i = 0; i < st.crateIds.size(); ++i) {
            float ry = st.rcCrateList.y + i * rowH - st.crateScroll;
            if (ry + rowH < st.rcCrateList.y || ry > st.rcCrateList.B()) continue;
            TrackId id = st.crateIds[i];
            if (!g_lib.Contains(id)) continue;
            Rect rr{st.rcCrate.x + S(4), ry, crateW - S(8), rowH - 1};
            bool sel = st.crateSel.count(id) != 0, hot = rr.In(mx, my);
            if (sel) Fill(rr, pal.select);
            else if (hot) Fill(rr, pal.hover);
            const Track& t = g_lib[id];
            std::string title = Utf8(t.title ? g_lib.Str(t.title) : StemOf(g_lib.Path(id)));
            Rect playRc{rr.R() - S(42), rr.y + S(2), S(19), rr.h - S(4)};
            Rect addRc{rr.R() - S(21), rr.y + S(2), S(19), rr.h - S(4)};
            DrawText(Font::Normal, title, rr.x + S(5), TextY(rr), sel ? pal.selectText : pal.text, std::max(0.f, rr.w - S(48)));
            if (hot || sel) {
                DrawPillLx(playRc, ">", pal, false, playRc.In(mx, my), false, false);
                DrawPillLx(addRc, "+", pal, false, addRc.In(mx, my), true, false);
            }
            st.crateHits.push_back({i, id, rr, playRc, addRc});
        }
        SDL_SetRenderClipRect(g.renderer, nullptr);
        float fy1 = st.rcCrateList.B() + S(4), fy2 = fy1 + S(26), fw = (crateW - 2 * pad - gap) / 2.f;
        bool hasC = !st.crateIds.empty();
        addBtn(kCrateAdd, {st.rcCrate.x + pad, fy1, fw, S(22)}, "+ Add Disc", false, true, !hasC);
        addBtn(kCrateSimilar, {st.rcCrate.x + pad + fw + gap, fy1, fw, S(22)}, "Grab Similar", false, false, !hasC);
        addBtn(kCrateClean, {st.rcCrate.x + pad, fy2, fw, S(22)}, "Clean Titles", false, false, !hasC);
        addBtn(kCrateSplit, {st.rcCrate.x + pad + fw + gap, fy2, fw, S(22)}, "Split Artist", false, false, !hasC);
    }

    // Inspector drawer
    if (inspW > 0) {
        if (const auto* d = FindDisc(st.selectedKey)) {
            float ix = st.rcInspector.x + S(10), iw = inspW - S(20), iy = st.rcInspector.y + S(10);
            addBtn(kInspClose, {st.rcInspector.R() - S(28), iy - S(2), S(20), S(20)}, "x");
            DrawText(Font::Bold, Utf8(d->title), ix, iy, pal.text, iw - S(26));
            iy += S(20);
            DrawText(Font::Normal, d->artist.empty() ? "Unknown Artist" : Utf8(d->artist), ix, iy, pal.sub, iw);
            iy += S(22);
            float hw = (iw - gap) / 2.f;
            addBtn(kInspPlay, {ix, iy, hw, S(22)}, "Play Album", false, true);
            addBtn(kInspToTray, {ix + hw + gap, iy, hw, S(22)}, "Open Tray");
            iy += S(26);
            addBtn(kInspClean, {ix, iy, hw, S(22)}, "Clean Titles");
            addBtn(kInspTags, {ix + hw + gap, iy, hw, S(22)}, "Edit Tags...");
        }
    }

    // Disc Tray fields & actions
    if (trayH > 0) {
        float midX = st.rcTrayDisc.R() + S(14), actW = S(130);
        float midW = std::max(S(160), st.rcTray.R() - midX - actW - S(20));
        float fy = st.rcTray.y + S(10), fh = S(22);
        st.rcFieldAlbum = {midX, fy, (midW - gap) * 0.5f, fh};
        st.rcFieldArtist = {st.rcFieldAlbum.R() + gap, fy, (midW - gap) * 0.5f, fh};
        st.rcFieldYear = {midX, fy + fh + S(4), S(62), fh};
        st.rcFieldShelf = {st.rcFieldYear.R() + gap, fy + fh + S(4), std::max(S(80), midW - S(62) - gap), fh};
        DrawFieldLx(st.rcFieldAlbum, st.tray.draft.title, "Album title", st.focusField == 1, pal);
        DrawFieldLx(st.rcFieldArtist, st.tray.draft.artist, "Album artist", st.focusField == 2, pal);
        DrawFieldLx(st.rcFieldYear, st.tray.draft.date, "Year", st.focusField == 3, pal);
        DrawFieldLx(st.rcFieldShelf, st.tray.shelfName, "Shelf (optional)", st.focusField == 4, pal);

        float ly = st.rcFieldYear.B() + S(6);
        st.rcTrayList = {midX, ly, midW, std::max(0.f, st.rcTray.B() - S(30) - ly)};
        Fill(st.rcTrayList, pal.bg);
        Frame(st.rcTrayList, pal.border);
        SDL_Rect tclip{(int)st.rcTrayList.x + 1, (int)st.rcTrayList.y + 1, (int)st.rcTrayList.w - 2, (int)st.rcTrayList.h - 2};
        SDL_SetRenderClipRect(g.renderer, &tclip);
        float rowH = S(20);
        st.trayScroll = std::clamp(st.trayScroll, 0.f, std::max(0.f, st.tray.draft.tracks.size() * rowH - st.rcTrayList.h));
        for (size_t i = 0; i < st.tray.draft.tracks.size(); ++i) {
            float ry = st.rcTrayList.y + i * rowH - st.trayScroll;
            if (ry + rowH < st.rcTrayList.y || ry > st.rcTrayList.B()) continue;
            TrackId id = st.tray.draft.tracks[i];
            if (!g_lib.Contains(id)) continue;
            Rect rr{st.rcTrayList.x + 2, ry, st.rcTrayList.w - 4, rowH};
            const Track& t = g_lib[id];
            std::string lbl = std::to_string(i + 1) + ". " + Utf8(t.title ? g_lib.Str(t.title) : StemOf(g_lib.Path(id)));
            Rect delRc{rr.R() - S(20), rr.y + 1, S(18), rr.h - 2};
            DrawText(Font::Normal, lbl, rr.x + S(4), TextY(rr), pal.text, std::max(0.f, rr.w - S(26)));
            DrawPillLx(delRc, "x", pal, false, delRc.In(mx, my), false, false);
            st.trayHits.push_back({i, id, rr, delRc});
        }
        SDL_SetRenderClipRect(g.renderer, nullptr);

        float rxAct = st.rcTray.R() - actW - S(10), ryAct = st.rcTray.y + S(12);
        bool hasT = !st.tray.draft.tracks.empty();
        addBtn(kTrayPut, {rxAct, ryAct, actW, S(30)}, "Put on Shelf", false, true, !hasT || st.tray.draft.title.empty());
        addBtn(kTrayClean, {rxAct, ryAct + S(36), actW, S(22)}, "Clean Titles", false, false, !hasT);
        addBtn(kTraySplit, {rxAct, ryAct + S(62), actW, S(22)}, "Split Artist", false, false, !hasT);
        addBtn(kTrayClear, {rxAct, ryAct + S(88), actW, S(22)}, "Clear Tray", false, false, !hasT);
        std::string capLbl = st.tray.capacityMin == 80 ? "80m CD" : st.tray.capacityMin == 74 ? "74m CD" : "Digital";
        addBtn(kTrayCap, {st.rcTrayDisc.x, st.rcTrayDisc.B() + S(8), st.rcTrayDisc.w, S(22)}, capLbl);
    }
}

bool ShelfMouseDown(float x, float y, int button, int clicks) {
    if (!st.open || button != SDL_BUTTON_LEFT) return false;
    if (!L.list.In(x, y)) return false;
    st.focusField = 0;

    if (st.newShelfPrompt && st.rcFieldNewShelf.In(x, y)) { st.focusField = 5; SDL_StartTextInput(g.window); g.redraw = true; return true; }
    if (st.store.showTray) {
        if (st.rcFieldAlbum.In(x, y)) { st.focusField = 1; SDL_StartTextInput(g.window); g.redraw = true; return true; }
        if (st.rcFieldArtist.In(x, y)) { st.focusField = 2; SDL_StartTextInput(g.window); g.redraw = true; return true; }
        if (st.rcFieldYear.In(x, y)) { st.focusField = 3; SDL_StartTextInput(g.window); g.redraw = true; return true; }
        if (st.rcFieldShelf.In(x, y)) { st.focusField = 4; SDL_StartTextInput(g.window); g.redraw = true; return true; }
    }

    for (const auto& b : st.buttons) {
        if (!b.disabled && b.r.In(x, y)) {
            if (b.id == kStyleCases || b.id == kStyleSpines || b.id == kStyleShowcase) {
                st.store.style = b.id == kStyleCases ? shelf::VisualStyle::Cases3D
                               : b.id == kStyleSpines ? shelf::VisualStyle::Spines3D
                                                      : shelf::VisualStyle::Showcase3D;
                Persist();
            } else if (b.id >= kGroup0 && b.id < kGroup0 + (int)shelf::GroupBy::Count) {
                st.store.groupBy = (shelf::GroupBy)(b.id - kGroup0);
                st.shelfScroll = 0; Persist(); Rebuild(true);
            } else if (b.id >= kBucket0 && b.id < kBucket0 + (int)shelf::CrateBucket::Count) {
                st.bucket = (shelf::CrateBucket)(b.id - kBucket0);
                st.crateScroll = 0; st.crateSel.clear(); Rebuild(true);
            } else if (b.id == kNewShelf) {
                st.newShelfPrompt = true; st.newShelfText.clear(); st.focusField = 5; SDL_StartTextInput(g.window);
            } else if (b.id == kNewShelfOk) {
                if (!st.newShelfText.empty()) {
                    shelf::AddCustomShelf(st.store, st.newShelfText);
                    st.store.groupBy = shelf::GroupBy::Custom; Persist(); Rebuild(true);
                }
                st.newShelfPrompt = false; st.focusField = 0;
            } else if (b.id == kNewShelfCancel) {
                st.newShelfPrompt = false; st.focusField = 0;
            } else if (b.id == kToggleCrate) { st.store.showCrate = !st.store.showCrate; Persist(); }
            else if (b.id == kToggleTray) { st.store.showTray = !st.store.showTray; Persist(); }
            else if (b.id == kShelfExit) { SetActiveTab(g.active); }
            else if (b.id == kCrateAdd) {
                std::vector<TrackId> ids;
                if (!st.crateSel.empty()) {
                    for (TrackId t : st.crateIds) if (st.crateSel.count(t)) ids.push_back(t);
                } else {
                    ids = st.crateIds;
                }
                ShelfSendToDiscTray(ids, false);
            } else if (b.id == kCrateSimilar && !st.crateIds.empty()) {
                TrackId seed = !st.crateSel.empty() ? *st.crateSel.begin() : st.crateIds.front();
                auto sim = shelf::FindSimilarCrateTracks(g_lib, seed, st.crateIds);
                st.crateSel.clear();
                for (TrackId t : sim) st.crateSel.insert(t);
            } else if (b.id == kCrateClean) {
                auto edits = shelf::PlanCleanTitles(g_lib, st.crateIds);
                if (!edits.empty()) SubmitTagWrites(edits, true);
            } else if (b.id == kCrateSplit) {
                auto edits = shelf::PlanSmartSplit(g_lib, st.crateIds);
                if (!edits.empty()) SubmitTagWrites(edits, true);
            } else if (b.id == kInspClose) { st.showInspector = false; }
            else if (b.id == kInspPlay) {
                if (const auto* d = FindDisc(st.selectedKey)) PlayTracksLx(d->tracks, 0);
            } else if (b.id == kInspToTray) {
                if (const auto* d = FindDisc(st.selectedKey)) {
                    shelf::LoadDiscIntoTray(g_lib, st.tray, *d);
                    st.store.showTray = true; Persist();
                }
            } else if (b.id == kInspClean) {
                if (const auto* d = FindDisc(st.selectedKey)) {
                    auto edits = shelf::PlanCleanTitles(g_lib, d->tracks);
                    if (!edits.empty()) SubmitTagWrites(edits, true);
                }
            } else if (b.id == kInspTags) {
                if (const auto* d = FindDisc(st.selectedKey)) OpenTagEditor(d->tracks);
            } else if (b.id == kTrayPut) { CommitTray(); }
            else if (b.id == kTrayClear) { shelf::ClearDiscTray(st.tray); }
            else if (b.id == kTrayClean) {
                auto edits = shelf::PlanCleanTitles(g_lib, st.tray.draft.tracks);
                if (!edits.empty()) SubmitTagWrites(edits, true);
            } else if (b.id == kTraySplit) {
                auto edits = shelf::PlanSmartSplit(g_lib, st.tray.draft.tracks);
                if (!edits.empty()) SubmitTagWrites(edits, true);
            } else if (b.id == kTrayCap) {
                st.tray.capacityMin = st.tray.capacityMin == 80 ? 74 : st.tray.capacityMin == 74 ? 0 : 80;
                shelf::SyncDiscTrayMetrics(g_lib, st.tray);
                st.discSpin += 0.45f;
                Persist();
            }
            g.redraw = true;
            return true;
        }
    }

    for (const auto& cr : st.crateHits) {
        if (!cr.rc.In(x, y)) continue;
        if (cr.playRc.In(x, y) || clicks >= 2) { PlayTracksLx({cr.id}, 0); return true; }
        if (cr.addRc.In(x, y)) { ShelfSendToDiscTray({cr.id}, false); return true; }
        if (st.crateSel.count(cr.id)) st.crateSel.erase(cr.id);
        else st.crateSel.insert(cr.id);
        g.redraw = true;
        return true;
    }
    for (const auto& tr : st.trayHits) {
        if (!tr.rc.In(x, y)) continue;
        if (tr.delRc.In(x, y) && tr.idx < st.tray.draft.tracks.size()) {
            st.tray.draft.tracks.erase(st.tray.draft.tracks.begin() + (ptrdiff_t)tr.idx);
            shelf::SyncDiscTrayMetrics(g_lib, st.tray);
            g.redraw = true;
            return true;
        }
        if (clicks >= 2) { PlayTracksLx(st.tray.draft.tracks, (int)tr.idx); return true; }
        return true;
    }
    for (const auto& ch : st.caseHits) {
        if (!ch.rc.In(x, y)) continue;
        if (st.store.style == shelf::VisualStyle::Showcase3D && ch.discIdx >= 0) st.showcaseIdx = ch.discIdx;
        st.selectedKey = ch.key;
        st.showInspector = true;
        if (clicks >= 2) {
            if (const auto* d = FindDisc(ch.key)) PlayTracksLx(d->tracks, 0);
        }
        g.redraw = true;
        return true;
    }
    return true;
}

bool ShelfWheel(float x, float y, float dy) {
    if (!st.open || !L.list.In(x, y)) return false;
    float delta = -dy * S(48);
    if (st.store.showCrate && st.rcCrateList.In(x, y)) st.crateScroll += delta;
    else if (st.store.showTray && st.rcTrayList.In(x, y)) st.trayScroll += delta;
    else if (st.store.style == shelf::VisualStyle::Showcase3D) st.showcaseIdx = std::max(0, st.showcaseIdx + (dy > 0 ? -1 : 1));
    else st.shelfScroll += delta;
    g.redraw = true;
    return true;
}

bool ShelfKey(const SDL_KeyboardEvent& e) {
    if (!st.open) return false;
    if (st.focusField > 0) {
        std::wstring* target = st.focusField == 1 ? &st.tray.draft.title
                             : st.focusField == 2 ? &st.tray.draft.artist
                             : st.focusField == 3 ? &st.tray.draft.date
                             : st.focusField == 4 ? &st.tray.shelfName
                                                  : &st.newShelfText;
        if (e.key == SDLK_BACKSPACE && !target->empty()) {
            target->pop_back();
            g.redraw = true;
            return true;
        }
        if (e.key == SDLK_RETURN) {
            if (st.focusField == 5) {
                if (!st.newShelfText.empty()) {
                    shelf::AddCustomShelf(st.store, st.newShelfText);
                    st.store.groupBy = shelf::GroupBy::Custom; Persist(); Rebuild(true);
                }
                st.newShelfPrompt = false;
            } else {
                CommitTray();
            }
            st.focusField = 0;
            g.redraw = true;
            return true;
        }
        if (e.key == SDLK_ESCAPE) {
            st.focusField = 0;
            st.newShelfPrompt = false;
            g.redraw = true;
            return true;
        }
        return true;
    }
    if (e.key == SDLK_ESCAPE) {
        if (st.showInspector) st.showInspector = false;
        else SetActiveTab(g.active);
        g.redraw = true;
        return true;
    }
    return false;
}

bool ShelfTextInput(const char* text) {
    if (!st.open || st.focusField <= 0 || !text || !*text) return false;
    std::wstring* target = st.focusField == 1 ? &st.tray.draft.title
                         : st.focusField == 2 ? &st.tray.draft.artist
                         : st.focusField == 3 ? &st.tray.draft.date
                         : st.focusField == 4 ? &st.tray.shelfName
                                              : &st.newShelfText;
    *target += FromUtf8(text);
    g.redraw = true;
    return true;
}

}  // namespace lx
